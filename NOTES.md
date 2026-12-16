# ESP32-S3 Clap-Triggered Alarm

A copy of the project notes doc (also kept live at
https://claude.ai/code/artifact/2f8ae303-325a-4aa8-af59-80cae7dc3c63), for the
"DHH Fire Alarm" GitHub-connected project to reference alongside the code.

> Mic preamp, ADC biasing and the clap capture rig are documented in
> [docs/preamp-and-clap-capture.md](docs/preamp-and-clap-capture.md). The
> ESP-NOW link to satellite units (e.g. a bed shaker) is documented in
> [docs/esp-now-protocol.md](docs/esp-now-protocol.md). The plan for recognizing
> smoke/CO alarms (rules vs ML, Feather V2 budget, I2S mic) is in
> The retired analog TL072 preamp circuit is documented (for history) in
> [docs/preamp-and-clap-capture.md](docs/preamp-and-clap-capture.md) - see
> Microphone (I2S), below, for the current mic. The ESP-NOW link to
> satellite units (e.g. a bed shaker) is documented in
> [docs/esp-now-protocol.md](docs/esp-now-protocol.md). The real target -
> recognizing actual smoke/CO alarm patterns, not just claps - is in
> [tools/detector/](../tools/detector/) and ported to firmware in Alarm
> detector, below. The design doc for that pipeline is
> [docs/alarm-recognition.md](docs/alarm-recognition.md).

## Overview

An ESP32-S3 DevKitC-1 board (PlatformIO, Arduino framework) that blinks an LED at a fixed rate, listens for a clap, and speaks "fire" through a buzzer while alarming.

- Button 1 arms the system - it starts **listening** for a clap or a real smoke/CO alarm pattern, but isn't alarming yet.
- Two independent detectors run all the time, armed or not: a hand-tuned clap heuristic, and an ML-based T3/T4 (smoke/CO) pattern matcher - see Clap detector and Alarm detector, below. Either one, while listening, triggers the **alarm**: buzzer speech, NeoPixel ring, ESP-NOW broadcast all turn on.
- Button 4 disarms - clears both listening and the alarm, a full reset. You need to press button 1 again to listen again.
- Buttons 2 and 3 record labeled reference clips ("alarm" and "not clap") for offline tuning/retraining - see Clap capture rig, below.
- A status NeoPixel ring shows what the board is doing (see Status NeoPixel, below).
- Whenever the alarm state changes, it broadcasts that over ESP-NOW to any satellite unit listening (e.g. a bed shaker) - see [docs/esp-now-protocol.md](docs/esp-now-protocol.md).

The firmware lives in one file, `src/main.cpp`.

## Hardware & wiring

**Parts:** ESP32-S3 DevKitC-1, 1 plain LED + 330Ω resistor, 1 NeoPixel ring (16 LEDs, GRB data order), 4 momentary push buttons, passive buzzer/piezo module (no onboard oscillator - it must be driven at an audio frequency, it can't just be switched on/off), Adafruit SPH0645 I2S MEMS mic (see Microphone (I2S), below). No potentiometer anymore - the blink rate is fixed in firmware.

| Pin | Connects to | Notes |
| --- | --- | --- |
| GPIO7 | LED 1 (blink) anode, via resistor to GND | Blinks at a fixed rate (`BLINK_INTERVAL_MS`) |
| GPIO5 | Button 1 ("arm"), other leg to GND | Uses the internal pull-up; starts listening for a clap |
| GPIO6 | Button 2 ("record alarm"), other leg to GND | Uses the internal pull-up; saves a labeled "alarm" reference clip over serial - freed up when the rate potentiometer that used to live here was removed |
| GPIO3 | Buzzer I/O pin | Driven as PWM audio (LEDC peripheral). Strapping pin - works fine as an output, but keep it in mind if boot problems ever show up |
| GPIO14 | Mic BCLK | I2S bit clock |
| GPIO12 | Mic LRCL (WS) | I2S word select |
| GPIO13 | Mic DOUT | I2S data in |
| GPIO15 | Button 3 ("record not clap"), other leg to GND | Uses the internal pull-up; saves a labeled ambient-noise reference clip over serial |
| GPIO16 | Button 4 ("disarm"), other leg to GND | Uses the internal pull-up; clears listening and the alarm |
| GPIO17 | Status NeoPixel ring data in | 16 LEDs - see Status NeoPixel, below |
| 3.3V / GND | Mic VCC / GND | Mic's SEL pin is left unconnected - see Microphone (I2S) |

## Microphone (I2S)

An Adafruit SPH0645 I2S MEMS mic, replacing an earlier analog electret-mic-plus-TL072-preamp design entirely (that circuit's retired docs are in [docs/preamp-and-clap-capture.md](docs/preamp-and-clap-capture.md), kept for history). The chip has a fixed, factory-calibrated sensitivity - there's no gain to adjust, no ADC pin, no bias/clamp network.

- **SEL is left unconnected.** The Adafruit breakout (unlike some bare/clone SPH0645 modules) has an onboard pull-down on SEL, defaulting to the left channel, which matches `I2S_CHANNEL_FMT_ONLY_LEFT` in `setupI2sMic()`. If the mic sanity check at boot (see below) comes back silent/near-zero even while talking at it, that assumption is the first thing to check - try `I2S_CHANNEL_FMT_ONLY_RIGHT` instead.
- **The SPH0645 has a well-documented one-bit data-alignment quirk** (a property of the chip itself, not a config option). `sampleMic()` corrects it with a 1-bit left shift before taking the top 16 bits as a normal signed PCM sample. Unlike the old analog mic, there's no DC bias to subtract - a digital mic's output is already signed/centered on its own.
- **Sampling is DMA-paced in hardware** at `FFT_SAMPLE_RATE` (16kHz), so unlike the old `analogRead()`-based mic, nothing in `captureAndCheckForClap()` or `performClipCapture()` needs to busy-wait on `micros()` for correct timing - `i2s_read()` just blocks until the next sample is ready.
- **Mic sanity check:** at boot, `printMicSanityCheck()` samples for a quarter-second and prints the raw min/max - purely informational, nothing gates on it. Pegged near ±32767 even at rest suggests the shift/scaling needs adjusting; staying near-zero even while talking at it suggests a wiring issue (check SEL, and that BCLK/LRCL/DOUT actually match `I2S_BCLK_PIN`/`I2S_LRCL_PIN`/`I2S_DOUT_PIN`).

## Firmware behavior

`loop()` reads the buttons, runs the clap detector, and toggles the blink - all non-blocking.

- **Blink rate:** fixed at `BLINK_INTERVAL_MS` (500ms by default) - was pot-controlled before the potentiometer was removed; change that one constant to adjust it.
- **Listening (`listening` flag):** starts `false`. Button 1 sets it `true`. Button 4 clears it back to `false`, along with the alarm.
- **Alarming (`latched` flag):** starts `false`. The clap detector sets it `true` only when it hears a clap while `listening` is `true`. Button 4 clears it.
- **Speech ("fire"):** on every blink-on, while alarming, the buzzer plays a pre-recorded "fire" sample. Since the ESP32-S3 has no DAC, the sample is 8-bit PCM played back as PWM (a fast fixed carrier whose duty cycle follows the waveform), driven by a hardware timer interrupt so it doesn't block the rest of the loop.
- **Generating the sample:** `tools/make_words.py` uses macOS's `say` + `afconvert` to synthesize a word, trims silence, boosts high frequencies (piezo buzzers reproduce highs much better than lows), and writes it into `src/words.h`. Re-run it with a different word list to change what's spoken.

Earlier iterations of this project also had the buzzer produce a plain adjustable-pitch tone and, separately, cycle through multiple spoken words ("fitter," "happier," "more," "productive") - both were tried and then reverted back to a single fixed pitch/word at the user's request. The current version says only "fire."

## Clap detector

This is a hand-tuned heuristic, not trained machine learning. It samples the mic and runs an FFT to tell a clap apart from other loud sounds, rather than trusting a built-in threshold comparator.

**How it works, every ~16ms window (256 samples at 16kHz):**
1. Sample the mic, remove its DC bias, run an FFT (`arduinoFFT` library).
2. Compute three features from the magnitude spectrum.
3. Flag it as a clap only if all three cross their thresholds, and it's been at least 300ms since the last one (a refractory period, so one clap's decay tail can't double-trigger). On a flag, prints `Clap` to serial - and, if currently listening, sets off the alarm.

| Feature | What it measures | Why it helps |
| --- | --- | --- |
| Energy | Overall loudness | Rejects quiet background noise |
| Spectral flatness | Broadband burst vs. a narrow pitch (0 = pure tone, 1 = white-noise-like) | Rejects hums, tones, and most sustained speech |
| Onset ratio | Loudness now vs. a rolling background average | Rejects sounds that rise gradually, like music, versus a sudden clap |

**Current thresholds (in `src/main.cpp`):** `ENERGY_MIN_THRESHOLD = 3000`, `FLATNESS_MIN_THRESHOLD = 0.35`, `ONSET_MIN_RATIO = 4.0`. These are leftover placeholders from the old analog mic and haven't been retuned at all for the I2S mic's completely different signal characteristics - expect them to need a fresh pass. The firmware prints live `energy / flatness / onsetRatio / background` values over serial every 150ms, plus the `Clap` line when one's detected.

**Future upgrade path:** superseded by the alarm detector below, which is exactly this - a trained model recognizing the real target sound.

## Alarm detector

The actual target: recognizing a real smoke (T3) or CO (T4) alarm's beep pattern, not just a clap. `src/main.cpp`'s alarm-detector section is a best-effort port of [tools/detector/detector.py](../tools/detector/detector.py) - **that Python script is the reference**; it runs on recorded WAVs so it can be tuned/tested offline, and this firmware should behave the same. Any mismatch found by testing the same clip against both is a firmware bug, not a design question. See `tools/detector/README.md` for the full pipeline writeup and current accuracy numbers (Nov 2026: 6/6 on real recordings, both the hand-tuned rules and the ML version).

Stages, run every 16ms hop on the mic:
1. **Features:** a 512-point Hann-windowed FFT (separate from the clap detector's own 256-point one - different window size, different overlap, just fed from the same mic hops); energy/peak-frequency/tonality in the 2.5-4kHz (piezo) and 400-700Hz (low-frequency sounder) bands; an adaptive noise floor per band; 24 log-spaced bands 250Hz-7.5kHz for the ML model.
2. **Beep on/off:** the tiny MLP in `tools/detector/frame_model.h` (84 -> 32 ReLU -> 1 sigmoid, ~2.8k weights, generated by `train_frame_model.py` and included directly into firmware), gated to tonal sound actually in one of the two alarm bands.
3. **Dip test:** a hop only counts as "on" while within a few dB of its band's recent peak, so a beep's room echo isn't mistaken for more beep.
4. **Pattern + confirm:** T3 = three 0.5s beeps 0.5s apart; T4 = four 0.1s beeps 0.1s apart; ±30% tolerance. Confirmed after two matching groups in a row, separated by the pattern's long gap (stray noise in that gap is tolerated).

**Known gap vs. the Python reference:** `detector.py`'s segment/pattern matching is a batch pass that can slide its matching window back and forth over a whole recording's segment list. The firmware sees one hop at a time and can't do that, so stage 4 is reformulated as an online streaming state machine - same rules, applied incrementally as each segment completes, rather than re-verified. Should produce the same results on well-formed alarm patterns; hasn't been checked against the Python version on real recordings yet. `chirps()` (isolated low-battery-chirp reporting) hasn't been ported at all - it doesn't gate the alarm trigger either way.

**Not yet validated on real hardware.** This was ported and built to compile cleanly, but the device hasn't been tested against an actual alarm sound yet. `src/main.cpp` prints a `alarm: hiDb=... loDb=... mlp=... beep=... T3on=... T4on=...` debug line every 500ms, and `ALARM: smoke pattern (T3) confirmed` / `... CO pattern (T4) confirmed` on a real detection - the next step is playing the real recordings from `data/real/` at the mic and checking the firmware's verdict against `python3 tools/detector/detector.py` run on the same clip.

## Status NeoPixel

A 16-LED NeoPixel ring on GPIO17 (RGB data order, not the usual GRB - set via `NEO_GRB` in the `Adafruit_NeoPixel` constructor, after RGB turned out to be wrong for this specific module). Patterns:

- **Startup:** blue, counts up from LED 1 to LED 16 over about a second.
- **Alarming (`latched`):** solid red, blinking on/off every 300ms.
- **Recording an "alarm" reference clip** (button 2): red, breathing (fades in and out).
- **Recording a "not clap" reference clip** (button 3): orange, breathing (fades in and out).
- **Otherwise (rest/listening):** all 16 LEDs together, cycling through the rainbow - doesn't currently distinguish listening from idle. The cycle skips a ~40° margin around red on both sides of the hue wheel (`IDLE_HUE_MIN`/`IDLE_HUE_SPAN` in `src/main.cpp`), so it's never mistakable for the alarm's solid red.

## Clap capture rig

Collects labeled audio clips over serial, to tune or train the detector offline instead of guessing thresholds from the live feature prints alone. See [docs/preamp-and-clap-capture.md](docs/preamp-and-clap-capture.md) for the original design rationale (rolling pre-trigger buffer, why negatives matter, why claps are only a stepping stone toward recognizing smoke/CO sirens) - written for the old analog mic, but the capture design itself is unchanged.

- Press button 2 (GPIO6) for an "alarm" reference, or button 3 (GPIO15) for a "not clap" one; the status NeoPixel breathes red or orange (respectively) while the post-press second is captured.
- Each clip streams over serial (one sample per line) as `CLIP label=alarm rate=16000 samples=...` (or `label=not_clap`), ending with `END`.
- Run `tools/receive_clip.py` on your computer first (`pip3 install pyserial` if needed) - it listens on serial and saves each clip to `data/<label>/NNNN.wav`.
- These feed back into `tools/detector/`, not just the retired rule-based clap thresholds above - see Alarm detector's "Next steps" in `tools/detector/README.md` (a real CO alarm recording especially is still missing).

## Open items & next steps

**Code-adjacent, still pending:**
- Record real `energy` / `flatness` / `onsetRatio` values (quiet, talking, clapping) from the serial monitor and set the clap detector's three thresholds in `src/main.cpp` accordingly.
- Validate the alarm detector against real hardware: play the `data/real/` recordings at the mic, compare the firmware's serial output against `python3 tools/detector/detector.py` on the same clips.
- Record a real CO (T4) alarm through the mic - `tools/detector/README.md` notes there isn't one yet, so T4 numbers are synthetic-only.

**Non-code, to work through:**

| Item | Notes |
| --- | --- |
| Enclosure | Box/panel to mount the board, the LED, NeoPixel, buttons, buzzer, and mic with the mic's diaphragm exposed |
| Panel layout | Where each control sits, labeling, any front-panel graphics |
| Parts sourcing & cost | Confirm exact part numbers/suppliers for the buttons, buzzer, and mic board; total BOM cost |
| Power | USB power only, or add a battery + regulator for portable use |
| Mic placement | How exposed/shielded the mic needs to be so clapping is reliably picked up without excess handling noise |
