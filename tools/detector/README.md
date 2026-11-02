# Alarm detector (Python prototype)

The pipeline from [docs/alarm-recognition.md](../../docs/alarm-recognition.md),
running offline on WAV files so it can be tuned before porting to the ESP32.
Every stage uses only what the firmware can do: a 512-point FFT every 16 ms
on 16 kHz audio, a few running levels per band, and a small state machine.

| Stage | Code | What it does |
| --- | --- | --- |
| Features | `features()` | Per frame: peak level, peak frequency and tonality in the 2.5-4 kHz (piezo) and 400-700 Hz (520 Hz sounder) bands, an adaptive noise floor, 24 log bands |
| Beep on/off | `rule_beep_on()` or `ml_beep_on()` | Rules: tone >10 dB over the floor, tonal, steady pitch. ML: an 84->32->1 MLP (`frame_model.npz`, ~2.8k weights; `frame_model.h` has the same weights as C arrays), gated to tonal sound in an alarm band |
| Echo / dip test | `dip_mask()` | A frame only counts while it is near the recent peak, so a beep's room echo isn't mistaken for more beep (10 dB for T3; only a 4 dB dip for T4, whose 0.1 s gaps echo fills) |
| Pattern | `find_groups()` | T3 = 3 beeps of 0.5 s on / 0.5 s off; T4 = 4 beeps of 0.1 s / 0.1 s; ±30% tolerance |
| Confirm | `confirm()` | Two groups in a row separated by the long gap (1.5 s T3, 5 s T4); stray noise in the gap is allowed |

```sh
python3 tools/detector/detector.py some_clip.wav --beep rule   # or --beep ml
python3 tools/detector/evaluate.py --beep rule                 # full scorecard
python3 tools/detector/train_frame_model.py --real             # retrain the MLP (~20 s)
```

`evaluate.py` and training need the data from `tools/dataset/` (see
[docs/training-audio.md](../../docs/training-audio.md)) and the real clips in
`data/real/` (WAVs are git-ignored; a copy is in the project files under
`training-audio/real/`; `data/real/labels.csv` is committed).

## Results so far (Nov 2026)

**Real recordings.** Six Freesound smoke alarm clips, all T3 piezo alarms
at 3.1 to 3.5 kHz (`data/real/labels.csv` has the measured tone and timing).
One (`557484`) has only one beep group before the alarm is unplugged, so
the right answer is *no alert yet*.

| | Rules | ML |
| --- | --- | --- |
| 6 real clips, as recorded | 6/6 correct, alert 6.7 to 10.5 s in | 6/6 (also 6/6 leave-one-out: trained without the clip it's tested on) |
| Same 5 real alarms + unseen noise, 20 / 10 / 5 / 0 dB SNR | 18 / 19 / 17 / 17 of 20 | 19 / 20 / 20 / 16 of 20 |
| False alarms, 16 min of unseen ESC-50 noise (sirens, alarm clocks, horns, glass, household) | 0 | 0 |

**Synthetic test set** (16 s clips with background noise the model never saw, 100 per class):

| | Rules | ML |
| --- | --- | --- |
| Smoke T3, 3 kHz piezo | 60/71 | 63/71 |
| Smoke T3, 520 Hz sounder | 14/15 | 14/15 |
| Smoke T3, fire horn | 4/14 | 2/14 |
| CO T4, piezo | 40/73 | 51/73 |
| CO T4, 520 Hz | 17/27 | 19/27 |
| Look-alike negatives (backup beeper, microwave, alarm clock, low-battery chirp, steady tone) | 100/100 rejected | 100/100 rejected |

Reading this:

- The real smoke alarms are detected by both versions, with no false
  alarms. That's the main goal of this first pass.
- The ML version is slightly better in noise and on CO, and costs about
  2.7k multiply-adds per frame. Keep the rules as the reference; use ML as the
  beep stage once it's checked on the device's own recordings.
- **CO (T4) is the weak spot**: in echoey or noisy rooms the 0.1 s gaps
  disappear. We also have **no real CO recording yet**, so these numbers are
  synthetic only.
- **Fire horns** are mostly missed: the tonality test that rejects noise also
  rejects a buzzy horn. Needs its own rule (or ML without the tonal gate) if
  dorm horns matter.
- Synthetic clips include −5 dB SNR and heavy echo on purpose, so misses there
  overstate how often a real alarm would be missed, and a real alarm keeps
  sounding: a miss in one 16 s window is usually caught in the next.

## Next steps

- Record real alarms through the SPH0645 with `tools/receive_clip.py`,
  especially a CO alarm (T4) and a combo smoke/CO unit, and add them to
  `data/real/labels.csv`.
- Port `features()`, `rule_beep_on()`, `dip_mask()` and the matcher to C in
  `src/`, logging the same values over serial to compare against Python.
