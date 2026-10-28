# ESP32-S3 Clap-Triggered Alarm

A copy of the project notes doc (also kept live at
https://claude.ai/code/artifact/2f8ae303-325a-4aa8-af59-80cae7dc3c63), for the
"DHH Fire Alarm" GitHub-connected project to reference alongside the code.

> The retired analog TL072 preamp circuit is documented (for history) in
> [docs/preamp-and-clap-capture.md](docs/preamp-and-clap-capture.md) - see
> Microphone (I2S), below, for the current mic. The ESP-NOW link to
> satellite units (e.g. a bed shaker) is documented in
> [docs/esp-now-protocol.md](docs/esp-now-protocol.md).

## Overview

An ESP32-S3 DevKitC-1 board (PlatformIO, Arduino framework) that blinks an LED, listens for a clap, and speaks "fire" through a buzzer while alarming.

- An LED blinks at a rate set by a potentiometer.
- Button 1 arms the system - it starts **listening** for a clap, but isn't alarming yet.
- When the clap detector hears one while listening, it **alarms**: buzzer speech, NeoPixel ring, ESP-NOW broadcast all turn on. Every detected clap also prints a plain `Clap` line to serial, whether or not the system happens to be listening at the time.
- Button 3 disarms - clears both listening and the alarm, a full reset. You need to press button 1 again to listen again.
- Button 2 records a labeled "not clap" reference clip (ambient noise / things to ignore) for offline tuning - see Clap capture rig, below.
- A status NeoPixel ring shows what the board is doing (see Status NeoPixel, below).
- Whenever the alarm state changes, it broadcasts that over ESP-NOW to any satellite unit listening (e.g. a bed shaker) - see [docs/esp-now-protocol.md](docs/esp-now-protocol.md).

The firmware lives in one file, `src/main.cpp`.

## Hardware & wiring

**Parts:** ESP32-S3 DevKitC-1, 1 plain LED + 330Ω resistor, 1 NeoPixel ring (16 LEDs, RGB data order, not the usual GRB), 10k potentiometer, 3 momentary push buttons, passive buzzer/piezo module (no onboard oscillator - it must be driven at an audio frequency, it can't just be switched on/off), Adafruit SPH0645 I2S MEMS mic (see Microphone (I2S), below).

| Pin | Connects to | Notes |
| --- | --- | --- |
| GPIO7 | LED 1 (blink) anode, via resistor to GND | Blinks at the pot's rate |
| GPIO6 | Potentiometer wiper | Outer legs to 3.3V and GND (not 5V - ADC pin isn't 5V tolerant) |
| GPIO5 | Button 1 ("arm"), other leg to GND | Uses the internal pull-up; starts listening for a clap |
| GPIO3 | Buzzer I/O pin | Driven as PWM audio (LEDC peripheral). Strapping pin - works fine as an output, but keep it in mind if boot problems ever show up |
| GPIO14 | Mic BCLK | I2S bit clock |
| GPIO12 | Mic LRCL (WS) | I2S word select |
| GPIO13 | Mic DOUT | I2S data in |
| GPIO15 | Button 3 ("disarm"), other leg to GND | Uses the internal pull-up; clears listening and the alarm |
| GPIO16 | Button 2 ("not clap"), other leg to GND | Uses the internal pull-up; saves a labeled ambient-noise reference clip over serial |
| GPIO17 | Status NeoPixel ring data in | 16 LEDs - see Status NeoPixel, below |
| 3.3V / GND | Mic VCC / GND | Mic's SEL pin is left unconnected - see Microphone (I2S) |

## Microphone (I2S)

An Adafruit SPH0645 I2S MEMS mic, replacing an earlier analog electret-mic-plus-TL072-preamp design entirely (that circuit's retired docs are in [docs/preamp-and-clap-capture.md](docs/preamp-and-clap-capture.md), kept for history). The chip has a fixed, factory-calibrated sensitivity - there's no gain to adjust, no ADC pin, no bias/clamp network.

- **SEL is left unconnected.** The Adafruit breakout (unlike some bare/clone SPH0645 modules) has an onboard pull-down on SEL, defaulting to the left channel, which matches `I2S_CHANNEL_FMT_ONLY_LEFT` in `setupI2sMic()`. If the mic sanity check at boot (see below) comes back silent/near-zero even while talking at it, that assumption is the first thing to check - try `I2S_CHANNEL_FMT_ONLY_RIGHT` instead.
- **The SPH0645 has a well-documented one-bit data-alignment quirk** (a property of the chip itself, not a config option). `sampleMic()` corrects it with a 1-bit left shift before taking the top 16 bits as a normal signed PCM sample. Unlike the old analog mic, there's no DC bias to subtract - a digital mic's output is already signed/centered on its own.
- **Sampling is DMA-paced in hardware** at `FFT_SAMPLE_RATE` (16kHz), so unlike the old `analogRead()`-based mic, nothing in `captureAndCheckForClap()` or `performClipCapture()` needs to busy-wait on `micros()` for correct timing - `i2s_read()` just blocks until the next sample is ready.
- **Mic sanity check:** at boot, `printMicSanityCheck()` samples for a quarter-second and prints the raw min/max - purely informational, nothing gates on it. Pegged near ±32767 even at rest suggests the shift/scaling needs adjusting; staying near-zero even while talking at it suggests a wiring issue (check SEL, and that BCLK/LRCL/DOUT actually match `I2S_BCLK_PIN`/`I2S_LRCL_PIN`/`I2S_DOUT_PIN`).

## Firmware behavior

`loop()` reads the buttons, runs the clap detector, reads the pot, and toggles the blink - all non-blocking.

- **Blink rate:** the pot value (smoothed with a one-pole filter) maps to a blink interval between 50ms (fast) and 1000ms (slow).
- **Listening (`listening` flag):** starts `false`. Button 1 sets it `true`. Button 3 clears it back to `false`, along with the alarm.
- **Alarming (`latched` flag):** starts `false`. The clap detector sets it `true` only when it hears a clap while `listening` is `true`. Button 3 clears it.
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

**Future upgrade path:** true trained recognition of specific words or sounds (rejecting some, accepting others, the way a wake-word engine does) would need a trained model - e.g. Edge Impulse or TensorFlow Lite Micro. That's a materially bigger project than this heuristic and hasn't been started.

## Status NeoPixel

A 16-LED NeoPixel ring on GPIO17 (RGB data order, not the usual GRB - set via `NEO_GRB` in the `Adafruit_NeoPixel` constructor, after RGB turned out to be wrong for this specific module). Patterns:

- **Startup:** blue, counts up from LED 1 to LED 16 over about a second.
- **Alarming (`latched`):** solid red, blinking on/off every 300ms.
- **Recording a "not clap" reference clip** (button 2): orange, breathing (fades in and out).
- **Otherwise (rest/listening):** all 16 LEDs together, cycling through the rainbow - doesn't currently distinguish listening from idle.

There's also a red-breathing "listening for claps" pattern (`updateBreathingRing` called with red) for recording a positive "clap" reference clip, from when the project had a dedicated clap-capture button - nothing currently calls it, since that button (GPIO15) is now disarm. Worth knowing if you want a way to record positive clap references again.

## Clap capture rig

Collects labeled "not clap" audio clips over serial, to tune or train the detector offline instead of guessing thresholds from the live feature prints alone. See [docs/preamp-and-clap-capture.md](docs/preamp-and-clap-capture.md) for the original design rationale (rolling pre-trigger buffer, why negatives matter, why claps are only a stepping stone toward recognizing smoke/CO sirens) - written for the old analog mic, but the capture design itself is unchanged.

- Press button 2 (GPIO16); the status NeoPixel breathes orange while the post-press second is captured.
- The clip streams over serial (one sample per line) as `CLIP label=not_clap rate=16000 samples=...`, ending with `END`.
- Run `tools/receive_clip.py` on your computer first (`pip3 install pyserial` if needed) - it listens on serial and saves each clip to `data/not_clap/NNNN.wav`.
- `performClipCapture("clap")` (positive clap references) still exists but isn't wired to a button right now - see Status NeoPixel, above.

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
