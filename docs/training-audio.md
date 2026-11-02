# Training audio for the alarm detector

Where to get smoke alarm, CO alarm and "not an alarm" audio for tuning the
rule-based detector and training the ML model described in the alarm
recognition plan, with what each source's license allows. Everything is
converted to **16 kHz mono 16-bit WAV**, the rate the firmware samples the I2S
mic at (`FFT_SAMPLE_RATE` in `src/main.cpp`).

## Short version

There is no large, clean, permissively licensed dataset of real T3/T4
recordings. So the plan is three layers:

1. **Synthetic T3/T4 alarms** (`tools/dataset/synth_alarms.py`): unlimited,
   exactly labeled, and covering 3 kHz piezo, 520 Hz low-frequency sounders and
   fire horns, mixed into real background noise. Good for the rule-based
   detector and for pre-training.
2. **Real negatives** from ESC-50 (`tools/dataset/fetch_esc50.py`): sirens,
   alarm clocks, car horns, glass breaking, appliances and household noise.
3. **Real alarms** from Freesound (`tools/dataset/fetch_freesound.py`, needs a
   free API key), AudioSet and, most valuable of all, **our own recordings**
   of real alarms through the actual mic with the clip-capture rig
   (`tools/receive_clip.py`). Synthetic data can't model the real mic and room,
   so the test set should be real recordings only.

```sh
python3 tools/dataset/fetch_esc50.py          # ~45 s, ~150 MB, 960 clips
python3 tools/dataset/synth_alarms.py --n 200 # ~15 s, ~190 MB, 600 clips
export FREESOUND_API_KEY=...                  # https://freesound.org/apiv2/apply
python3 tools/dataset/fetch_freesound.py      # then listen and sort by hand
```

Everything lands in `data/training/` (git-ignored; it's large and the scripts
rebuild it). Needs Python 3 with numpy, and ffmpeg.

## Sources

| Source | What's in it for us | Format | License | Status |
| --- | --- | --- | --- | --- |
| Synthetic (`synth_alarms.py`) | T3 smoke (piezo 2.8 to 3.6 kHz, 520 Hz square, 250 to 700 Hz horn), T4 CO, plus look-alike negatives | 16 kHz, 10 s clips, exact beep times in `labels.csv` | Ours | Built and checked |
| [ESC-50](https://github.com/karolpiczak/ESC-50) | No alarm class. 40 clips each of siren, clock_alarm, car_horn, church_bells, glass_breaking, crying_baby, and household noise | 44.1 kHz, 5 s, converted to 16 kHz | **CC BY-NC 3.0** (non-commercial) | Built (24 classes, 960 clips) |
| [Freesound](https://freesound.org) | The only easy source of real smoke/CO alarm recordings; also sirens, microwaves, alarm clocks | Varies (22 to 96 kHz); API gives 44.1 kHz MP3 previews | Per clip; the script keeps CC0 and CC BY only | Script ready; untested here (see below) |
| [AudioSet](https://research.google.com/audioset/dataset/smoke_detector_smoke_alarm.html) | "Smoke detector, smoke alarm" `/m/01y3hg`: 548 labeled 10 s clips. Also Fire alarm `/m/0c3f7m`, Siren `/m/03kmc9`, Alarm clock `/m/046dlr`, Buzzer `/m/030rvx`, Microwave oven `/m/0fx9l`, Beep `/m/02fs_r` | YouTube segments; you download them yourself | Labels CC BY 4.0; the audio is YouTube content, fine for research, not redistributable | Not downloaded |
| [FSD50K](https://zenodo.org/records/4060432) | 51k Freesound clips over 200 AudioSet classes, incl. the Alarm family; check `vocabulary.csv` for exact classes | 44.1 kHz 16-bit WAV, 24.7 GB | CC BY overall; per-clip CC0 / CC BY / CC BY-NC | Not downloaded (too big; pull the classes you need) |
| DCASE 2017 Task 4 | AudioSet subset of warning sounds: car alarm, reversing beeps, police/ambulance/fire-engine/civil-defense sirens | YouTube, 10 s | As AudioSet | Not downloaded |
| Our own recordings | Real alarms (test button), dorm/hotel 520 Hz sounders, real kitchens and bedrooms, through the SPH0645 | 16 kHz WAV via `receive_clip.py` | Ours | To do |

### Real alarm clips checked by hand on Freesound

The Freesound script always fetches these, then adds search results:

| Clip | License | Notes | Use as |
| --- | --- | --- | --- |
| [Smoke alarm.wav by jess90](https://freesound.org/people/jess90/sounds/680073/) | CC0 | 32 s, 22.05 kHz mono, a real alarm going off at 4 AM | Positive (listen to confirm the pattern) |
| [fire alarm beeping in the morning by PostYourOwnBalls](https://freesound.org/people/PostYourOwnBalls/sounds/372087/) | CC0 | 2 s, 44.1 kHz, an alarm that "beeps at random times", i.e. a low-battery chirp | Hard negative / "chirp" |
| [Alarm clock beep distant perspective by SpliceSound](https://freesound.org/people/SpliceSound/sounds/369879/) | CC0 | 11 s, 96 kHz stereo | Hard negative |

Also worth a listen once you have an account (I couldn't read their license
pages from here): SpliceSound's
[Smoke Alarm pack](https://freesound.org/people/SpliceSound/packs/20813/)
(close and next-room perspectives, which is exactly the variety we need),
[Smoke alarm battery low](https://freesound.org/people/Techienanna/sounds/419239/),
[Fire Alarm Loop](https://freesound.org/people/theplax/sounds/609721/) (a
student-flat alarm test, 48 kHz) and
[BS Fire Alarm](https://freesound.org/people/AdamWeeden/sounds/255180/) (UK
alternating tone, not T3, a useful edge case).

Freesound labels are noisy, so `fetch_freesound.py` puts clips in
`data/training/freesound_review/<query>/` and you sort them into
`data/training/real/<label>/` by ear. Its `manifest.csv` has author, license
and URL; CC BY clips must be credited if we publish the model or data.

## What the synthetic set models

Patterns follow the temporal codes in the alarm recognition plan, with up to
±20% timing jitter (one real alarm ran 15% fast) and a random start point in the cycle (so clips start
mid-pattern, as the device will hear them):

- **T3 smoke**: 0.5 s on, 0.5 s off ×3, then 1.5 s off. Tones: piezo
  2.8 to 3.6 kHz with random 2nd/3rd harmonics and vibrato (60% of clips),
  520 Hz square wave (20%), buzzy 250 to 700 Hz horn (20%).
- **T4 CO**: 0.1 s on, 0.1 s off ×4, then 5 s off. Piezo (75%) or 520 Hz.
- **Negatives**, chosen to share one feature of a real alarm each:
  backup beeper (right on/off rhythm, wrong pitch, no 1.5 s gap), microwave
  (1 to 5 beeps then silence), alarm clock (four short beeps like T4 but
  repeating every ~1 s), low-battery chirp (right pitch, single chirp), steady
  tone or slow sweep (kettle, test tone).
- **Acoustics**: synthetic room reverb (RT60 0.15 to 0.9 s, direct-to-reverb ratio −6 to +12 dB) on 85% of clips,
  a "through a door" low-pass on 30%, background from the ESC-50 clips (or
  coloured noise) at −5 to +25 dB SNR, an 80 Hz low cut for the MEMS mic, and
  random level from −30 to −3 dBFS.

`labels.csv` records tone frequency, SNR, whether it's muffled, and every beep
as `start+duration` in seconds, so the rule-based detector's timing can be
scored exactly.

## Gaps and caveats

- **License for a product.** ESC-50 is non-commercial. For a shipped model,
  use the synthetic set, our own recordings, and CC0/CC BY Freesound or FSD50K
  clips only.
- **Freesound from here.** This cloud workspace can't reach freesound.org,
  Zenodo, Hugging Face or YouTube (network policy), so the Freesound script was
  written against the documented API but not run. Run it from a laptop.
- **Real data matters most.** Plan to record several brands of alarm (test
  button), a 520 Hz sounder in a dorm or hotel if possible, and hours of
  unlabeled bedroom/kitchen/TV audio as negatives. Keep a real-only test set
  and never tune on it.
- **Missing negatives** still worth adding: TV and music, speech, dishwasher
  and dryer end-of-cycle beeps, phone timers, and voice evacuation messages
  (a positive the synthetic set doesn't cover).
