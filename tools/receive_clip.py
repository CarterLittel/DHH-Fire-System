#!/usr/bin/env python3
"""Listen on serial for CLIP streams from main.cpp's clip-capture rig and save
each one as a 16-bit mono WAV file under data/<label>/.

Usage: python3 tools/receive_clip.py [serial_port]
Leave the port off to auto-detect the first matching one (same heuristic
PlatformIO uses: usbmodem/usbserial on macOS, ttyACM/ttyUSB on Linux).
Press Ctrl+C to stop. Requires pyserial: pip3 install pyserial
"""
import glob
import os
import sys
import wave

import serial


def find_port():
    candidates = (
        glob.glob("/dev/cu.usbmodem*") + glob.glob("/dev/cu.usbserial*") +
        glob.glob("/dev/ttyACM*") + glob.glob("/dev/ttyUSB*")
    )
    if not candidates:
        sys.exit("No serial port found - pass one explicitly, e.g. /dev/cu.usbmodem1401")
    return candidates[0]


def next_clip_path(label):
    out_dir = os.path.join(os.path.dirname(__file__), "..", "data", label)
    os.makedirs(out_dir, exist_ok=True)
    existing = [f for f in os.listdir(out_dir) if f.endswith(".wav")]
    n = len(existing) + 1
    while True:
        path = os.path.join(out_dir, f"{n:04d}.wav")
        if not os.path.exists(path):
            return path
        n += 1


def main():
    port = sys.argv[1] if len(sys.argv) > 1 else find_port()
    print(f"Listening on {port} (Ctrl+C to stop)...")
    with serial.Serial(port, 115200, timeout=5) as ser:
        while True:
            line = ser.readline().decode("utf-8", errors="replace").strip()
            if not line.startswith("CLIP "):
                continue

            params = dict(kv.split("=") for kv in line[len("CLIP "):].split())
            label, rate, count = params["label"], int(params["rate"]), int(params["samples"])
            print(f"Receiving '{label}': {count} samples at {rate} Hz...")

            samples = []
            while len(samples) < count:
                row = ser.readline().decode("utf-8", errors="replace").strip()
                if row == "END":
                    print(f"  stream ended early at {len(samples)}/{count} samples")
                    break
                if not row:
                    continue
                try:
                    samples.append(int(row))
                except ValueError:
                    print(f"  skipping unparseable line: {row!r}")

            path = next_clip_path(label)
            with wave.open(path, "wb") as w:
                w.setnchannels(1)
                w.setsampwidth(2)  # 16-bit
                w.setframerate(rate)
                w.writeframes(b"".join(s.to_bytes(2, "little", signed=True) for s in samples))
            print(f"  saved {path} ({len(samples)} samples, {len(samples) / rate:.2f}s)")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\nStopped.")
