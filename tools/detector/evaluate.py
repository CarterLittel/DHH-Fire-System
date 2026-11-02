#!/usr/bin/env python3
"""Score the detector on: real alarm recordings, the held-out synthetic test
set, and a long stream of held-out ESC-50 noise (false alarms per hour).

    python3 tools/detector/evaluate.py --beep rule
    python3 tools/detector/evaluate.py --beep ml
Expects data/training/ built by tools/dataset/ and real clips listed in
data/real/labels.csv (see that file's header).
"""
import argparse
import csv
import glob
import os
import sys
from collections import defaultdict

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import detector as D  # noqa: E402

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "data")


def verdict(r):
    if r["T3"] is not None:
        return "smoke_t3"
    if r["T4"] is not None:
        return "co_t4"
    return "negative"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--beep", choices=["rule", "ml"], default="rule")
    ap.add_argument("--test-fold", default="5")
    args = ap.parse_args()
    model = D.load_model() if args.beep == "ml" else None
    run = lambda y: D.detect(y, args.beep, model)

    print(f"== beep stage: {args.beep}")
    real = os.path.join(ROOT, "real", "labels.csv")
    if os.path.exists(real):
        print("\nReal recordings:")
        for row in csv.DictReader(open(real)):
            r = run(D.load_wav(os.path.join(ROOT, "real", row["path"])))
            got = verdict(r)
            t = r["T3"] if got == "smoke_t3" else r["T4"]
            want = "negative" if row["expected"] == "incomplete" else row["expected"]
            ok = got == want
            print(f"  {'PASS' if ok else 'FAIL'}  {row['path'][:58]:58s} expected {row['expected']:9s}"
                  f" got {got}" + (f" at {t:.1f} s" if t is not None else ""))

        # The same real alarms with held-out ESC-50 noise mixed in, louder and louder.
        esc5 = sorted(glob.glob(os.path.join(ROOT, "training", "negatives", "esc50", "*",
                                             f"{args.test_fold}-*.wav")))
        if esc5:
            rng = np.random.default_rng(0)
            print("  with held-out noise added (detected / tries):")
            pos = [r for r in csv.DictReader(open(real)) if r["expected"] == "smoke_t3"]
            for snr in (20, 10, 5, 0):
                ok = n = 0
                for row in pos:
                    x = D.load_wav(os.path.join(ROOT, "real", row["path"]))
                    for _ in range(4):
                        bg = np.concatenate([D.load_wav(esc5[i]) for i in
                                             rng.integers(len(esc5), size=len(x) // 80000 + 1)])[:len(x)]
                        bg *= np.std(x) / (np.std(bg) + 1e-9) * 10 ** (-snr / 20)
                        ok += run(x + bg)["T3"] is not None
                        n += 1
                print(f"    SNR {snr:2d} dB: {ok}/{n}")

    syn = os.path.join(ROOT, "training", "synthetic_test", "labels.csv")
    if os.path.exists(syn):
        print("\nSynthetic test set (16 s clips, unseen background noise):")
        stats = defaultdict(lambda: [0, 0])
        conf = defaultdict(int)
        for row in csv.DictReader(open(syn)):
            got = verdict(run(D.load_wav(os.path.join(os.path.dirname(syn), row["path"]))))
            key = (row["label"], row["subtype"])
            stats[key][0] += got == row["label"]
            stats[key][1] += 1
            conf[(row["label"], got)] += 1
        for (lab, sub), (ok, n) in sorted(stats.items()):
            print(f"  {lab:9s} {sub:14s} {ok:3d}/{n:<3d} correct")
        print("  confusion (expected -> got):",
              ", ".join(f"{a}->{b}: {n}" for (a, b), n in sorted(conf.items()) if a != b) or "none")

    esc = sorted(glob.glob(os.path.join(ROOT, "training", "negatives", "esc50", "*",
                                        f"{args.test_fold}-*.wav")))
    if esc:
        y = np.concatenate([D.load_wav(p) for p in esc])
        F = D.features(y)
        on = D.beep_frames(F, args.beep, model)
        segs = {k: D.segments(v) for k, v in on.items()}
        hours = len(y) / D.SR / 3600
        n3, n4 = D.count_confirms(segs["T3"], "T3"), D.count_confirms(segs["T4"], "T4")
        print(f"\nHeld-out ESC-50 noise: {len(esc)} clips, {hours * 60:.0f} min back to back")
        print(f"  false smoke alarms: {n3}, false CO alarms: {n4}, "
              f"beep-on frames: {on['T3'].mean() * 100:.1f}%")


if __name__ == "__main__":
    main()
