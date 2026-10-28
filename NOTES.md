# ESP32-S3 Clap-Triggered Alarm

A copy of the project notes doc (also kept live at
https://claude.ai/code/artifact/2f8ae303-325a-4aa8-af59-80cae7dc3c63), for the
"DHH Fire Alarm" GitHub-connected project to reference alongside the code.

> Mic preamp, ADC biasing and the clap capture rig are documented in
> [docs/preamp-and-clap-capture.md](docs/preamp-and-clap-capture.md). The
> ESP-NOW link to satellite units (e.g. a bed shaker) is documented in
> [docs/esp-now-protocol.md](docs/esp-now-protocol.md). The plan for recognizing
> smoke/CO alarms (rules vs ML, Feather V2 budget, I2S mic) is in
> [docs/alarm-recognition.md](docs/alarm-recognition.md).

## Overview

An ESP32-S3 DevKitC-1 board (PlatformIO, Arduino framework) that blinks an LED, speaks "fire" through a buzzer, and arms itself when it hears a clap.

- An LED blinks at a rate set by a potentiometer.
- A buzzer only activates while the system is "armed."
- Clapping near a microphone arms it. A push button disarms it - the button can no longer arm it, only turn it off.
- While armed, the buzzer speaks the word "fire" (synthesized speech, played back as PWM audio) on every blink.
- A status NeoPixel shows what the board is doing (see Status NeoPixel, below).
- Whenever armed/disarmed state changes, it broadcasts that over ESP-NOW to any satellite unit listening (e.g. a bed shaker) - see [docs/esp-now-protocol.md](docs/esp-now-protocol.md).

The firmware lives in one file, `src/main.cpp`.

## Hardware & wiring

**Parts:** ESP32-S3 DevKitC-1, 1 plain LED + 330Ω resistor, 1 NeoPixel (RGB data order, not the usual GRB), 10k potentiometer, 3 momentary push buttons, passive buzzer/piezo module (no onboard oscillator - it must be driven at an audio frequency, it can't just be switched on/off), electret mic + TL072 preamp (see [docs/preamp-and-clap-capture.md](docs/preamp-and-clap-capture.md) for that circuit).

| Pin | Connects to | Notes |
| --- | --- | --- |
| GPIO7 | LED 1 (blink) anode, via resistor to GND | Blinks at the pot's rate |
| GPIO6 | Potentiometer wiper | Outer legs to 3.3V and GND (not 5V - ADC pin isn't 5V tolerant) |
| GPIO5 | Arm/disarm button, other leg to GND | Uses the internal pull-up; disarms the system only - arming only comes from a detected clap. Also triggers a mic gain check (prints to serial) |
| GPIO3 | Buzzer I/O pin | Driven as PWM audio (LEDC peripheral). Strapping pin - works fine as an output, but keep it in mind if boot problems ever show up |
| GPIO8 | Mic preamp output, through the bias/clamp network | ADC1_CH7; raw waveform, sampled for the clap detector and the gain check |
| GPIO15 | "Clap" capture button, other leg to GND | Uses the internal pull-up; saves a labeled clip over serial |
| GPIO16 | "Not clap" capture button, other leg to GND | Uses the internal pull-up; saves a labeled clip over serial |
| GPIO17 | Status NeoPixel data in | Replaces the old separate "armed" LED (GPIO4, now free) and recording LED - see Status NeoPixel, below |
| 3.3V / GND | Preamp supply (see docs/preamp-and-clap-capture.md for the actual rails it needs) | |

GPIO15-16 are for the clap capture rig (see Clap capture rig, below) and aren't needed for normal arm/disarm operation.

## Firmware behavior

`loop()` reads the button, runs the clap detector, reads the pot, and toggles the blink - all non-blocking except the ~16ms clap-detection window (see below).

- **Blink rate:** the pot value (smoothed with a one-pole filter) maps to a blink interval between 50ms (fast) and 1000ms (slow).
- **Arming (`latched` flag):** starts `false`. A detected clap sets it `true`. The button can only set it back to `false` - it no longer toggles arming.
- **Speech ("fire"):** on every blink-on, while armed, the buzzer plays a pre-recorded "fire" sample. Since the ESP32-S3 has no DAC, the sample is 8-bit PCM played back as PWM (a fast fixed carrier whose duty cycle follows the waveform), driven by a hardware timer interrupt so it doesn't block the rest of the loop.
- **Generating the sample:** `tools/make_words.py` uses macOS's `say` + `afconvert` to synthesize a word, trims silence, boosts high frequencies (piezo buzzers reproduce highs much better than lows), and writes it into `src/words.h`. Re-run it with a different word list to change what's spoken.

Earlier iterations of this project also had the buzzer produce a plain adjustable-pitch tone and, separately, cycle through multiple spoken words ("fitter," "happier," "more," "productive") - both were tried and then reverted back to a single fixed pitch/word at the user's request. The current version says only "fire."

## Clap detector

This is a hand-tuned heuristic, not trained machine learning. It samples the mic's raw analog waveform and runs an FFT to tell a clap apart from other loud sounds, rather than trusting the mic board's built-in threshold comparator.

**How it works, every ~16ms window (256 samples at 16kHz):**
1. Sample the mic, remove its DC bias, run an FFT (`arduinoFFT` library).
2. Compute three features from the magnitude spectrum.
3. Flag it as a clap only if all three cross their thresholds, and it's been at least 300ms since the last one (a refractory period, so one clap's decay tail can't double-trigger or fight the button).

| Feature | What it measures | Why it helps |
| --- | --- | --- |
| Energy | Overall loudness | Rejects quiet background noise |
| Spectral flatness | Broadband burst vs. a narrow pitch (0 = pure tone, 1 = white-noise-like) | Rejects hums, tones, and most sustained speech |
| Onset ratio | Loudness now vs. a rolling background average | Rejects sounds that rise gradually, like music, versus a sudden clap |

**Current thresholds (in `src/main.cpp`):** `ENERGY_MIN_THRESHOLD = 3000`, `FLATNESS_MIN_THRESHOLD = 0.35`, `ONSET_MIN_RATIO = 4.0`. These are starting guesses and need tuning against real readings - the firmware prints live `energy / flatness / onsetRatio / background` values over serial every 150ms, plus a `<-- CLAP` tag when one is detected.

**Future upgrade path:** true trained recognition of specific words or sounds (rejecting some, accepting others, the way a wake-word engine does) would need a digital I2S/PDM mic and a trained model - e.g. Edge Impulse or TensorFlow Lite Micro. That's a materially bigger project than this heuristic and hasn't been started.

## Status NeoPixel

One NeoPixel on GPIO17 (RGB data order, not the usual GRB - set via `NEO_RGB` in the `Adafruit_NeoPixel` constructor) replaces the old separate "armed" LED and recording LED. It no longer shows armed vs. disarmed - only what the board is actively doing:

- **Red, solid:** running the mic gain check.
- **Green, solid:** recording a clip capture rig sample ("clap" or "not clap").
- **Otherwise (waiting):** blinks on/off every 250ms, stepping to the next rainbow hue each time it turns on - just a "the board is alive and not currently recording something" heartbeat.

## Mic gain check

Before recording any clips, press the arm/disarm button (GPIO5) and make noise near the mic for the second that follows - it also disarms, which is a no-op if nothing's armed yet. The firmware samples for 1s, tracks the min/max raw ADC reading, and prints a verdict:

- **"CLIPPING AT THE RAILS - decrease gain"** - the signal hit (or nearly hit) 0 or 4095 counts. Turn the gain down.
- **"Outside the ADC's linear range - decrease gain a bit"** - inside the hard rails, but outside the ADC's documented linear region (about 0.15-2.5V). Still worth backing off.
- **"Too quiet - increase gain"** - well inside the linear range, but the peak-to-peak swing is small. Turn the gain up.
- **"Gain looks good"** - in range and loud enough.

It also prints the raw min/max counts and their approximate voltage, so you can log numbers across trials rather than going by the verdict alone. The "loud enough" swing threshold (`GOOD_SWING_MIN_COUNTS` in `src/main.cpp`) is a starting guess, same as the clap detector's thresholds - adjust it if it calls "good" too early or too late relative to what actually sounds clear.

## Clap capture rig

Collects labeled audio clips over serial, to tune or train the detector offline instead of guessing thresholds from the live feature prints alone. See [docs/preamp-and-clap-capture.md](docs/preamp-and-clap-capture.md) for the design rationale (rolling pre-trigger buffer, why negatives matter, why claps are only a stepping stone toward recognizing smoke/CO sirens).

- Press the "clap" button (GPIO15) or "not clap" button (GPIO16); the status NeoPixel turns solid green while the post-press second is captured.
- Each clip streams over serial (one sample per line) as `CLIP label=... rate=16000 samples=...`, ending with `END`.
- Run `tools/receive_clip.py` on your computer first (`pip3 install pyserial` if needed) - it listens on serial and saves each clip to `data/<label>/NNNN.wav`.

## Open items & next steps

**Code-adjacent, still pending:**
- Record real `energy` / `flatness` / `onsetRatio` values (quiet, talking, clapping) from the serial monitor and set the three thresholds in `src/main.cpp` accordingly.

**Non-code, to work through:**

| Item | Notes |
| --- | --- |
| Enclosure | Box/panel to mount the board, the LED, NeoPixel, pot, buttons, buzzer, and mic with the mic's diaphragm exposed |
| Panel layout | Where each control sits, labeling, any front-panel graphics |
| Parts sourcing & cost | Confirm exact part numbers/suppliers for the pot, button, buzzer, and mic board; total BOM cost |
| Power | USB power only, or add a battery + regulator for portable use |
| Mic placement | How exposed/shielded the mic needs to be so clapping is reliably picked up without excess handling noise |
