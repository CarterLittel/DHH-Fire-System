# Shower unit

A battery or USB powered satellite for the bathroom. It flashes three bright COB
LEDs while the DHH main unit's alarm is active. Its one button silences it and
turns the alarm off across the system.

- **Board:** Adafruit QT Py ESP32-S3 (no PSRAM) on an Adafruit LiPo BFF
- **Firmware:** [`src/shower/main.cpp`](../src/shower/main.cpp), env `shower`
- **Link:** ESP-NOW, same as the motor and light units ([protocol](esp-now-protocol.md))

## Behavior

| State | COB LEDs | Onboard NeoPixel |
| --- | --- | --- |
| Idle, listening | Off | Dim green |
| Alarm active | Flash 250 ms on / 250 ms off at 75% brightness | Flashing red |
| Silenced by the button | Off | Yellow |

**The button:**
- **During an alarm:** pressing it silences this unit and broadcasts "cleared",
  which turns off the main unit and every other satellite in range.
- **If the main unit misses the "cleared" message:** this unit stays silenced on
  its own and re-sends "cleared" every second.
- **When the alarm ends:** a "cleared" message arrives, or 3 s pass with no
  messages, and the unit goes back to idle.

## Wiring

### QT Py pins

| QT Py pin | GPIO | Connects to | Notes |
| --- | --- | --- | --- |
| A0 | 18 | COB 1 transistor base, through 1 kΩ | PWM 5 kHz, 8-bit, active LOW |
| A1 | 17 | COB 2 transistor base, through 1 kΩ | Same |
| A2 | 9 | COB 3 transistor base, through 1 kΩ | Same |
| A3 | 8 | Off button, other side to GND | Internal pull-up, active LOW |
| 3V | – | Transistor emitters, 10 kΩ base pull-ups | |
| GND | – | COB −, button | |

Free pins: TX (GPIO 5), SDA (GPIO 7) and SCL (GPIO 6). All three are ADC1 pins,
which can still take analog readings with WiFi on, so use one of them for
battery-level monitoring later. The STEMMA QT port isn't used.

### Each COB channel (×3)

Each COB is switched by a **BC212 PNP transistor** on its + side:

```
QT Py 3V ──────────────┬──────── BC212 emitter
                       │
                     10 kΩ
                       │
QT Py pin ── 1 kΩ ─────┴──────── BC212 base

BC212 collector ── COB + ── [COB, built-in 6.8 Ω] ── COB − ── GND
```

- **Pin LOW = LED on.** The code inverts its output (`COB_ACTIVE_LOW = true`).
- **The 10 kΩ pull-up** holds the LED off while the board boots.
- **The 1 kΩ base resistor is required.** Without it the pin drives the base
  with no current limit, which can damage the pin or the transistor.
- **Check the pin order** (emitter, base, collector) on the datasheet for your
  exact BC212. It varies by maker. Swapped emitter and collector usually still
  lights the LED, but dimly.
- **Using an NPN transistor or N-channel MOSFET instead:** put it on the LED's −
  side (emitter or source to GND), drop the pull-up or move it to GND, and set
  `COB_ACTIVE_LOW = false`.

## Why the LEDs are wired this way

- **The COBs draw more than a pin can supply.** Each one is rated for 3.3 V and
  has a 6.8 Ω resistor built in, giving about 45 mA each. An ESP32 pin can
  safely supply about 20 mA, so each pin switches a transistor instead.
- **They run from the 3V pin.** That's their rated voltage, and the QT Py's
  regulator keeps it the same on USB or battery, so brightness doesn't change
  with the power source. Three COBs at about 45 mA each fit within the
  regulator's 600 mA, alongside the ESP32's up to 300 mA.
- **The 5V pin is too much.** On USB it carries 5 V, about 300 mA per COB
  through a 6.8 Ω resistor, enough to burn them out. On battery it carries the
  LiPo's 3.7–4.2 V, so brightness would also drop as the battery drains.
- **PWM doesn't replace a resistor.** PWM lowers the average current, but each
  on-pulse still carries the full current.
- **Don't wire them in series.** Three in series need about 9–10 V, which nothing
  in this unit supplies.
- **The DRV8871 motor driver won't work here.** It needs at least 6.5 V on its
  power input.
- **A BJT costs some brightness.** A fully-on transistor drops about 0.1 V, out
  of only about 0.3 V across the COB's resistor, so the LEDs run somewhat dimmer
  than when connected straight to 3.3 V. If that's too dim, move the LEDs to the
  5V supply with an extra series resistor each. The PNP circuit above wouldn't
  work then, so it would need redesigning.

## Brightness

The COBs flash at a fixed **75% PWM duty** (191 of 255) during an alarm and are
off otherwise. The level was picked by eye on the bench with a test pot that
has since been removed. To change it, set
`ALARM_BRIGHTNESS_PERCENT`. 100% is the brightest the hardware allows.

## Settings

All are at the top of [`src/shower/main.cpp`](../src/shower/main.cpp).

| Setting | Default | What it does |
| --- | --- | --- |
| `COB_PINS` | A0, A1, A2 | One pin per COB |
| `COB_ACTIVE_LOW` | `true` | `true` for PNP high-side switches, `false` for NPN or MOSFET low-side |
| `FLASH_PERIOD_MS` | 250 | On and off time during an alarm |
| `ALARM_BRIGHTNESS_PERCENT` | 75 | COB brightness while flashing |
| `IDLE_BRIGHTNESS` | 0 | COB brightness between alarms; 0 = off, so they only light during an alarm |
| `PWM_FREQ_HZ` | 5000 | Fast enough not to flicker on camera |

## Power and battery life

- **Power:** the LiPo BFF charges the battery from USB and powers the QT Py from
  either.
- **Battery life:** ESP-NOW has to keep the WiFi radio listening all the time to
  catch the main unit, which draws about 100 mA continuously. The COBs are
  off between alarms, so a 1000 mAh LiPo lasts about 8–10 hours. Setting
  `IDLE_BRIGHTNESS` above 0 for a steady glow roughly halves that. Plan to keep the unit on USB, or charge it daily.

## Uploading

```sh
pio run -e shower -t upload
pio device monitor -e shower
```

- **How it shows up:** the S3 has USB built into its chip, so it appears as
  `/dev/cu.usbmodem…`, not `usbserial`. The env's ports are set to
  `/dev/cu.usbmodem1*`, so they skip another USB device on the dev Mac.
- **If the board doesn't show up at all,** hold **BOOT**, tap **RESET**, then
  release BOOT to force it into upload mode.

## Troubleshooting

| Problem | Check |
| --- | --- |
| Board not listed for upload | It's an S3: use env `shower`, not a QT Py ESP32 Pico env. Try BOOT + RESET |
| Serial monitor shows nothing | Monitor connected to the wrong port; use `pio device monitor -e shower`. Startup prints "shower unit ready, alarm brightness 75%" |
| LED always on, or lit during boot | Missing 10 kΩ base pull-up, or `COB_ACTIVE_LOW` doesn't match the transistor type |
| LED very dim at 100% | Check the BC212 pin order; a swapped emitter and collector conducts weakly |
| Alarm from the main unit never shows | Must be in range of the main unit; both use WiFi channel 1 |
