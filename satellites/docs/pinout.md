# Pinout

Wiring for the alarm satellites on an Adafruit ESP32 Feather V2, plus bench tests:

- **Motor unit** (`src/motor/main.cpp`): a DC motor and a solenoid, each
  through its own Adafruit DRV8871 breakout.
- **Light unit** (`src/light/main.cpp`): external NeoPixels.
- **Motor unit, alarm clock test build** (`src/motor_clock/main.cpp`, env
  `motor_clock`): the motor unit's hardware with the pots and off button
  replaced by a rotary encoder and a TFT screen.
- **Motor unit, alarm clock with OLED test build** (`src/motor_clock_oled/main.cpp`,
  env `motor_clock_oled`): the same, with a 128x64 I2C OLED instead of the TFT.
- **QT Py alarm clock** (`src/qtpy_clock/main.cpp`, env `qtpy_clock`): the OLED
  alarm clock ported to an Adafruit QT Py ESP32 Pico, motor only (no solenoid).
- **Shower unit** (`src/shower/main.cpp`, env `shower`): a QT Py ESP32-S3 with a
  LiPo BFF, three single-color COB LEDs and an off button.
- **Phone notifier** (`src/notifier/main.cpp`, env `notifier`): a QT Py ESP32-S3
  wired to the main unit, sending phone push notifications over a hotspot.
- **Solenoid bench test** (`src/solenoid_test/main.cpp`, env `solenoid_test`): an
  ESP32-S3 dev board firing a 12 V solenoid through a DRV8871 and a boost converter.

Keep this in sync with the pin constants at the top of each unit's `main.cpp`.

# Motor unit

## Feather V2 pins

| Feather pin | GPIO | Direction | Connects to | Notes |
| --- | --- | --- | --- | --- |
| 27 | 27 | Output | Motor DRV8871 **IN1** | PWM at 5 kHz, 10-bit. Duty = motor speed. |
| 33 | 33 | Output | Motor DRV8871 **IN2** | Held LOW (forward only, drive/coast mode). |
| 32 | 32 | Output | Solenoid DRV8871 **IN1** | HIGH for 50 ms per fire, otherwise LOW. |
| 14 | 14 | Output | Solenoid DRV8871 **IN2** | Held LOW. |
| A2 | 34 | Analog in | Motor speed pot wiper | ADC1, so it works with WiFi on. |
| A3 | 39 | Analog in | Solenoid rate pot wiper | ADC1, so it works with WiFi on. |
| 15 | 15 | Input (pull-up) | Off button, other side to GND | Active LOW, debounced 30 ms. Silences this unit and broadcasts ESP-NOW "cleared" to the main unit and other satellites. |
| 3V | - | Power | Both pots' top ends | Not USB/5V: the ADC maxes out at 3.3 V. |
| GND | - | Ground | Both pots' bottom ends, button, both DRV8871 GNDs | Common ground is required. |

### On-board (no wiring)

| Function | GPIO | Notes |
| --- | --- | --- |
| NeoPixel data | 0 | Green = idle, flashing red = alarm active. |
| NeoPixel power enable | 2 | Driven HIGH at startup to power the pixel. |
| User button (unused) | 38 | Alternative to pin 15: set `BUTTON_PIN = 38`. |

## Motor DRV8871

| DRV8871 terminal | Connects to |
| --- | --- |
| IN1 | Feather pin 27 |
| IN2 | Feather pin 33 |
| GND (logic) | Feather GND |
| Power (VM) + | Motor supply +, **6.5 V minimum** (below ~6.3 V the driver's undervoltage lockout keeps it off) |
| Power (VM) − | Motor supply − |
| OUT1 / OUT2 | Motor leads (motor goes **across** OUT1 and OUT2, not to GND) |

## Solenoid DRV8871

| DRV8871 terminal | Connects to |
| --- | --- |
| IN1 | Feather pin 32 |
| IN2 | Feather pin 14 |
| GND (logic) | Feather GND |
| Power (VM) + | Solenoid supply +, 6.5 V minimum |
| Power (VM) − | Solenoid supply − |
| OUT1 / OUT2 | Solenoid leads (across OUT1 and OUT2). The driver handles the flyback spike. |

## Noise suppression

Added to stop the motor's electrical noise from dropping the USB serial connection.

- 0.1 µF ceramic capacitor across the motor terminals, and optionally one from
  each terminal to the motor case.
- The same 0.1 µF capacitor across the solenoid terminals.
- Motor and solenoid leads twisted, kept short and away from the USB cable.
- Optional: 100 µF+ electrolytic across each DRV8871's VM and GND, rated above
  the supply voltage.

# Light unit

## Feather V2 pins

| Feather pin | GPIO | Direction | Connects to | Notes |
| --- | --- | --- | --- | --- |
| 27 | 27 | Output | NeoPixel **DIN**, through a 330 Ω resistor | 3 pixels. Dim rainbow = idle, flashing red = alarm active. |
| 15 | 15 | Input (pull-up) | Off button, other side to GND | Same as the motor unit: silences this unit and broadcasts ESP-NOW "cleared". |
| USB | - | Power | NeoPixel 5V/VCC | 5 V from USB. 3 pixels at full red draw about 60 mA. |
| GND | - | Ground | NeoPixel GND, button | |

The onboard NeoPixel isn't used on this unit.

The NeoPixels run on 5 V but get a 3.3 V data signal, which works for a short
wire. If they flicker or show wrong colors, add a level shifter (e.g. 74AHCT125)
on DIN, or power them from 3.3 V instead (dimmer, but no level shifter needed).

# Motor unit: alarm clock test build

Same Feather and both DRV8871s as the motor unit, wired the same way (pins 27,
33, 32, 14; see the motor unit tables above). The two pots (A2, A3) and the off
button are removed. Upload `env:motor` to go back to the regular firmware.

## Feather V2 pins

| Feather pin | GPIO | Direction | Connects to | Notes |
| --- | --- | --- | --- | --- |
| 27 | 27 | Output | Motor DRV8871 **IN1** | PWM at 5 kHz, fixed 75% duty while ringing. |
| 33 | 33 | Output | Motor DRV8871 **IN2** | Held LOW. |
| 32 | 32 | Output | Solenoid DRV8871 **IN1** | 50 ms pulse every 250 ms while ringing. |
| 14 | 14 | Output | Solenoid DRV8871 **IN2** | Held LOW. |
| A0 | 26 | Input (pull-up) | Encoder **CLK** (A) | Interrupt on change. |
| A1 | 25 | Input (pull-up) | Encoder **DT** (B) | Interrupt on change. |
| 15 | 15 | Input (pull-up) | Encoder **SW**, other side to GND | Press / double press / 2 s hold. |
| SCK | 5 | Output | TFT **SCL** (SPI clock) | Hardware SPI. |
| MO | 19 | Output | TFT **SDA** (SPI data) | Hardware SPI. |
| A5 | 4 | Output | TFT **CS** | |
| TX | 8 | Output | TFT **DC** (also labeled A0 or RS) | |
| RX | 7 | Output | TFT **RES** | |
| 3V | - | Power | TFT **VCC** and **BL**, encoder **+** | BL on 3V keeps the backlight always on. |
| GND | - | Ground | TFT GND, encoder GND, both DRV8871 GNDs | Common ground is required. |

### On-board (no wiring)

| Function | GPIO | Notes |
| --- | --- | --- |
| NeoPixel data | 0 | Green = idle, flashing red = ringing, yellow = snoozed. |
| NeoPixel power enable | 2 | Driven HIGH at startup. |

## TFT

nomen_tec v2.0 1.44" 128x128, ST7735 driver, initialized as
`INITR_144GREENTAB`. If the image is shifted by a few pixels or the colors are
wrong (e.g. red and blue swapped), the module needs a different init tab. If
it's sideways or upside down, change `SCREEN_ROTATION`.

# Motor unit: alarm clock with OLED test build

Identical to the TFT alarm clock build above (motor, solenoid, encoder and
on-board pins all the same), with the TFT replaced by a 4-pin 128x64 SSD1306
I2C OLED. Upload `env:motor` to go back to the regular firmware.

| OLED pin | Connects to | Notes |
| --- | --- | --- |
| VCC | 3V | |
| GND | GND | |
| SDA | Feather **MO** (GPIO 19) | I2C data. Same wire the TFT's "SDA" (really SPI MOSI) used. |
| SCL | Feather **SCK** (GPIO 5) | I2C clock. Same wire the TFT's "SCL" (really SPI clock) used. |

I2C address 0x3C. GPIOs 19 and 5 have no pull-ups on the Feather, so this relies
on the OLED board's own; nearly all modules have them. If the screen is unreliable,
move SDA/SCL to the Feather's labeled **SDA** (GPIO 22) / **SCL** (GPIO 20) pins,
which have pull-ups, and change `OLED_SDA_PIN` / `OLED_SCL_PIN`.

# QT Py alarm clock

Adafruit QT Py ESP32 Pico. Same behavior as the OLED alarm clock build, without
the solenoid, plus the ESP-NOW link: the DHH fire alarm main unit can set it off
(motor at 100%), and an encoder press silences it and broadcasts "cleared".

## QT Py pins

| QT Py pin | GPIO | Direction | Connects to | Notes |
| --- | --- | --- | --- | --- |
| A2 | 27 | Output | Motor driver **PWM** input | PWM at 1 kHz, fixed 75% duty while ringing, LOW when off. Full on while BOOT is held. |
| A0 | 26 | Input (pull-up) | Encoder **CLK** (A) | Interrupt on change. |
| A1 | 25 | Input (pull-up) | Encoder **DT** (B) | Interrupt on change. |
| A3 | 15 | Input (pull-up) | Encoder **SW**, other side to GND | Press / double press / 2 s hold. |
| SDA | 4 | I2C | OLED **SDA** | Relies on the OLED board's pull-ups. |
| SCL | 33 | I2C | OLED **SCL** | Relies on the OLED board's pull-ups. |
| 3V | - | Power | OLED **VCC**, encoder **+** | |
| GND | - | Ground | OLED GND, encoder GND, motor driver **GND** input | Common ground is required. |

Free pins: TX (32), RX (7), SCK (14), MO (13), and MI (12). MI is a strapping pin, so keep
anything that pulls it HIGH at boot off it. The STEMMA QT port (SDA1 22 / SCL1 19)
is also free.

### On-board (no wiring)

| Function | GPIO | Notes |
| --- | --- | --- |
| NeoPixel data | 5 | Green = idle, flashing red = ringing, yellow = snoozed. |
| NeoPixel power enable | 8 | Driven HIGH at startup. |
| BOOT button | 0 | Hold to run the motor at full power (test). |

## Motor driver

Unlabeled MOSFET switch module with PWM and GND inputs (not a DRV8871), forward only.

| Driver terminal | Connects to |
| --- | --- |
| PWM | QT Py A2 (GPIO 27) |
| GND (signal) | QT Py GND |
| Power in + / − | Separate motor supply |
| Motor out + / − | Motor leads |

Keep the 0.1 µF capacitor across the motor terminals. If the module has no
flyback diode across its output, add one (e.g. 1N5819) across the motor,
cathode to the supply + side.

# Shower unit

Adafruit QT Py ESP32-S3 (no PSRAM) on an Adafruit LiPo BFF, powered by USB or a LiPo. Same
behavior as the light unit, with three single-color COB LEDs instead of NeoPixels.

## QT Py pins

| QT Py pin | GPIO | Direction | Connects to | Notes |
| --- | --- | --- | --- | --- |
| A0 | 18 | Output | COB 1 transistor **base**, through 1 kΩ | PWM at 5 kHz, 8-bit, active LOW. Off when idle; flashes at 75% duty, 250 ms on/off, during an alarm. |
| A1 | 17 | Output | COB 2 transistor **base**, through 1 kΩ | Same. |
| A2 | 9 | Output | COB 3 transistor **base**, through 1 kΩ | Same. |
| A3 | 8 | Input (pull-up) | Off button, other side to GND | Silences this unit and broadcasts ESP-NOW "cleared". |
| 3V | - | Power | All three transistor emitters, base pull-ups | COBs run at their rated 3.3 V, same brightness on USB or battery. ~45 mA each. |
| GND | - | Ground | All three COB −, button | |

Free pins: TX (GPIO 5), SDA (GPIO 7) and SCL (GPIO 6), all ADC1, so any can do
battery-level monitoring later. The STEMMA QT port isn't used.

### Each COB channel (×3)

BC212 PNP transistor as a high-side switch:

- 3V → BC212 **emitter**
- BC212 **collector** → COB + (the COB has its own 6.8 Ω resistor)
- COB − → GND
- QT Py pin → 1 kΩ → BC212 **base**
- 3V → 10 kΩ → BC212 **base** (holds the LED off while the board boots)

Pin LOW = LED on (`COB_ACTIVE_LOW = true` in the code). Check the BC212's pin order
on its datasheet; it varies by maker. For an NPN transistor or N-channel MOSFET on
the LED's − side instead, set `COB_ACTIVE_LOW = false`.

### On-board (no wiring)

| Function | GPIO | Notes |
| --- | --- | --- |
| NeoPixel data | 39 | Dim green = idle, flashing red = alarm, yellow = silenced. |
| NeoPixel power enable | 38 | Driven HIGH at startup. |

# Phone notifier

Adafruit QT Py ESP32-S3 (no PSRAM), wired to the DHH main unit. Guide:
[notifier.md](notifier.md).

| QT Py pin | GPIO | Direction | Connects to | Notes |
| --- | --- | --- | --- | --- |
| A0 | 18 | Input (pull-down) | Main unit **GPIO 4** (`NOTIFY_PIN`) | HIGH while the alarm is active. Unplugged = no alarm. |
| GND | - | Ground | Main unit GND | Required for the signal. |
| 5V | - | Power (optional) | Main unit 5V | Or power the QT Py from its own USB, not both at once. |

### On-board (no wiring)

| Function | GPIO | Notes |
| --- | --- | --- |
| NeoPixel data | 39 | Blue = connecting, dim green = ready, flashing red = alarm, yellow = send failed. |
| NeoPixel power enable | 38 | Driven HIGH at startup. |
| BOOT button | 0 | Sends a test notification. |

# Solenoid bench test

ESP32-S3 dev board, not a Feather.

| ESP32-S3 pin | Direction | Connects to | Notes |
| --- | --- | --- | --- |
| GPIO 8 | Output | DRV8871 **IN1** | HIGH for 50 ms every 500 ms. |
| GPIO 9 | Output | DRV8871 **IN2** | Held LOW. |
| GPIO 48 | Output | Onboard NeoPixel | Green while the solenoid fires. Some boards use GPIO 38. |
| 3V3 | Power | Boost converter input | See the power note below. |
| GND | Ground | Boost converter GND, DRV8871 GND | Common ground is required. |

| Boost converter / DRV8871 | Connects to |
| --- | --- |
| Boost output (12 V) | DRV8871 Power (VM) + and − |
| DRV8871 OUT1 / OUT2 | Solenoid leads |

**Power:** the boost converter draws several times the solenoid's current from its
input, and a dev board's 3.3 V regulator may not supply that. If the board restarts
when the solenoid fires, add a large capacitor (470 µF or more, rated above 12 V)
across VM and GND, or feed the converter from the board's 5V pin instead.

# Wireless (motor unit, light unit, QT Py alarm clock)

No pins involved. ESP-NOW broadcast on WiFi channel 1, no router. See
[esp-now-protocol.md](esp-now-protocol.md).
