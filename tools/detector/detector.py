#!/usr/bin/env python3
"""Offline (Python) version of the alarm detector pipeline from
docs/alarm-recognition.md, written so each stage maps to firmware code:

  1. frames:  512-point FFT every 16 ms on 16 kHz audio (Hann window)
  2. features per frame: energy, peak frequency and tonality in the two alarm
     bands (2.5-4 kHz piezo, 400-700 Hz low-frequency sounder), adaptive
     noise floor, and 24 log bands for the ML model
  3. beep on/off per frame: `rule_beep_on` (hand-tuned) or the tiny MLP in
     frame_model.npz (see train_frame_model.py). Swappable.
  4. pattern matcher: beep segments -> T3 / T4 groups, +-30% tolerance
  5. confirm after two consecutive matching groups (~6.5 s for T3,
     ~6.5 s for T4); isolated short chirps reported separately.

Usage:
    python3 tools/detector/detector.py clip.wav [more.wav ...] [--beep rule|ml]
"""
import argparse
import os
import wave

import numpy as np

SR = 16000
N_FFT = 512
HOP = 256                      # 16 ms
FRAME_S = HOP / SR
FREQS = np.fft.rfftfreq(N_FFT, 1 / SR)
BANDS = {"hi": (2500, 4000), "lo": (400, 700)}
BROAD = (250, 7500)
N_LOG_BANDS = 24
EDGES = np.geomspace(BROAD[0], BROAD[1], N_LOG_BANDS + 1)
HERE = os.path.dirname(os.path.abspath(__file__))


def load_wav(path):
    with wave.open(path) as w:
        assert w.getframerate() == SR and w.getnchannels() == 1, f"{path}: need 16 kHz mono"
        return np.frombuffer(w.readframes(w.getnframes()), np.int16) / 32768.0


# ---------- stage 1-2: features ----------

def features(y):
    """Returns a dict of per-frame arrays (length = number of frames)."""
    n = max(0, (len(y) - N_FFT) // HOP + 1)
    win = np.hanning(N_FFT)
    idx = np.arange(N_FFT)[None, :] + HOP * np.arange(n)[:, None]
    P = np.abs(np.fft.rfft(y[idx] * win, axis=1)) ** 2 + 1e-12   # power
    broad = (FREQS >= BROAD[0]) & (FREQS < BROAD[1])
    total = P[:, broad].sum(1)
    out = {"n": n}
    for name, (lo, hi) in BANDS.items():
        m = (FREQS >= lo) & (FREQS < hi)
        sub = P[:, m]
        k = np.argmax(sub, 1)
        # energy of the peak +-1 bin (a steady tone lands in 1-3 bins)
        pk = np.take_along_axis(np.pad(sub, ((0, 0), (1, 1))), (k + 1)[:, None] + np.array([-1, 0, 1]), 1).sum(1)
        out[f"{name}_db"] = 10 * np.log10(pk)
        out[f"{name}_freq"] = FREQS[m][k]
        out[f"{name}_tonal"] = pk / total            # share of all energy in one narrow peak
        out[f"{name}_floor"] = noise_floor(out[f"{name}_db"])
    out["total_db"] = 10 * np.log10(total)
    lb = np.stack([P[:, (FREQS >= a) & (FREQS < b)].sum(1) if ((FREQS >= a) & (FREQS < b)).any()
                   else np.full(n, 1e-12) for a, b in zip(EDGES[:-1], EDGES[1:])], 1)
    out["logbands"] = 10 * np.log10(lb + 1e-12)
    return out


def noise_floor(db, rise_db_per_s=3.0, fall_tau_s=0.5):
    """Background level tracker: drops quickly to quiet frames, rises slowly, so
    a 0.5 s beep barely lifts it. Cheap enough for the ESP32 (one state var)."""
    f = np.empty_like(db)
    cur = db[0] if len(db) else 0
    rise = rise_db_per_s * FRAME_S
    a = FRAME_S / fall_tau_s
    for i, v in enumerate(db):
        cur = cur + min(v - cur, rise) if v > cur else cur + a * (v - cur)
        f[i] = cur
    return f


# ---------- stage 3a: rule-based beep on/off ----------

RULE = dict(snr_db=10.0, tonal=0.25, max_df_hz=70.0)
# How far below the recent peak a frame may fall and still count as "on".
# T3 gaps are 0.5 s, long enough for echo to die away 10 dB. T4 gaps are only
# 0.1 s, so in a live room the echo fills them; there we only look for a 4 dB
# dip below the level of the last 0.2 s.
DIP = {"T3": (10.0, 1.0), "T4": (4.0, 0.2)}   # (dB below peak, peak window s)


def recent_peak(db, window_s=1.0):
    """Max level over the last window_s. A beep's echo dies away over a few
    hundred ms, so 'within N dB of the recent peak' separates the beep from
    its own reverb tail, which the slow noise floor can't."""
    w = max(1, int(window_s / FRAME_S))
    pad = np.concatenate([np.full(w - 1, -np.inf), db])
    return np.lib.stride_tricks.sliding_window_view(pad, w).max(1)


def dip_mask(F, kind):
    """Dip test on whichever alarm band is louder above its floor this frame."""
    below, win = DIP[kind]
    best, best_snr = np.zeros(F["n"], bool), np.full(F["n"], -np.inf)
    for name in BANDS:
        db = F[f"{name}_db"]
        snr = db - F[f"{name}_floor"]
        use = snr > best_snr
        best = np.where(use, db > recent_peak(db, win) - below, best)
        best_snr = np.maximum(best_snr, snr)
    return best


def rule_beep_on(F, p=RULE):
    """Per-band: well above the noise floor, one narrow peak holding most of
    the energy (tonal), and a pitch that isn't moving (rejects sirens)."""
    on = np.zeros(F["n"], bool)
    for name in BANDS:
        snr = F[f"{name}_db"] - F[f"{name}_floor"]
        f = F[f"{name}_freq"]
        steady = np.abs(np.diff(f, prepend=f[:1])) <= p["max_df_hz"]
        on |= (snr > p["snr_db"]) & (F[f"{name}_tonal"] > p["tonal"]) & steady
    return on


# ---------- stage 3b: ML beep on/off ----------

CONTEXT = 3  # frames stacked (current + 2 previous)


def ml_inputs(F):
    """Per-frame input vector, level-independent so mic gain doesn't matter:
    log-band spectral shape (minus the frame max), each band's level above its
    noise floor, and tonality; stacked over CONTEXT frames."""
    lb = F["logbands"]
    shape = (lb - lb.max(1, keepdims=True)) / 40.0
    extra = []
    for name in BANDS:
        extra += [np.clip((F[f"{name}_db"] - F[f"{name}_floor"]) / 20.0, -1, 3),
                  F[f"{name}_tonal"] * 2]
    x = np.concatenate([shape, np.stack(extra, 1)], 1).astype(np.float32)
    pad = np.concatenate([np.repeat(x[:1], CONTEXT - 1, 0), x], 0)
    return np.concatenate([pad[i:i + len(x)] for i in range(CONTEXT)], 1)


def mlp_forward(model, X):
    h = np.maximum(0, X @ model["W1"] + model["b1"])
    return 1 / (1 + np.exp(-(h @ model["W2"] + model["b2"]).ravel()))


def band_gate(F, snr_db=6.0, tonal=0.15):
    """The tone must sit in an alarm band. Without this the MLP half-fires on
    a 1 kHz truck beeper, and one missed beep turns 0.5/0.5 s beeping into a
    perfect T3 (three beeps, then a 1.5 s 'gap'). The tonality check stops a
    1 kHz square-wave beeper's 3rd harmonic (~3 kHz) from passing."""
    g = np.zeros(F["n"], bool)
    for name in BANDS:
        g |= (F[f"{name}_db"] - F[f"{name}_floor"] > snr_db) & (F[f"{name}_tonal"] > tonal)
    return g


def ml_beep_on(F, model, thr=0.5):
    return (mlp_forward(model, ml_inputs(F)) > thr) & band_gate(F)


def load_model(path=os.path.join(HERE, "frame_model.npz")):
    return dict(np.load(path))


# ---------- stage 4: segments + pattern matcher ----------

def segments(on, min_on_s=0.03, bridge_s=0.05):
    """Frames -> list of (start_s, dur_s); bridges dropouts shorter than bridge_s."""
    segs, st = [], None
    for i, v in enumerate(np.append(on, False)):
        if v and st is None:
            st = i
        elif not v and st is not None:
            segs.append([st * FRAME_S, (i - st) * FRAME_S])
            st = None
    merged = []
    for s in segs:
        if merged and s[0] - sum(merged[-1]) < bridge_s:
            merged[-1][1] = s[0] + s[1] - merged[-1][0]
        else:
            merged.append(s)
    return [tuple(s) for s in merged if s[1] >= min_on_s]


TOL = 0.30
PATTERNS = {
    #        beeps, on_s, off_s, gap_s
    "T3": (3, 0.5, 0.5, 1.5),
    "T4": (4, 0.1, 0.1, 5.0),
}


def near(x, target, tol=TOL, slack=0.06):
    # +-tol relative, plus one frame-ish of absolute slack for short T4 beeps
    return target * (1 - tol) - slack <= x <= target * (1 + tol) + slack


def clean(segs, kind):
    """Drop clicks far shorter than this pattern's beeps (for T3, anything
    under ~0.15 s), so one stray click doesn't break a run of groups."""
    return [s for s in segs if s[1] >= 0.5 * PATTERNS[kind][1]]


def find_groups(segs, kind):
    """All complete groups of `kind`: list of (start_s, end_s)."""
    k, on, off, gap = PATTERNS[kind]
    segs = clean(segs, kind)
    groups, i = [], 0
    while i + k <= len(segs):
        g = segs[i:i + k]
        ok = all(near(d, on) for _, d in g)
        ok &= all(near(g[j + 1][0] - sum(g[j]), off) for j in range(k - 1))
        if ok:
            groups.append((g[0][0], sum(g[-1]), i))
            i += k
        else:
            i += 1
    return groups


def _linked(a, b, kind):
    """Group b follows group a after the pattern's long gap. Stray noise
    blips inside the gap are allowed (a real room is never silent), but fewer
    than one group's worth, so group b isn't just part of a longer beep train (that is what
    rejects backup beepers and repeating alarm-clock bursts)."""
    k = PATTERNS[kind][0]
    strays = b[2] - (a[2] + k)   # segments between the two groups
    return 0 <= strays < k and near(b[0] - a[1], PATTERNS[kind][3])


def confirm(segs, kind, needed=2):
    """Time (s) the alarm is confirmed: `needed` linked groups in a row.
    None if never."""
    groups = find_groups(segs, kind)
    run = 1
    for a, b in zip(groups, groups[1:]):
        run = run + 1 if _linked(a, b, kind) else 1
        if run >= needed:
            return b[1]
    return None


def count_confirms(segs, kind, needed=2):
    """How many separate confirmations a long recording produces (each one
    would be an alert). Used to measure false alarms on hours of noise."""
    groups = find_groups(segs, kind)
    run, n = 1, 0
    for a, b in zip(groups, groups[1:]):
        run = run + 1 if _linked(a, b, kind) else 1
        if run >= needed:
            n, run = n + 1, 0
    return n


def chirps(segs, quiet_s=4.0):
    """Short isolated beeps (low-battery chirp), not an emergency."""
    out = []
    for i, (s, d) in enumerate(segs):
        prev_end = sum(segs[i - 1]) if i else -1e9
        nxt = segs[i + 1][0] if i + 1 < len(segs) else 1e9
        if d < 0.25 and s - prev_end > quiet_s and nxt - (s + d) > quiet_s:
            out.append(s)
    return out


def beep_frames(F, beep="rule", model=None):
    """Stage 3: per-frame beep on/off, then the per-pattern dip test."""
    on = rule_beep_on(F) if beep == "rule" else ml_beep_on(F, model)
    return {k: on & dip_mask(F, k) for k in PATTERNS}


def detect(y, beep="rule", model=None):
    F = features(y)
    on = beep_frames(F, beep, model)
    segs = {k: segments(v) for k, v in on.items()}
    return dict(segs=segs["T3"], segs_t4=segs["T4"], on=on["T3"],
                T3=confirm(segs["T3"], "T3"), T4=confirm(segs["T4"], "T4"),
                chirps=chirps(segs["T3"]))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("wavs", nargs="+")
    ap.add_argument("--beep", choices=["rule", "ml"], default="rule")
    args = ap.parse_args()
    model = load_model() if args.beep == "ml" else None
    for p in args.wavs:
        r = detect(load_wav(p), args.beep, model)
        verdict = ("SMOKE (T3) at %.1f s" % r["T3"] if r["T3"] is not None else
                   "CO (T4) at %.1f s" % r["T4"] if r["T4"] is not None else
                   "chirp" if r["chirps"] else "no alarm")
        print(f"{os.path.basename(p)}: {verdict}  "
              f"[{len(r['segs'])} beeps: " +
              " ".join(f"{s:.2f}+{d:.2f}" for s, d in r["segs"][:8]) + "]")


if __name__ == "__main__":
    main()
