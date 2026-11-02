#!/usr/bin/env python3
"""Download hard-negative and background clips from ESC-50 and convert them to
16 kHz mono 16-bit WAV (the rate the firmware samples the mic at).

ESC-50 (https://github.com/karolpiczak/ESC-50) is 2000 five-second clips in 50
classes, cut from Freesound recordings. It has no smoke-alarm class, but it has
the sounds the detector must NOT fire on: sirens, alarm clocks, car horns,
church bells, glass breaking, a crying baby, appliances, and so on.

License: ESC-50 is CC BY-NC 3.0 (attribution, non-commercial). Fine for
prototyping and for training a student/research model; swap in CC0/CC-BY
material before shipping a commercial product. The manifest written next to
the audio keeps the source file id for attribution.

Usage:
    python3 tools/dataset/fetch_esc50.py                  # default class list
    python3 tools/dataset/fetch_esc50.py --classes siren clock_alarm
    python3 tools/dataset/fetch_esc50.py --all            # all 50 classes
Output: data/training/negatives/esc50/<class>/<file>.wav + manifest.csv
Needs: ffmpeg on PATH.
"""
import argparse
import csv
import io
import os
import subprocess
import sys
import urllib.request
from concurrent.futures import ThreadPoolExecutor

BASE = "https://raw.githubusercontent.com/karolpiczak/ESC-50/master"
ROOT = os.path.join(os.path.dirname(__file__), "..", "..", "data", "training")

# Alarm-like hard negatives first, then everyday household background.
HARD_NEGATIVES = [
    "siren", "clock_alarm", "car_horn", "church_bells", "glass_breaking",
    "crying_baby", "clock_tick", "mouse_click", "keyboard_typing",
    "door_wood_knock", "clapping",
]
BACKGROUND = [
    "vacuum_cleaner", "washing_machine", "toilet_flush", "pouring_water",
    "water_drops", "brushing_teeth", "snoring", "laughing", "footsteps",
    "crackling_fire", "rain", "engine", "train",
]


def fetch(url):
    with urllib.request.urlopen(url, timeout=60) as r:
        return r.read()


def convert(raw, out_path):
    subprocess.run(
        ["ffmpeg", "-loglevel", "error", "-y", "-i", "pipe:0",
         "-ac", "1", "-ar", "16000", "-sample_fmt", "s16", out_path],
        input=raw, check=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--classes", nargs="*")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--out", default=os.path.join(ROOT, "negatives", "esc50"))
    args = ap.parse_args()

    meta = list(csv.DictReader(io.StringIO(fetch(f"{BASE}/meta/esc50.csv").decode())))
    if args.all:
        wanted = sorted({m["category"] for m in meta})
    else:
        wanted = args.classes or HARD_NEGATIVES + BACKGROUND
    rows = [m for m in meta if m["category"] in wanted]
    if not rows:
        sys.exit(f"No clips matched {wanted}")

    def job(m):
        d = os.path.join(args.out, m["category"])
        os.makedirs(d, exist_ok=True)
        out = os.path.join(d, m["filename"])
        if not os.path.exists(out):
            convert(fetch(f"{BASE}/audio/{m['filename']}"), out)
        return m

    done = 0
    with ThreadPoolExecutor(8) as ex:
        for _ in ex.map(job, rows):
            done += 1
            if done % 50 == 0 or done == len(rows):
                print(f"{done}/{len(rows)}")

    with open(os.path.join(args.out, "manifest.csv"), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["path", "category", "hard_negative", "fold",
                    "freesound_id", "license", "source"])
        for m in rows:
            w.writerow([f"{m['category']}/{m['filename']}", m["category"],
                        m["category"] in HARD_NEGATIVES, m["fold"], m["src_file"],
                        "CC BY-NC 3.0", "ESC-50 (Piczak 2015)"])
    print("Wrote", os.path.normpath(args.out))


if __name__ == "__main__":
    main()
