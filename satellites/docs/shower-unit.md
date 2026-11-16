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
| Idle, listening | Off (or a dim glow, see `IDLE_BRIGHTNESS`) | Dim green |
| Alarm active | Flash 250 ms on / 250 ms off at the pot's brightness | Flashing red |
| Silenced by the button | Off | Yellow |

**The button:**
- **During an alarm:** pressing it silences this unit and broadcasts "cleared",
  which turns off the main unit and every other satellite in range.
- **If the main unit misses the "cleared" message:** this unit stays silenced on
  its own and re-sends "cleared" every second.
- **When the alarm ends:** a "cleared" message arrives, or 3 s pass with no
  messages, and the unit goes back to idle.

**Tuning mode:** with `TUNING_MODE` on, as shipped, the LEDs also show the pot's
brightness steadily while idle. See [Brightness tuning](#brightness-tuning).

## Wiring

### QT Py pins

| QT Py pin | GPIO | Connects to | Notes |
| --- | --- | --- | --- |
| A0 | 18 | COB 1 transistor base, through 1 kΩ | PWM 5 kHz, 8-bit, active LOW |
| A1 | 17 | COB 2 transistor base, through 1 kΩ | Same |
| A2 | 9 | COB 3 transistor base, through 1 kΩ | Same |
| A3 | 8 | Off button, other side to GND | Internal pull-up, active LOW |
| TX | 5 | Pot wiper; pot ends to 3V and GND | Must be an ADC1 pin, see below |
| 3V | – | Transistor emitters, 10 kΩ base pull-ups, pot top | |
| GND | – | COB −, button, pot bottom | |

Free pins: SDA (GPIO 7) and SCL (GPIO 6). Both are ADC1 pins, so use one of
them for battery-level monitoring later. The STEMMA QT port isn't used.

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

## Brightness tuning

The pot sets the alarm brightness, and the code prints it.

1. Open the serial monitor with `pio device monitor -e shower`. Five times a
   second it prints:
   ```
   pot= 717  brightness= 45/255 ( 17%)
   ```
2. Turn the pot until the LEDs look right for a shower, and note the
   brightness number.
3. Choose one of these:
   - **Keep the pot** as a brightness knob: set `TUNING_MODE = false`. The LEDs
     then stay off when idle and flash at the pot's level.
   - **Remove the pot:** set `ALARM_BRIGHTNESS` to your number, `USE_POT = false`
     and `TUNING_MODE = false`.

The alarm never goes below brightness 1, so the knob can't turn it fully off.
100% is the brightest the hardware allows; the pot can only dim the LEDs.

## Settings

All are at the top of [`src/shower/main.cpp`](../src/shower/main.cpp).

| Setting | Default | What it does |
| --- | --- | --- |
| `COB_PINS` | A0, A1, A2 | One pin per COB |
| `COB_ACTIVE_LOW` | `true` | `true` for PNP high-side switches, `false` for NPN or MOSFET low-side |
| `FLASH_PERIOD_MS` | 250 | On and off time during an alarm |
| `USE_POT` | `true` | Brightness from the pot, or from `ALARM_BRIGHTNESS` if `false` |
| `TUNING_MODE` | `true` | Show the pot's brightness while idle and print it |
| `ALARM_BRIGHTNESS` | 255 | Fixed brightness when `USE_POT` is `false` |
| `IDLE_BRIGHTNESS` | 0 | Glow between alarms; 0 saves battery |
| `PWM_FREQ_HZ` | 5000 | Fast enough not to flicker on camera |

## Power and battery life

- **Power:** the LiPo BFF charges the battery from USB and powers the QT Py from
  either.
- **Battery life:** ESP-NOW has to keep the WiFi radio listening all the time to
  catch the main unit, which draws about 100 mA continuously. A 1000 mAh LiPo
  lasts roughly 8–10 hours. Plan to keep the unit on USB, or charge it daily.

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
| Serial monitor shows nothing | Monitor connected to the wrong port; use `pio device monitor -e shower` |
| `pot=0` and it doesn't change | Pot wiper must be on TX. A0–A3 can't read analog while WiFi is on (they're ADC2) |
| LED always on, or lit during boot | Missing 10 kΩ base pull-up, or `COB_ACTIVE_LOW` doesn't match the transistor type |
| LED very dim at 100% | Check the BC212 pin order; a swapped emitter and collector conducts weakly |
| Alarm from the main unit never shows | Must be in range of the main unit; both use WiFi channel 1 |
