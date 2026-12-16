# Mic preamp and clap capture

> **Retired.** The TL072 preamp circuit below has been replaced entirely by
> an I2S MEMS mic (Adafruit SPH0645) - no preamp, no ADC pin, no gain to
> adjust. See [NOTES.md](../NOTES.md)'s "Microphone (I2S)" section for the
> current mic. Kept here for history; the clap capture rig's design
> rationale (rolling pre-trigger buffer, why negatives matter) is still
> accurate - only the analog front-end parts of this doc are obsolete.

Hardware and test-plan notes for the mic front end and the clap data
collection rig. These notes replace the HW-485 breakout's AOUT feed that
[NOTES.md](../NOTES.md) describes. The mic now goes through a TL072 preamp.

## Mic preamp (built: "Option A")

The preamp is a TL072 non-inverting amplifier with a gain of 11, powered from ±9 V.

The ESP32-S3 ADC only reads 0 to 3.3 V, and the TL072 output is centered on 0 V
and can swing to about ±7 V. Its output therefore has to be **AC coupled,
re-biased to mid-rail (1.65 V), and clamped** before it reaches the ADC pin.
Anything below about -0.3 V or above 3.6 V on a GPIO can damage the pin.

```
TL072 out ──┤├── 1µF ──┬────────── 1k ──┬──────────▶ ADC pin (GPIO8, ADC1_CH7)
                       │                 │
               3.3V ─ 10k                ├─ BAT54S ─▶ 3.3V   (clamp high)
                       │                 ├─ BAT54S ─▶ GND    (clamp low)
                GND ── 10k               └─ 10nF ──▶ GND     (anti-alias)
                 (bias node = 1.65V)
```

- 1 µF with the 10k/10k divider (5k Thevenin) puts the high-pass corner at about 30 Hz.
- The 1k series resistor limits current into the clamp diodes, and with the 10 nF
  capacitor it forms a low-pass filter at about 16 kHz.
- BAT54S: a dual Schottky diode. One side clamps to 3.3 V and the other to GND.

### Alternative (not built): single-supply rail-to-rail op amp

An MCP6002 (or similar rail-to-rail part) on 3.3 V would remove the need for the
±9 V supply and the clamp. Bias the + input at 1.65 V from the same divider and
couple the mic in through 1 µF. Use Rf = 100k and Rg = 10k, with Rg going to GND
through a 10 µF capacitor (gain 11 for audio, gain 1 for DC). The TL072 can't
be used this way. It isn't rail-to-rail, needs about 3 V of headroom on each
rail, and its input can't get close to the negative rail.

### ESP32-S3 ADC settings

- Attenuation: `ADC_ATTEN_DB_12` (called 11 dB in older ESP-IDF versions) gives a range of about 0 to 3.1 V.
- Readings are most linear between about 0.15 V and 2.5 V. Keep the signal's
  peaks in that range, and lower the preamp gain if a nearby siren clips.
- Smoke alarm sirens are at about 3 kHz, so sample at 8 kHz or faster. Use
  continuous (DMA) ADC mode for reliable timing. The current firmware samples
  at 16 kHz.
- Keep the mic on an **ADC1** pin (GPIO 1 to 10). ADC2 stops working while
  Wi-Fi or ESP-NOW is on.

## Clap capture rig (first recognition test)

The goal is to collect labeled recordings of claps and of similar sounds that
aren't claps, then tune or train the detector on them offline.

### Controls

| Control | Function |
| --- | --- |
| Button "clap" | Save a clip labeled `clap` |
| Button "not clap" | Save a clip labeled `not_clap` |
| LED "recording" | On while the post-press part of a clip is being captured |

### Capture design

1. **Rolling buffer.** Keep the last ~1 s of audio in a ring buffer at all
   times. When either button is pressed, save **0.5 s before the press and
   1 s after it**. Then a clap that lands right as the button is pressed isn't
   missed, and press timing doesn't matter.
2. **Store clips on the computer, not the ESP32.** Stream each clip over USB
   serial with its label. A small Python script on the computer saves each one
   as a WAV file (e.g. `data/clap/0001.wav`). That allows plotting waveforms
   and spectra, and tuning thresholds, without reflashing.
3. **Collect negatives.** Use the "not clap" button for talking, a door
   closing, keys dropping, a knock on a table and similar sounds. Without
   these, there's no way to tell whether the detector recognizes claps or just
   reacts to anything loud.

### Detector approach

Start with rules before any ML. A clap is a sudden jump in loudness that dies
away within about 50 ms, with its energy spread across many frequencies (high
spectral flatness). The existing energy, flatness and onset-ratio features in
`src/main.cpp` match this. Use the recorded clips to set their thresholds.

### Why claps are only a stepping stone

A clap is a short broadband burst. A smoke or CO alarm is a steady tone at about
3 kHz, beeping in a pattern: three beeps for smoke (T3) and four for CO (T4).
Claps are good for proving out the capture setup. The next test should use
smoke and CO alarm recordings played from a phone, so the detector gets tuned
on the sound it actually needs to catch.

## ESP32-S3 N16R8 pin notes

| Pins | Status |
| --- | --- |
| GPIO 0, 3, 45, 46 | Strapping pins (they set the boot mode). Avoid them for buttons or anything that drives them at boot. GPIO3 currently drives the buzzer. That works, but keep it in mind if boot problems show up. |
| GPIO 35, 36, 37 | Used by the board's PSRAM (octal). Don't use them. |
| GPIO 19, 20 | USB D- / D+. Don't use them. |
| GPIO 1 to 10 | ADC1, so analog inputs go here. GPIO 4 to 8 are already used (see NOTES.md). |

Suggested free pins for the capture rig: **GPIO15** "clap" button,
**GPIO16** "not clap" button, **GPIO17** recording LED (GPIO17 was freed when
the mic's DOUT stopped being used).

- Buttons: wire each one between the pin and GND, use `INPUT_PULLUP`, and debounce for about 30 ms.
- LED: use a 330 Ω series resistor, which gives about 4 mA from 3.3 V.
