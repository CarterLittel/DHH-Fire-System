#!/usr/bin/env python3
"""Train the tiny per-frame "is an alarm beep sounding?" model (stage 3b).

A 2-layer MLP: 84 inputs (28 features x 3 frames) -> 32 ReLU -> 1 sigmoid,
about 2.8k weights (11 KB as float32, under 3 KB as int8), so it runs every
16 ms on the ESP32 with room to spare. numpy only; no ML framework needed.

Training data:
  - synthetic alarms/negatives (data/training/synthetic): frames inside a
    beep (from labels.csv) are 1, everything else 0
  - ESC-50 folds 1-4 (data/training/negatives/esc50): all frames 0
  - optionally real recordings (--real): beep frames found by the rule
    detector on each listed clip; use --holdout to keep some out for testing
Fold 5 of ESC-50 and data/training/synthetic_test stay unseen for evaluate.py.

    python3 tools/detector/train_frame_model.py [--real] [--holdout name ...]
Writes tools/detector/frame_model.npz and frame_model.h (C arrays for firmware).
"""
import argparse
import csv
import glob
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import detector as D  # noqa: E402

DATA = os.path.join(HERE, "..", "..", "data")


def frame_labels(n, beeps):
    t = (np.arange(n) * D.HOP + D.N_FFT / 2) / D.SR   # frame centre time
    y = np.zeros(n, np.float32)
    for s, d in beeps:
        y[(t >= s + 0.01) & (t <= s + d - 0.01)] = 1
    return y


def augment_gain(rng, y):
    return y * 10 ** (rng.uniform(-20, 6) / 20)


def load_set(args, rng):
    X, Y, W = [], [], []

    def add(x, y, w=1.0):
        X.append(D.ml_inputs(D.features(x))), Y.append(None)
        n = len(X[-1])
        Y[-1] = y if y is not None else np.zeros(n, np.float32)
        W.append(np.full(n, w, np.float32))

    syn = os.path.join(DATA, "training", "synthetic")
    for r in csv.DictReader(open(os.path.join(syn, "labels.csv"))):
        x = augment_gain(rng, D.load_wav(os.path.join(syn, r["path"])))
        F = D.features(x)
        beeps = [tuple(map(float, b.split("+"))) for b in r["beeps"].split(";") if b]
        X.append(D.ml_inputs(F))
        Y.append(frame_labels(F["n"], beeps))
        W.append(np.ones(F["n"], np.float32))
    print(f"synthetic: {len(X)} clips")

    esc = [p for p in glob.glob(os.path.join(DATA, "training", "negatives", "esc50", "*", "*.wav"))
           if not os.path.basename(p).startswith("5-")]
    for p in esc:
        add(augment_gain(rng, D.load_wav(p)), None, 2.0)  # real noise: weight up
    print(f"esc-50 folds 1-4: {len(esc)} clips")

    if args.real:
        for r in csv.DictReader(open(os.path.join(DATA, "real", "labels.csv"))):
            if any(h in r["path"] for h in args.holdout):
                print("  holding out", r["path"])
                continue
            x = D.load_wav(os.path.join(DATA, "real", r["path"]))
            F = D.features(x)
            on = D.rule_beep_on(F) & D.dip_mask(F, "T3")
            segs = D.segments(on)
            for _ in range(8):  # the same clip at different levels, with extra noise
                bg = D.load_wav(esc[rng.integers(len(esc))])
                bg = np.resize(bg, len(x)) * rng.uniform(0, 0.5) * np.std(x) / (np.std(bg) + 1e-9)
                xa = augment_gain(rng, x + bg)
                X.append(D.ml_inputs(D.features(xa)))
                Y.append(frame_labels(F["n"], segs))
                W.append(np.full(F["n"], 3.0, np.float32))
        print("real clips added (x8 augmented)")
    return np.concatenate(X), np.concatenate(Y), np.concatenate(W)


def train(X, Y, W, hidden=32, epochs=12, lr=3e-3, batch=1024, seed=0):
    rng = np.random.default_rng(seed)
    d = X.shape[1]
    P = {"W1": rng.standard_normal((d, hidden)).astype(np.float32) * np.sqrt(2 / d),
         "b1": np.zeros(hidden, np.float32),
         "W2": rng.standard_normal((hidden, 1)).astype(np.float32) * np.sqrt(1 / hidden),
         "b2": np.zeros(1, np.float32)}
    m = {k: np.zeros_like(v) for k, v in P.items()}
    v = {k: np.zeros_like(x) for k, x in P.items()}
    pos = (W * Y).sum() / W.sum()
    W = W * np.where(Y > 0.5, 0.5 / pos, 0.5 / (1 - pos))  # balance classes
    t = 0
    for ep in range(epochs):
        order = rng.permutation(len(X))
        loss = 0
        for i in range(0, len(X), batch):
            j = order[i:i + batch]
            x, y, w = X[j], Y[j], W[j]
            h_pre = x @ P["W1"] + P["b1"]
            h = np.maximum(0, h_pre)
            z = (h @ P["W2"] + P["b2"]).ravel()
            p = 1 / (1 + np.exp(-z))
            loss += np.sum(w * -(y * np.log(p + 1e-7) + (1 - y) * np.log(1 - p + 1e-7)))
            g = (w * (p - y) / w.sum())[:, None]
            grads = {"W2": h.T @ g, "b2": g.sum(0)}
            gh = (g @ P["W2"].T) * (h_pre > 0)
            grads["W1"], grads["b1"] = x.T @ gh, gh.sum(0)
            t += 1
            for k in P:
                m[k] = 0.9 * m[k] + 0.1 * grads[k]
                v[k] = 0.999 * v[k] + 0.001 * grads[k] ** 2
                P[k] -= lr * (m[k] / (1 - 0.9 ** t)) / (np.sqrt(v[k] / (1 - 0.999 ** t)) + 1e-8)
        if ep == epochs // 2:
            lr /= 3
        acc = ((D.mlp_forward(P, X[::50]) > 0.5) == (Y[::50] > 0.5)).mean()
        print(f"epoch {ep + 1:2d}  loss {loss / W.sum():.4f}  frame acc (sample) {acc:.3f}")
    return P


def write_header(P, path):
    with open(path, "w") as f:
        f.write("// Generated by tools/detector/train_frame_model.py - do not edit.\n")
        f.write("// Per-frame alarm-beep MLP: in -> hidden (ReLU) -> 1 (sigmoid).\n#pragma once\n")
        d, h = P["W1"].shape
        f.write(f"#define BEEP_MLP_IN {d}\n#define BEEP_MLP_HIDDEN {h}\n")
        for k, arr in P.items():
            vals = ", ".join(f"{x:.6g}f" for x in arr.ravel())
            f.write(f"static const float beep_mlp_{k}[{arr.size}] = {{{vals}}};\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--real", action="store_true", help="also train on data/real clips")
    ap.add_argument("--holdout", nargs="*", default=[], help="real clips to leave out")
    ap.add_argument("--out", default=os.path.join(HERE, "frame_model.npz"))
    args = ap.parse_args()
    rng = np.random.default_rng(0)
    X, Y, W = load_set(args, rng)
    print(f"{len(X)} frames, {Y.mean() * 100:.1f}% beep")
    P = train(X, Y, W)
    P = {k: v.astype(np.float32) for k, v in P.items()}
    np.savez(args.out, **P)
    write_header(P, os.path.splitext(args.out)[0] + ".h")
    print("wrote", os.path.relpath(args.out))


if __name__ == "__main__":
    main()
