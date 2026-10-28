# Alarm recognition: approach and hardware budget

A copy of the planning doc (also kept live at
https://claude.ai/artifact/U7VFZCKaCECd6xJHfUch7V), as of 2026-10-28. Specs and
timings below are from memory of the datasheets and standards and are
approximate; verify them on hardware and against real recordings.

## Short answer

Build a rule-based detector first, and design it so a small ML model can be
added later as one stage of it (a hybrid). Smoke and CO alarms are required to
beep in fixed, published patterns (T3 and T4), and that pattern is what
separates them from police sirens, which sweep in pitch and never go silent on
that rhythm. Rules can catch that reliably with no training data, and they are
easy to test and explain, which matters for a safety device.

ML earns its place for the cases rules handle badly: building fire horns in
dorms and hotels, overlapping alarms in a reverberant hallway, and alarms heard
through a closed door. The Feather V2 can run a small model, but with much less
headroom than an ESP32-S3. The capture rig is the right first step either way,
because both approaches need labeled recordings to tune or train on.

## Decisions (2026-10-28)

- **Mic:** the electret mic and TL072 preamp are dropped in favor of an I2S
  MEMS mic. It runs on 3.3 V, needs no preamp, clamp or ADC pin, and avoids
  the ESP32's noisy, nonlinear ADC.
- **Board:** plan on the Adafruit Feather V2 (ESP32-PICO-V3-02), which we have
  on hand. Keep the code portable so a later move to Adafruit's ESP32-S3
  Feather is small (see Portability, below).

## What it must catch and what it must ignore

The timing pattern is the strongest signal, because it is standardized and
almost nothing else copies it. Pitch helps, but varies more by brand than the
timing does.

| Sound | Pitch | Timing | Alert? | What separates it |
| --- | --- | --- | --- | --- |
| Smoke alarm, T3 | Steady tone, about 2.9 to 3.5 kHz, with harmonics | 0.5 s on, 0.5 s off, three times, then 1.5 s off; repeats every 4 s | Yes, fire | Reference pattern |
| CO alarm, T4 | Steady tone, about 3 kHz | 0.1 s on, 0.1 s off, four times, then about 5 s off | Yes, CO | Reference pattern |
| Low-frequency sounder | 520 Hz square wave | T3 | Yes, fire | Common in commercial sleeping rooms (hotels, dorms). A 3 kHz-only detector misses it |
| Building fire horn | Broadband buzz | Usually T3 | Yes, fire | Same timing, very different spectrum |
| Voice evacuation system | Speech, often between T3 tones | Varies | Yes, fire | Hard for rules; a good case for ML |
| Low-battery chirp | Same tone as the alarm | One chirp every 30 to 60 s | Separate "replace battery" alert | One chirp, no repeat within 4 s |
| Police, fire truck, ambulance siren | Sweeps roughly 0.6 to 1.6 kHz | Continuous, no gaps | No | Pitch never holds still; no on/off rhythm |
| Truck backup beeper | Steady, about 1 to 1.2 kHz | Even on/off, about 1 per second | No | Wrong pitch; no 1.5 s gap after every third beep |
| Microwave, oven, phone, watch alarms | Steady tones | Irregular or short bursts | No | Pattern doesn't match T3 or T4 |
| Kettle whistle | Tonal, 1 to 3 kHz, drifting | Continuous | No | No gaps |
| Our own buzzer and speech | Our playback | Whatever we play | Never | Mute the detector while we play |
| Alarm sound on TV | Same as the real thing | Same | Tolerable | Accept as a false positive |

Two real-world effects matter more than any single sound. **Reverb** fills the
off gaps, so the detector must look for a relative drop in level, not silence.
**Several interconnected alarms** sound together but slightly out of sync,
which smears the gaps.

## What the Feather V2 gives us

| | Feather V2 (ESP32-PICO-V3-02) | ESP32-S3 (DevKit N16R8 / S3 Feather) |
| --- | --- | --- |
| CPU | 2 × Xtensa LX6, 240 MHz, single-precision FPU | 2 × Xtensa LX7, 240 MHz, FPU + vector (SIMD) instructions |
| Internal RAM | 520 KB | 512 KB |
| PSRAM | 2 MB (quad SPI) | Up to 8 MB (octal on the N16R8); varies by S3 Feather variant |
| Flash | 8 MB | Up to 16 MB |
| Bluetooth | Classic + BLE 4.2 | BLE 5 only |
| Built in | LiPo charger, USB-C | LiPo charger on the S3 Feather |

- **CPU:** a 512-point FFT every 32 ms at 16 kHz is well under 5% of one core
  with ESP-DSP. A small audio classifier (roughly 20 to 50 K int8 weights)
  needs on the order of 20 to 60 KB of flash and 10 to 40 KB of RAM. Without
  the S3's vector instructions, inference is several times slower, but still
  likely tens of milliseconds per one-second window.
- **RAM is the tight part.** With Wi-Fi and Bluetooth both running, free
  internal heap on an original ESP32 can drop to around 100 KB. Use NimBLE
  instead of Bluedroid, keep DMA buffers in internal RAM, and put a model
  arena or long audio history in PSRAM.
- **Re-check on the V2:** the earlier finding that mesh, BLE and Wi-Fi fit on
  one S3 needs re-testing on this board.

### Portability to the S3 Feather

Both chips share the Arduino / ESP-IDF APIs for Wi-Fi, ESP-NOW, BLE, I2S and
ESP-DSP, and ESP-NN picks up the S3's faster kernels automatically. To keep a
later move small:

- Keep pin numbers in one per-board header.
- Don't use the V2's DAC or Bluetooth Classic (the S3 has neither).
- Build both boards as separate environments in `platformio.ini`.

## Three ways to build the detector

| | Rule-based DSP | Small ML model | Hybrid |
| --- | --- | --- | --- |
| How it works | FFT finds a steady tone in a band; a state machine checks on/off timing against T3 and T4 | A trained classifier (Edge Impulse or TensorFlow Lite Micro) labels each ~1 s window | Rules handle timing; ML decides "is an alarm-like sound on right now?" or vetoes doubtful detections |
| Training data | None to start; recordings to tune thresholds | Hundreds to thousands of labeled clips, especially negatives | Moderate |
| Standard smoke/CO alarms | Very well | Well, with enough brands | Very well |
| Rejects police sirens | Very well | Well, if sirens are in the training set | Very well |
| Horns, voice evac, 520 Hz | Needs extra rules; voice is hard | Good, if in the data | Good |
| Reverb, overlap, through a door | Fragile | More robust | More robust |
| Feather V2 cost | Trivial | Fits, tightest with Wi-Fi + BLE | Same as ML, smaller model |
| Explaining an error | Easy | Hard | Mostly easy |
| Main risk | Misses an unusual alarm | Fails silently on unfamiliar sounds | More moving parts |

A missed fire is far worse than a false alarm, but frequent false alarms teach
people to ignore the device. Rules let us reason about both kinds of error
directly.

## Recommended design

A pipeline of small stages, with the per-frame "is a beep on?" decision kept
as one swappable function (rules now, ML later).

1. **Capture:** 16 kHz audio from the I2S mic via DMA. Mute detection while
   our own buzzer or speech plays.
2. **Frame features, every 16 to 32 ms:** FFT with ESP-DSP. Energy in the
   alarm bands (about 2.5 to 4 kHz, plus 400 to 700 Hz for 520 Hz sounders),
   the strongest peak's frequency, and how tonal the frame is.
3. **Beep on/off per frame:** "on" when band energy is well above an adapting
   background and the peak is narrow and steady. Steady pitch rejects sirens.
   *This is the stage ML can replace later.*
4. **Pattern matcher:** a state machine measures on/off durations with about
   ±20 to 30% tolerance and looks for T3 and T4.
5. **Confirmation:** trigger after two full matching cycles (about 8 s for
   T3). A single chirp goes to a separate "low battery nearby" alert.
6. **Logging:** print features and state changes over serial so a miss or
   false trigger can be traced to its stage.

The same feature code runs in Python on recorded WAVs, so thresholds are tuned
offline and then copied into the firmware.

## Training and test data

- **Real alarms on our device:** 3 to 5 brands (e.g. Kidde, First Alert,
  X-Sense, plus a combo smoke/CO unit), recorded in the same room, the next
  room, through a closed door, and two at once out of sync.
- **Phone playback:** fine for 3 kHz tones, sirens and voice evacuation; poor
  for 520 Hz.
- **Negatives (most important):** sirens, backup beepers, microwaves, phone
  alarms, TV, music, talking, showers, kettles, our own buzzer.
- **Public datasets** (check licenses): AudioSet, FSD50K, ESC-50,
  UrbanSound8K.
- **Capture rig changes:** labels like `smoke`, `co`, `siren`, `other`, and
  8 to 10 s clips (one T3 cycle is 4 s). Also log long unlabeled stretches of
  everyday noise to measure the false alarm rate.

Keep a held-out test set that is never used for tuning.

## Next steps

- [ ] Finish the clap test; it proves the capture rig and the tuning loop.
- [ ] Port capture and the capture rig to the I2S MEMS mic.
- [ ] On the Feather V2, measure free heap with Wi-Fi, ESP-NOW and NimBLE running.
- [ ] Buy 3 to 5 smoke and CO alarms and record them.
- [ ] Build the rule-based T3/T4 detector, tuned in Python first.
- [ ] Measure it on the held-out set, then decide whether ML is needed and where.
