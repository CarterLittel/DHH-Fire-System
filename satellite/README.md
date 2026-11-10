# Satellite units (bed shaker, shower light)

Firmware for the remote units the main unit triggers over ESP-NOW. It follows
the contract in [../docs/esp-now-protocol.md](../docs/esp-now-protocol.md):
it turns its output on while `triggered=1` messages keep arriving, and its
button broadcasts the same message back so it can silence (or test) the whole
system.

## Build

This is its own PlatformIO project, separate from the main unit's.

```
pio run -d satellite -e qtpy-s3-shaker -t upload
```

| Env | Board | Unit |
| --- | --- | --- |
| `qtpy-s3-shaker` | QT Py ESP32-S3, no PSRAM, + LiPo BFF | Bed shaker |
| `qtpy-s3-shower` | QT Py ESP32-S3, no PSRAM, + LiPo BFF | Shower light |
| `feather-v2-shaker` | ESP32 Feather V2 | Bed shaker |
| `feather-v2-shower` | ESP32 Feather V2 | Shower light |

## Wiring

| Signal | QT Py S3 | Feather V2 | Notes |
| --- | --- | --- | --- |
| Output (MOSFET gate) | A0 (GPIO18) | A0 (GPIO26) | Logic-level N-MOSFET such as an AO3400, plus a 10k gate-to-GND pull-down |
| Button | A1 (GPIO17) | A1 (GPIO25) | Momentary to GND, internal pull-up |
| Battery sense | A2 (GPIO9) | VBAT (GPIO35) | Already wired on the LiPo BFF / Feather, /2 divider |
| Status | Onboard NeoPixel | Onboard NeoPixel | Dim green = listening, red = alerting, amber blink = low battery |

The load (motor or LED) runs from 5V/USB or the battery through the MOSFET,
**never** from a GPIO or the 3V3 pin. That regulator also feeds the ESP32,
which can reset during radio bursts if a motor or LED shares it.

- **Bed shaker:** put a flyback diode (e.g. 1N5819) across the motor, with the
  cathode on the + side. Pattern: 1 s on / 0.4 s off.
- **Shower light:** use the small COB module that turns on at about 2.5 V
  (about 1.5 W at 5 V). Pattern: 100 ms flash at 1 Hz, kept under 3 Hz for
  seizure safety. The Bridgelux Vesta needs about 34 V and a CC driver, so it
  doesn't fit a small battery unit.

On the QT Py, the LiPo BFF's A2 divider uses up A2. Cut its jumper if A2 is
ever needed for something else.

## Behavior

- A message from the main unit sets the output on or off right away.
- If the output is on and nothing arrives for 60 s (`LINK_TIMEOUT_MS`), it
  turns off. The main unit resends every 1 s while armed, so this only trips
  if the main unit has died.
- The button toggles. While alerting, it broadcasts "off" to every unit. While
  idle, it broadcasts "on" (a system-wide test).

## Not done yet

- **Battery life.** The radio stays on to listen, at roughly 80 to 100 mA, so
  a 500 mAh cell lasts about 5 hours. Run on USB for now. Battery satellites
  will need a power-saving listen scheme.
- These builds haven't been compiled in CI or tested on hardware yet. The
  pin numbers come from the Adafruit pinouts.
