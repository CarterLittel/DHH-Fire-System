# QT Py alarm clock

A bedside alarm clock and bed shaker. It runs a DC motor when its own alarm goes
off, or when the DHH main unit sends a fire alarm over ESP-NOW. A rotary encoder
with a push button is the only control, and a 128x64 OLED shows the time.

- **Board:** Adafruit QT Py ESP32 Pico (shows up as `/dev/cu.usbserial-…`)
- **Firmware:** [`src/qtpy_clock/main.cpp`](../src/qtpy_clock/main.cpp), env `qtpy_clock`
- **Link:** ESP-NOW ([protocol](esp-now-protocol.md))

## Screen and LED

| Line | Shows |
| --- | --- |
| Title (top) | TIME, ALARM, SET TIME, SET ALARM, WAKE UP! (flashing) or FIRE ALARM (flashing) |
| Middle | Time or alarm time, 12-hour with AM/PM. In set mode the number being edited blinks, with HOUR or MIN beside it |
| Status (bottom) | ALARM SET, ALARM OFF, ALARMING, SNOOZE + seconds left, PRESS=OFF (fire alarm) or SILENCED |

| Onboard LED | Meaning |
| --- | --- |
| Green | Idle |
| Flashing red | Clock alarm ringing, or fire alarm active |
| Yellow | Snoozed |

## Controls

| When | Action | What it does |
| --- | --- | --- |
| Normal display | Press | Switch between the time and the alarm time |
| Normal display | Double press (quickly) | Turn the clock alarm on or off |
| Normal display | Hold 2 s | Enter set mode |
| Set mode | Turn | Change the blinking number |
| Set mode | Press | Next number |
| Set mode | Hold 2 s | Save and exit |
| Clock alarm ringing | Press | Snooze 30 s |
| Clock alarm ringing | Hold 2 s | Turn the alarm off |
| Snoozed | Hold 2 s | Turn the alarm off |
| Fire alarm | Press or hold | Silence this clock and broadcast "cleared" to the system |
| Any time | Hold the onboard BOOT button | Run the motor at full power (test) |

Don't hold BOOT while powering up or resetting, or the board starts in its
bootloader instead of running the clock.

## Setting the time and alarm

1. Hold the knob for 2 s. The title changes to SET TIME.
2. Turn to set the hour, then press. Watch AM/PM as you pass 12.
3. Turn to set the minute, then press. The title changes to SET ALARM.
4. Turn to set the alarm hour, then press.
5. Turn to set the alarm minute, then press to save and exit.
6. Double-press to arm the alarm. The bottom line should read ALARM SET.

**Shortcuts:**
- **Exit early:** hold the knob for 2 s at any step to save and exit.
- **Timeout:** after 30 s without input, the clock saves and exits on its own.
- **Alarm only:** to change just the alarm, press through the time steps
  without turning. The time only changes if you turn the knob.

There's no backup clock: the time resets to 12:00 AM whenever the board loses
power or resets.

## Fire alarm from the main system

- **When an alarm arrives:**
  - The title flashes FIRE ALARM and the status reads PRESS=OFF.
  - The LED flashes red and the motor runs at 100%.
  - It overrides everything else, and set mode closes with changes saved.
- **Silencing:** any press broadcasts "cleared", which turns off the main unit
  and other satellites. If the main unit doesn't hear it, the clock stays
  silenced on its own and shows SILENCED until the alarm ends.
- **Separate from the wake-up alarm:** the clock's own alarm never sends
  anything to the system.

## Wiring

| QT Py pin | GPIO | Connects to |
| --- | --- | --- |
| A2 | 27 | Motor MOSFET module PWM input (1 kHz, 75% duty for the clock alarm, 100% for fire) |
| A0 | 26 | Encoder CLK |
| A1 | 25 | Encoder DT |
| A3 | 15 | Encoder SW, other side to GND |
| SDA | 4 | OLED SDA (address 0x3C) |
| SCL | 33 | OLED SCL |
| 3V | – | OLED VCC, encoder + |
| GND | – | OLED GND, encoder GND, motor module GND input |

**Motor module** (an unlabeled MOSFET switch module with PWM and GND inputs):
- **Power:** motor supply into its power terminals, motor on its output terminals.
- **Noise:** fit a 0.1 µF capacitor across the motor terminals.
- **Flyback:** add a flyback diode across the motor if the module has none.

**Free pins:** TX (32), RX (7), SCK (14), MO (13). Keep MI (12) clear: it's a
strapping pin.

## Settings

| Setting | Default | What it does |
| --- | --- | --- |
| `MOTOR_DUTY_PERCENT` | 75 | Motor speed for the clock alarm |
| `FIRE_MOTOR_DUTY_PERCENT` | 100 | Motor speed for a fire alarm |
| `SNOOZE_MS` | 30000 | Snooze length |
| `ENC_REVERSED` | `true` | Flip if turning clockwise counts down |
| `ENC_STEPS_PER_DETENT` | 4 | 2 or 8 if one click changes the value by the wrong amount |
| `SCREEN_ROTATION` | 0 | 2 flips the screen upside down |
| `PWM_FREQ_HZ` | 1000 | Lower to 500 or 200 if the motor module can't follow PWM |

## Troubleshooting

| Problem | Check |
| --- | --- |
| Screen blank and LED off | Wrong build on the board. Upload with `pio run -e qtpy_clock -t upload` |
| Screen blank, LED on | Serial monitor prints OLED NOT FOUND if the screen doesn't answer. Check VCC, GND, and SDA/SCL not swapped |
| Motor doesn't run | Hold BOOT: A2 should read 3.3 V. If it does and the motor still won't run, the module needs more than 3.3 V on its input; use a logic-level module (D4184, AOD4184) |
| Motor won't vary its speed | Lower `PWM_FREQ_HZ` |
| Fire alarm doesn't reach the clock | Stay in range of the main unit; the serial monitor prints "FIRE ALARM from main unit" when one arrives |
