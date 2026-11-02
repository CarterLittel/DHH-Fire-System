#!/usr/bin/env python3
"""Search Freesound for real smoke/CO alarm recordings (and hard negatives),
keep only CC0 and CC-BY sounds, and save them as 16 kHz mono 16-bit WAV.

Freesound labels are noisy (a "smoke alarm" upload may be a low-battery chirp
or an alarm in a TV show), so every clip lands in a review folder per query,
not a final label. Listen, then move each file into data/training/real/<label>/.

Setup (once):
  1. Make a free account at https://freesound.org and create an API key at
     https://freesound.org/apiv2/apply  (the "Client secret/Api key" value).
  2. export FREESOUND_API_KEY=...
Usage:
    python3 tools/dataset/fetch_freesound.py               # default queries
    python3 tools/dataset/fetch_freesound.py --max 50 --query "co detector"
Output: data/training/freesound_review/<query>/<id>_<name>.wav + manifest.csv
(manifest has the author, license and URL each CC-BY clip must be credited with).

Token auth only gets the HQ MP3 preview (128 kbps, 44.1 kHz), not the original
file; that's plenty for a 16 kHz model. Needs: ffmpeg on PATH.
"""
import argparse
import csv
import json
import os
import re
import subprocess
import sys
import urllib.parse
import urllib.request

API = "https://freesound.org/apiv2"
ROOT = os.path.join(os.path.dirname(__file__), "..", "..", "data", "training")
LICENSE_FILTER = 'license:("Creative Commons 0" OR "Attribution")'

DEFAULT_QUERIES = {
    # positives (expect T3 three-beep, or T4 four-beep for CO)
    "smoke_alarm": "smoke alarm",
    "smoke_detector": "smoke detector",
    "fire_alarm": "fire alarm",
    "co_alarm": "carbon monoxide alarm",
    "co_detector": "co detector",
    # hard negatives
    "battery_chirp": "smoke detector chirp battery",
    "microwave_beep": "microwave beep",
    "alarm_clock": "alarm clock beep",
    "backup_beeper": "truck reversing beep",
    "police_siren": "police siren",
    "ambulance_siren": "ambulance siren",
    "car_alarm": "car alarm",
    "oven_timer": "oven timer beep",
    "phone_ring": "phone ringing",
    "doorbell": "doorbell",
    "kettle_whistle": "kettle whistle",
}

# Clips checked by hand on freesound.org (Nov 2026). Always fetched.
PINNED = {
    680073: "smoke_alarm",     # jess90 "Smoke alarm.wav", CC0, 32 s, real alarm at 4 AM
    372087: "battery_chirp",   # PostYourOwnBalls "fire alarm beeping in the morning", CC0, 2 s
    369879: "alarm_clock",     # SpliceSound "Alarm clock beep distant perspective", CC0, 11 s
}

FIELDS = "id,name,username,license,duration,samplerate,previews,url,tags"


def get(path, key, **params):
    params["token"] = key
    url = f"{API}{path}?{urllib.parse.urlencode(params)}"
    with urllib.request.urlopen(url, timeout=60) as r:
        return json.load(r)


def fetch_bytes(url):
    with urllib.request.urlopen(url, timeout=120) as r:
        return r.read()


def to_wav16k(raw, out):
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-i", "pipe:0",
                    "-ac", "1", "-ar", "16000", "-sample_fmt", "s16", out],
                   input=raw, check=True)


def short_license(url):
    if "zero" in url:
        return "CC0 1.0"
    if "/by/" in url:
        return "CC BY " + (re.findall(r"/by/([\d.]+)", url) or ["?"])[0]
    return url


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--max", type=int, default=30, help="results per query")
    ap.add_argument("--max-duration", type=float, default=120)
    ap.add_argument("--query", action="append", help="custom query (repeatable)")
    ap.add_argument("--out", default=os.path.join(ROOT, "freesound_review"))
    args = ap.parse_args()
    key = os.environ.get("FREESOUND_API_KEY")
    if not key:
        sys.exit("Set FREESOUND_API_KEY (see the docstring at the top of this file).")

    queries = ({re.sub(r"\W+", "_", q): q for q in args.query}
               if args.query else DEFAULT_QUERIES)
    found = {}  # id -> (folder, sound)
    for sid, folder in PINNED.items():
        try:
            found[sid] = (folder, get(f"/sounds/{sid}/", key, fields=FIELDS))
        except Exception as e:  # deleted sound, etc.
            print(f"pinned {sid}: {e}")
    for folder, q in queries.items():
        res = get("/search/text/", key, query=q, fields=FIELDS,
                  filter=f"{LICENSE_FILTER} duration:[0.5 TO {args.max_duration}]",
                  sort="score", page_size=min(args.max, 150))
        for s in res["results"]:
            found.setdefault(s["id"], (folder, s))
        print(f"{q!r}: {len(res['results'])} results")

    rows = []
    for sid, (folder, s) in found.items():
        lic = short_license(s["license"])
        if not (lic.startswith("CC0") or lic.startswith("CC BY")):
            continue  # pinned sound whose license changed
        d = os.path.join(args.out, folder)
        os.makedirs(d, exist_ok=True)
        name = re.sub(r"[^\w.-]+", "_", s["name"])[:60]
        out = os.path.join(d, f"{sid}_{name}.wav")
        if not os.path.exists(out):
            try:
                to_wav16k(fetch_bytes(s["previews"]["preview-hq-mp3"]), out)
            except Exception as e:
                print(f"skip {sid}: {e}")
                continue
        rows.append([os.path.relpath(out, args.out), folder, sid, s["name"], s["username"],
                     lic, s["url"], round(s["duration"], 2), s.get("samplerate")])
    with open(os.path.join(args.out, "manifest.csv"), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["path", "query_folder", "freesound_id", "name", "author",
                    "license", "url", "duration_s", "original_samplerate"])
        w.writerows(rows)
    print(f"Saved {len(rows)} clips to {os.path.normpath(args.out)}")


if __name__ == "__main__":
    main()
