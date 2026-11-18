# DHH Fire System: satellite units

Remote units for the DHH Fire System. Each one listens for the main unit's alarm
over ESP-NOW and alerts with vibration or light. Each has a button that silences
it and turns the alarm off across the system. All units build from this one
PlatformIO project; each environment compiles only its own `src/` folder.

The phone notifier is the exception: it's wired to the main unit instead of using
ESP-NOW, and it has no off button.

## Units

| Unit | Board | Env | Alerts with | Guide |
| --- | --- | --- | --- | --- |
| Shower unit | QT Py ESP32-S3 + LiPo BFF | `shower` | 3 COB LEDs at 75% | [docs/shower-unit.md](docs/shower-unit.md) |
| Phone notifier | QT Py ESP32-S3, wired to the main unit | `notifier` | Push notifications to phone and watch (Pushover / ntfy) over a hotspot | [docs/notifier.md](docs/notifier.md) |
| Alarm clock / bed shaker | QT Py ESP32 Pico | `qtpy_clock` | DC motor, OLED clock | [docs/qtpy-clock.md](docs/qtpy-clock.md) |
| Motor unit | Feather ESP32 V2 | `motor` | DC motor + solenoid via DRV8871s, speed pots | [docs/pinout.md](docs/pinout.md#motor-unit) |
| Light unit | Feather ESP32 V2 | `light` | 3 NeoPixels | [docs/pinout.md](docs/pinout.md#light-unit) |

Earlier test builds, kept for reference:

| Build | Board | Env | What it is |
| --- | --- | --- | --- |
| Feather alarm clock, TFT | Feather ESP32 V2 | `motor_clock` | Standalone alarm clock with motor + solenoid, ST7735 TFT, no ESP-NOW |
| Feather alarm clock, OLED | Feather ESP32 V2 | `motor_clock_oled` | Same, with an SSD1306 OLED |
| Solenoid bench test | ESP32-S3 DevKitC-1 | `solenoid_test` | Fires a 12 V solenoid every 500 ms through a DRV8871 and boost converter |
| Blink tests | QT Py ESP32 Pico / Feather V2 | `qtpy_blink`, `feather_blink` | Blinks the onboard NeoPixel to check a board works |

## Building and uploading

```sh
pio run -e <env> -t upload
pio device monitor -e <env>     # 115200 baud
```

- **Default env:** `qtpy_clock`.
- **Upload ports:** the Feather envs have fixed upload ports for the dev Mac's
  boards, `shower` matches `/dev/cu.usbmodem1*`, and the rest auto-detect. With
  several boards plugged in, pass `--upload-port`.
- **VS Code error:** if the PlatformIO extension shows "Cannot read properties of
  undefined (reading 'id')" after `platformio.ini` changes, run **Developer:
  Reload Window**, or upload from the terminal.
- **Platform:** pinned to `espressif32@7.0.1` (Arduino core 2.0.17) so the
  ESP-NOW APIs match the main unit.

## Layout

| Path | What it is |
| --- | --- |
| `src/<env>/main.cpp` | Firmware for each unit or test build |
| `lib/AlarmLink/` | Shared ESP-NOW code: listening, the off button, "cleared" broadcasts |
| `docs/pinout.md` | Wiring for every unit; kept in sync with the pin constants |
| `docs/shower-unit.md` | Shower unit guide |
| `docs/qtpy-clock.md` | QT Py alarm clock guide |
| `docs/notifier.md` | Phone notifier guide |
| `docs/esp-now-protocol.md` | Copy of the main unit's protocol (canonical copy: `../docs/esp-now-protocol.md`) |

## ESP-NOW in brief

- **Channel:** broadcast on WiFi channel 1, unencrypted, no router.
- **Message:** `{msgType = 1, triggered}`. The main unit repeats `triggered = 1`
  every second while the alarm is active.
- **Symmetric:** satellites send `{1, 0}` ("cleared") from their off button,
  which turns off the main unit and every other satellite.
- **Silencing:** a satellite's button silences it locally until a "cleared"
  arrives or 3 s pass without messages. It re-sends "cleared" every second while
  "on" keeps arriving.

## Hardware notes learned so far

- **ADC2 pins can't be read while WiFi is on**, which it always is for ESP-NOW.
  - Feather V2 and QT Py Pico: use A2/A3 on the Feather, TX/SCL on the Pico.
  - QT Py S3: use GPIO 1–10 (A2, A3, SDA, SCL, TX).
- **Avoid strapping pins** (GPIO 0, 2, 12, 15 on the ESP32) for anything that
  pulls them at boot. GPIO 12 HIGH at boot can stop the board from starting. The
  QT Py's BOOT button (GPIO 0) is usable as an input once the board is running.
- **The DRV8871 needs at least 6.5 V** on VM, or it stays off.
- **Keep motor PWM low (1–5 kHz).** At higher frequencies the motor didn't start
  below about 60% duty; at 1 kHz it ran from low duty.
- **Motor noise can drop the USB connection.** Fit 0.1 µF capacitors across the
  motor and solenoid, twist and shorten their leads, and keep them away from the
  USB cable.
- **MOSFET switch modules:** check that they fully turn on from a 3.3 V signal.
  IRF520 boards need about 10 V. D4184 and AOD4184 boards work from 3.3 V.
- **The light unit's NeoPixels use RGB byte order** (`NEO_RGB`), not the usual GRB.
- **`display.begin()` for the SSD1306 doesn't check the screen is there.** The
  QT Py clock does an I2C scan at startup instead.
- **A board that gets hot while idle and won't respond has a short.** Unplug it
  immediately and check what was wired to it before connecting a replacement.
