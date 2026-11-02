#!/usr/bin/env python3
"""Generate synthetic smoke (T3) and CO (T4) alarm clips, plus synthetic hard
negatives that share some of their features, as 16 kHz mono 16-bit WAV.

Real recordings are scarce and almost all from one or two alarm models, so
this fills the gap with many randomized variants: tone frequency, piezo
harmonics, timing within code tolerance, room reverb, a muffled "behind a
door" filter, and real background noise mixed in at a random SNR.

Patterns (from the NFPA 72 / NFPA 720 / ANSI S3.41 temporal codes):
  T3 smoke : 0.5 s on, 0.5 s off, x3, then 1.5 s off   (4.0 s cycle)
  T4 CO    : 0.1 s on, 0.1 s off, x4, then 5.0 s off   (5.8 s cycle)
Timings are jittered by up to +-20%. Tones:
  ~3.1 kHz (2.8-3.6 kHz) piezo, the usual home alarm
  520 Hz square wave, the low-frequency sounder NFPA 72 requires in sleeping
  rooms of many commercial buildings (dorms, hotels); it is easier to hear
  with hearing loss and much harder to tell apart from everyday noise.
  horn: a buzzy 250-700 Hz building fire horn sounding T3.

Hard negatives (label "negative", with a subtype):
  backup_beeper : ~1 kHz 0.5 s on / 0.5 s off with no long gap (truck reversing)
  microwave     : 1-5 beeps then silence
  alarm_clock   : 4 short beeps repeating every ~1 s (looks like T4 without the 5 s gap)
  battery_chirp : one short 3 kHz chirp (smoke alarm low battery, not a fire)
  steady_tone   : a continuous tone or slow sweep (kettle, test tone)

Usage:
    python3 tools/dataset/synth_alarms.py --n 200 --seconds 10
Background noise is drawn from data/training/negatives/ (run fetch_esc50.py
first); without it, coloured noise is used instead.
Output: data/training/synthetic/<label>/<id>.wav and labels.csv with the
exact beep onsets/offsets, for checking the rule-based detector's timing.
"""
import argparse
import csv
import glob
import os
import wave

import numpy as np

SR = 16000
ROOT = os.path.join(os.path.dirname(__file__), "..", "..", "data", "training")


def jit(rng, x, frac=0.10):
    return x * rng.uniform(1 - frac, 1 + frac)


# ---------- tone generators ----------

def piezo_tone(rng, n, f0):
    """Piezo-like tone: fundamental plus a few harmonics under Nyquist, a little
    vibrato, and short attack/release so it doesn't click."""
    t = np.arange(n) / SR
    vib = 1 + rng.uniform(0, 0.004) * np.sin(2 * np.pi * rng.uniform(3, 30) * t)
    phase = 2 * np.pi * np.cumsum(f0 * vib) / SR
    y = np.sin(phase)
    for k, amp in ((2, rng.uniform(0, 0.25)), (3, rng.uniform(0, 0.3))):
        if f0 * k < SR / 2 - 500:
            y += amp * np.sin(k * phase + rng.uniform(0, 2 * np.pi))
    return y * envelope(n, rng)


def square_tone(rng, n, f0):
    """Band-limited square wave (odd harmonics under Nyquist)."""
    t = np.arange(n) / SR
    y = np.zeros(n)
    k = 1
    while f0 * k < SR / 2 - 200:
        y += np.sin(2 * np.pi * f0 * k * t) / k
        k += 2
    return y * envelope(n, rng)


def horn_tone(rng, n, f0):
    """Building fire horn: buzzy sawtooth (all harmonics) with mains-rate buzz."""
    t = np.arange(n) / SR
    y = np.zeros(n)
    k = 1
    while f0 * k < SR / 2 - 200:
        y += np.sin(2 * np.pi * f0 * k * t + rng.uniform(0, 6.28)) / k
        k += 1
    y *= 1 + rng.uniform(0.2, 0.6) * np.sign(np.sin(2 * np.pi * rng.choice([100, 120]) * t))
    return y * envelope(n, rng)


def envelope(n, rng):
    a = max(1, int(SR * rng.uniform(0.002, 0.01)))
    e = np.ones(n)
    a = min(a, n // 2)
    e[:a] = np.linspace(0, 1, a)
    e[-a:] = np.linspace(1, 0, a)
    return e


def render(rng, n_total, beeps, tone):
    """beeps: list of (start_s, dur_s). tone(n) -> samples."""
    y = np.zeros(n_total)
    for s, d in beeps:
        i, n = int(s * SR), int(d * SR)
        if i >= n_total or n <= 0:
            continue
        seg = tone(n)[: n_total - i]
        y[i:i + len(seg)] += seg
    return y


# ---------- patterns ----------

TIMING_JITTER = 0.20  # real alarms run up to ~15% fast (one of our real clips: 0.42/0.42/1.27 s)


def pattern_t3(rng, seconds):
    j = TIMING_JITTER
    on, off, gap = jit(rng, 0.5, j), jit(rng, 0.5, j), jit(rng, 1.5, j)
    return repeat_cycle(rng, seconds, [on] * 3, [off, off, gap])


def pattern_t4(rng, seconds):
    j = TIMING_JITTER
    on, off, gap = jit(rng, 0.1, j), jit(rng, 0.1, j), jit(rng, 5.0, j)
    return repeat_cycle(rng, seconds, [on] * 4, [off, off, off, gap])


def repeat_cycle(rng, seconds, ons, offs):
    cycle = sum(ons) + sum(offs)
    t = -rng.uniform(0, cycle)  # random phase, so clips start mid-cycle
    beeps = []
    while t < seconds:
        for on, off in zip(ons, offs):
            if t + on > 0 and t < seconds:
                s = max(t, 0.0)
                beeps.append((s, t + on - s))
            t += on + off
    return beeps


def pattern_backup(rng, seconds):
    on = jit(rng, 0.5, 0.3)
    off = jit(rng, 0.5, 0.3)
    return repeat_cycle(rng, seconds, [on], [off])


def pattern_microwave(rng, seconds):
    k = int(rng.integers(1, 6))
    on, off = rng.uniform(0.15, 1.0), rng.uniform(0.15, 0.6)
    t = rng.uniform(0, max(0.1, seconds - k * (on + off)))
    return [(t + i * (on + off), on) for i in range(k)]


def pattern_alarm_clock(rng, seconds):
    on, off = rng.uniform(0.05, 0.12), rng.uniform(0.05, 0.12)
    gap = rng.uniform(0.3, 1.2)
    return repeat_cycle(rng, seconds, [on] * 4, [off, off, off, gap])


def pattern_chirp(rng, seconds):
    return [(rng.uniform(0.2, seconds - 0.3), rng.uniform(0.02, 0.12))]


# ---------- acoustics ----------

def room(rng, y):
    """Convolve with a synthetic exponentially-decaying noise impulse response."""
    rt60 = rng.uniform(0.15, 0.9)
    n = int(SR * min(rt60, 0.9))
    t = np.arange(n) / SR
    tail = rng.standard_normal(n) * np.exp(-6.9 * t / rt60)
    tail[:int(0.003 * SR)] = 0  # first reflections arrive a few ms late
    # Direct-to-reverberant ratio: +12 dB (alarm in the same room, close) down
    # to -6 dB (far end of a big room / next room).
    drr_db = rng.uniform(-6, 12)
    tail *= 10 ** (-drr_db / 20) / np.sqrt(np.sum(tail ** 2))
    tail[0] = 1.0
    return fft_conv(y, tail)[: len(y)]


def fft_conv(a, b):
    n = 1 << int(np.ceil(np.log2(len(a) + len(b))))
    return np.fft.irfft(np.fft.rfft(a, n) * np.fft.rfft(b, n), n)


def spectral_filter(y, fc_lo=None, fc_hi=None):
    """Gentle first-order-ish high/low-pass done in the frequency domain."""
    Y = np.fft.rfft(y)
    f = np.fft.rfftfreq(len(y), 1 / SR)
    g = np.ones_like(f)
    if fc_hi:
        g /= np.sqrt(1 + (f / fc_hi) ** 4)
    if fc_lo:
        g *= (f / fc_lo) ** 2 / np.sqrt(1 + (f / fc_lo) ** 4)
    return np.fft.irfft(Y * g, len(y))


def colored_noise(rng, n):
    w = np.fft.rfft(rng.standard_normal(n))
    f = np.fft.rfftfreq(n, 1 / SR)
    f[0] = f[1]
    w /= f ** rng.uniform(0, 1)  # white .. pink
    return np.fft.irfft(w, n)


def load_wav(path):
    with wave.open(path) as w:
        if w.getframerate() != SR or w.getnchannels() != 1:
            return None
        return np.frombuffer(w.readframes(w.getnframes()), np.int16) / 32768.0


def background(rng, n, bg_files):
    out = np.zeros(n)
    if bg_files:
        pos = 0
        while pos < n:  # tile random clips until we fill the window
            x = load_wav(bg_files[rng.integers(len(bg_files))])
            if x is None or len(x) == 0:
                break
            take = min(len(x), n - pos)
            out[pos:pos + take] = x[:take]
            pos += take
    if not bg_files or rng.random() < 0.3:
        out += colored_noise(rng, n) * rng.uniform(0.2, 1)
    return out


def rms(x):
    return np.sqrt(np.mean(x ** 2) + 1e-12)


def write_wav(path, y):
    y = np.clip(y, -1, 1)
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(SR)
        w.writeframes((y * 32767).astype(np.int16).tobytes())


# ---------- main ----------

KINDS = {
    # label, subtype: (pattern, tone chooser)
    ("smoke_t3", "piezo"): (pattern_t3, "piezo"),
    ("smoke_t3", "lowfreq_520"): (pattern_t3, "square520"),
    ("smoke_t3", "horn"): (pattern_t3, "horn"),
    ("co_t4", "piezo"): (pattern_t4, "piezo"),
    ("co_t4", "lowfreq_520"): (pattern_t4, "square520"),
    ("negative", "backup_beeper"): (pattern_backup, "beeper"),
    ("negative", "microwave"): (pattern_microwave, "appliance"),
    ("negative", "alarm_clock"): (pattern_alarm_clock, "appliance"),
    ("negative", "battery_chirp"): (pattern_chirp, "piezo"),
    ("negative", "steady_tone"): (None, "steady"),
}
# Mostly piezo; 520 Hz is rarer in the field but matters for dorms/hotels.
WEIGHTS = {
    ("smoke_t3", "piezo"): 3, ("smoke_t3", "lowfreq_520"): 1, ("smoke_t3", "horn"): 1,
    ("co_t4", "piezo"): 3, ("co_t4", "lowfreq_520"): 1,
}


def make_clip(rng, label, sub, seconds, bg_files):
    n = int(seconds * SR)
    pattern, tone_kind = KINDS[(label, sub)]
    if tone_kind == "piezo":
        f0 = rng.uniform(2800, 3600)
        tone = lambda m: piezo_tone(rng, m, f0)
    elif tone_kind == "square520":
        f0 = rng.uniform(500, 540)
        tone = lambda m: square_tone(rng, m, f0)
    elif tone_kind == "horn":
        f0 = rng.uniform(250, 700)
        tone = lambda m: horn_tone(rng, m, f0)
    elif tone_kind == "beeper":
        f0 = rng.uniform(900, 1400)
        tone = lambda m: square_tone(rng, m, f0) if rng.random() < 0.5 else piezo_tone(rng, m, f0)
    elif tone_kind == "appliance":
        f0 = rng.uniform(1500, 4200)
        tone = lambda m: piezo_tone(rng, m, f0)
    else:  # steady
        f0 = rng.uniform(800, 4000)
        tone = None

    if pattern is None:
        s, d = rng.uniform(0, seconds / 2), rng.uniform(1.5, seconds / 2)
        beeps = [(s, d)]
        m = int(d * SR)
        t = np.arange(m) / SR
        sweep = f0 * (1 + rng.uniform(-0.3, 0.3) * t / d)
        seg = np.sin(2 * np.pi * np.cumsum(sweep) / SR) * envelope(m, rng)
        dry = np.zeros(n)
        i = int(s * SR)
        dry[i:i + m] = seg[: n - i]
    else:
        beeps = pattern(rng, seconds)
        dry = render(rng, n, beeps, tone)

    wet = room(rng, dry) if rng.random() < 0.85 else dry
    muffled = rng.random() < 0.3  # heard through a door / from another room
    if muffled:
        wet = spectral_filter(wet, fc_hi=rng.uniform(600, 2000))
    snr_db = rng.uniform(-5, 25)
    bg = background(rng, n, bg_files)
    if rms(wet) > 1e-6:
        wet /= rms(wet)
        bg = bg / rms(bg) * 10 ** (-snr_db / 20)
        y = wet + bg
    else:
        y = bg
    y = spectral_filter(y, fc_lo=80)  # MEMS mic + DC blocking low cut
    y *= 10 ** (rng.uniform(-30, -3) / 20) / max(np.max(np.abs(y)), 1e-9)
    return y, dict(f0_hz=round(f0, 1), snr_db=round(snr_db, 1), muffled=muffled,
                   beeps=";".join(f"{s:.3f}+{d:.3f}" for s, d in beeps))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--n", type=int, default=200, help="clips per label")
    ap.add_argument("--seconds", type=float, default=10.0)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--out", default=os.path.join(ROOT, "synthetic"))
    ap.add_argument("--bg-folds", default="",
                    help="only use ESC-50 background clips from these folds, e.g. 1,2,3,4 "
                         "for training and 5 for a test set, so test noise is unseen")
    args = ap.parse_args()
    rng = np.random.default_rng(args.seed)

    bg_files = sorted(glob.glob(os.path.join(ROOT, "negatives", "**", "*.wav"), recursive=True))
    if args.bg_folds:
        folds = set(args.bg_folds.split(","))
        bg_files = [f for f in bg_files if os.path.basename(f).split("-")[0] in folds]
    print(f"{len(bg_files)} background clips found")

    rows = []
    for label in ("smoke_t3", "co_t4", "negative"):
        subs = [k for k in KINDS if k[0] == label]
        w = np.array([WEIGHTS.get(k, 1) for k in subs], float)
        d = os.path.join(args.out, label)
        os.makedirs(d, exist_ok=True)
        for i in range(args.n):
            sub = subs[rng.choice(len(subs), p=w / w.sum())][1]
            y, info = make_clip(rng, label, sub, args.seconds, bg_files)
            name = f"{label}_{sub}_{i:04d}.wav"
            write_wav(os.path.join(d, name), y)
            rows.append(dict(path=f"{label}/{name}", label=label, subtype=sub, **info))
        print(f"{label}: {args.n} clips")

    with open(os.path.join(args.out, "labels.csv"), "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]))
        w.writeheader()
        w.writerows(rows)
    print("Wrote", os.path.normpath(args.out))


if __name__ == "__main__":
    main()
