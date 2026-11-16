// Alarm clock motor unit on an Adafruit QT Py ESP32 Pico: runs a DC motor through a
// single-input PWM motor driver at a fixed speed when the alarm goes off. A rotary encoder (with push
// button) is the only control and a 128x64 SSD1306 I2C OLED shows the time.
// Ported from the Feather build in src/motor_clock_oled/ (env "motor_clock_oled"),
// with the solenoid removed.
//
// Wiring:
//   QT Py A2 (GPIO 27)  -> motor driver PWM input
//   QT Py GND           -> motor driver GND input
//   Encoder CLK         -> QT Py A0 (GPIO 26)
//   Encoder DT          -> QT Py A1 (GPIO 25)
//   Encoder SW          -> QT Py A3 (GPIO 15) (other side of the switch to GND)
//   Encoder + / GND     -> 3V / GND
//   OLED SDA            -> QT Py SDA (GPIO 4)
//   OLED SCL            -> QT Py SCL (GPIO 33)
//   OLED VCC / GND      -> 3V / GND
//
// Controls:
//   Clock or alarm view:  press = toggle clock/alarm view, double press = arm/disarm
//                         alarm, hold 2 s = set mode
//   Set mode:             turn = change value, press = next field
//                         (hour -> minute -> alarm hour -> alarm minute -> done),
//                         hold 2 s = save and exit
//   Alarm ringing:        press = snooze 30 s, hold 2 s = turn off
//   Snoozed:              hold 2 s = turn off
//   Fire alarm (from the DHH main unit): press or hold = silence this clock and
//                         broadcast "cleared" to the main unit and other satellites
//   Any time:             hold the onboard BOOT button = run the motor at full power (test)
//
// ESP-NOW: listens to the DHH fire alarm main unit like the other satellites (lib/AlarmLink,
// docs/esp-now-protocol.md). A fire alarm overrides everything else on the clock.
//
// There's no RTC, so the time resets to 12:00 AM whenever the board loses power.
#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "AlarmLink.h"

// ---- Pins ----

// The driver has a single PWM input: duty = motor speed, LOW = off.
const int MOTOR_PWM_PIN = A2;  // GPIO 27

// Motor test: hold the onboard BOOT button (GPIO 0) to run the motor at full power
// (a steady HIGH on the PWM pin). Don't hold it while powering up or resetting, or the
// board starts in bootloader mode instead.
const int MOTOR_TEST_PIN = BUTTON;  // GPIO 0

const int ENC_A_PIN = A0;       // GPIO 26, encoder CLK
const int ENC_B_PIN = A1;       // GPIO 25, encoder DT
const int ENC_BUTTON_PIN = A3;  // GPIO 15, encoder SW

// The QT Py's labeled I2C pins. This relies on the OLED board's own pull-up resistors,
// as nearly all modules have. MI (GPIO 12) is left free: it's a strapping pin.
const int OLED_SDA_PIN = SDA;  // GPIO 4
const int OLED_SCL_PIN = SCL;  // GPIO 33
const uint8_t OLED_ADDRESS = 0x3C;  // most 128x64 modules; some are 0x3D

// ---- Tuning ----

const uint32_t MOTOR_DUTY_PERCENT = 75;  // fixed motor speed while the clock alarm rings
const uint32_t FIRE_MOTOR_DUTY_PERCENT = 100;  // motor speed during a fire alarm
const uint32_t SNOOZE_MS = 30000;

const uint32_t BUTTON_DEBOUNCE_MS = 30;
const uint32_t LONG_PRESS_MS = 2000;
const uint32_t DOUBLE_PRESS_MS = 350;   // max gap between the two presses of a double press
const uint32_t SET_MODE_TIMEOUT_MS = 30000;  // leave set mode (saving) after this long idle

// Quadrature steps per detent click; most encoders are 4. If it takes two clicks to
// change the value by one, set this to 2. If one click changes it by two, set it to 8.
const int ENC_STEPS_PER_DETENT = 4;
const bool ENC_REVERSED = true;  // flip if turning clockwise counts down

const uint8_t SCREEN_ROTATION = 0;  // 0 or 2; use 2 if the image is upside down

const uint32_t FLASH_PERIOD_MS = 250;  // NeoPixel and "WAKE UP!" title flash rate

// MOSFET switch modules (especially optocoupler-isolated ones) switch slowly, so keep
// this low. If the motor still doesn't respond to PWM, try 500 or 200.
const int PWM_FREQ_HZ = 1000;
const int PWM_BITS = 10;
const int PWM_MAX = (1 << PWM_BITS) - 1;

#if ESP_ARDUINO_VERSION_MAJOR >= 3
void pwmBegin() { ledcAttach(MOTOR_PWM_PIN, PWM_FREQ_HZ, PWM_BITS); }
void pwmWrite(uint32_t duty) { ledcWrite(MOTOR_PWM_PIN, duty); }
#else
const int PWM_CHANNEL = 0;
void pwmBegin() {
  ledcSetup(PWM_CHANNEL, PWM_FREQ_HZ, PWM_BITS);
  ledcAttachPin(MOTOR_PWM_PIN, PWM_CHANNEL);
}
void pwmWrite(uint32_t duty) { ledcWrite(PWM_CHANNEL, duty); }
#endif

// Only touch the NeoPixel when the color changes; each write is a short RMT burst.
void setPixel(uint8_t r, uint8_t g, uint8_t b) {
  static int32_t last = -1;
  int32_t color = (r << 16) | (g << 8) | b;
  if (color == last) return;
  last = color;
  neopixelWrite(PIN_NEOPIXEL, r, g, b);
}

int wrap(int value, int range) {
  value %= range;
  return value < 0 ? value + range : value;
}

// ---- Clock ----

const uint32_t SECONDS_PER_DAY = 86400;
const uint32_t MS_PER_HOUR = 3600000;

// Time of day is clockBaseSec (seconds since midnight) plus however long it's been
// since clockBaseMs.
uint32_t clockBaseSec = 0;
uint32_t clockBaseMs = 0;

uint32_t secondsOfDay() {
  uint32_t elapsed = millis() - clockBaseMs;
  // Fold whole hours into the base so elapsed never gets near millis()'s 49-day wrap.
  if (elapsed >= MS_PER_HOUR) {
    uint32_t hours = elapsed / MS_PER_HOUR;
    clockBaseMs += hours * MS_PER_HOUR;
    clockBaseSec = (clockBaseSec + hours * 3600) % SECONDS_PER_DAY;
    elapsed -= hours * MS_PER_HOUR;
  }
  return (clockBaseSec + elapsed / 1000) % SECONDS_PER_DAY;
}

void setClock(int hour, int minute) {
  clockBaseSec = hour * 3600 + minute * 60;
  clockBaseMs = millis();
}

// ---- Encoder ----

// Indexed by (previous AB << 2) | current AB: +1/-1 for a valid quadrature step,
// 0 for no change or a bounce that skipped a state.
DRAM_ATTR const int8_t QUAD_TRANSITIONS[16] = {0, -1, 1,  0, 1, 0, 0, -1,
                                               -1, 0, 0, 1, 0, 1, -1, 0};
volatile int32_t encoderSteps = 0;

void IRAM_ATTR onEncoderChange() {
  static uint8_t state = 0;
  state = ((state << 2) | (digitalRead(ENC_A_PIN) << 1) | digitalRead(ENC_B_PIN)) & 0x0F;
  encoderSteps += QUAD_TRANSITIONS[state];
}

// Detent clicks turned since the last call; positive = clockwise.
int readEncoderClicks() {
  static int32_t consumed = 0;
  int32_t clicks = (encoderSteps - consumed) / ENC_STEPS_PER_DETENT;
  consumed += clicks * ENC_STEPS_PER_DETENT;
  return ENC_REVERSED ? -clicks : clicks;
}

// ---- Button ----

enum ButtonEvent { BTN_NONE, BTN_CLICK, BTN_DOUBLE, BTN_LONG };

// Debounced active-low button with click, double-click and 2 s hold. With
// detectDouble false, clicks fire immediately on release instead of waiting
// DOUBLE_PRESS_MS to see whether a second press follows.
ButtonEvent readButton(bool detectDouble) {
  static bool stable = HIGH, lastRaw = HIGH;
  static uint32_t lastChange = 0, pressStart = 0, clickTime = 0;
  static bool longFired = false, clickPending = false, secondPress = false;
  uint32_t now = millis();

  if (!detectDouble) clickPending = secondPress = false;
  if (clickPending && now - clickTime > DOUBLE_PRESS_MS) {
    clickPending = false;
    return BTN_CLICK;
  }

  bool raw = digitalRead(ENC_BUTTON_PIN);
  if (raw != lastRaw) {
    lastRaw = raw;
    lastChange = now;
  }
  if (raw != stable && now - lastChange >= BUTTON_DEBOUNCE_MS) {
    stable = raw;
    if (stable == LOW) {
      pressStart = now;
      longFired = false;
      if (clickPending) {
        clickPending = false;
        secondPress = true;
      }
    } else if (!longFired) {
      if (secondPress) {
        secondPress = false;
        return BTN_DOUBLE;
      }
      if (!detectDouble) return BTN_CLICK;
      clickPending = true;
      clickTime = now;
    }
  }

  if (stable == LOW && !longFired && now - pressStart >= LONG_PRESS_MS) {
    longFired = true;
    secondPress = false;
    return BTN_LONG;
  }
  return BTN_NONE;
}

// ---- Alarm clock state ----

enum Mode { SHOW_TIME, SHOW_ALARM, SET_HOUR, SET_MINUTE, SET_ALARM_HOUR, SET_ALARM_MINUTE };
enum Ring { RING_IDLE, RINGING, SNOOZED };

Mode mode = SHOW_TIME;
Ring ring = RING_IDLE;
uint32_t snoozeStartMs = 0;

int alarmHour = 7;  // 24-hour
int alarmMinute = 0;
bool alarmArmed = false;
bool alarmFiredThisMinute = false;  // so turning the alarm off doesn't re-trigger it

// Clock time being edited in set mode; only applied if it was actually changed,
// so entering and leaving set mode doesn't reset the seconds.
int editHour = 0, editMinute = 0;
bool clockEdited = false;
uint32_t lastInputMs = 0;

bool inSetMode() { return mode >= SET_HOUR; }

void enterSetMode() {
  uint32_t sec = secondsOfDay();
  editHour = sec / 3600;
  editMinute = (sec / 60) % 60;
  clockEdited = false;
  mode = SET_HOUR;
  Serial.println("set mode");
}

void applyClockEdit() {
  if (!clockEdited) return;
  setClock(editHour, editMinute);
  clockEdited = false;
  Serial.printf("clock set to %02d:%02d\n", editHour, editMinute);
}

void exitSetMode() {
  applyClockEdit();
  mode = SHOW_TIME;
  Serial.printf("alarm %02d:%02d %s\n", alarmHour, alarmMinute, alarmArmed ? "ON" : "OFF");
}

void nextSetField() {
  switch (mode) {
    case SET_HOUR: mode = SET_MINUTE; break;
    case SET_MINUTE: applyClockEdit(); mode = SET_ALARM_HOUR; break;
    case SET_ALARM_HOUR: mode = SET_ALARM_MINUTE; break;
    default: exitSetMode(); break;
  }
}

void adjustSetField(int clicks) {
  switch (mode) {
    case SET_HOUR: editHour = wrap(editHour + clicks, 24); clockEdited = true; break;
    case SET_MINUTE: editMinute = wrap(editMinute + clicks, 60); clockEdited = true; break;
    case SET_ALARM_HOUR: alarmHour = wrap(alarmHour + clicks, 24); break;
    case SET_ALARM_MINUTE: alarmMinute = wrap(alarmMinute + clicks, 60); break;
    default: break;
  }
}

// Fire alarm from the main unit, active and not silenced. Set each loop from AlarmLink.
bool fireAlarm = false;

void handleButton(ButtonEvent ev) {
  if (ev == BTN_NONE) return;
  uint32_t now = millis();

  // During a fire alarm any press silences it here and tells the rest of the system.
  if (fireAlarm) {
    AlarmLink::silence();
    Serial.println("fire alarm silenced from the clock");
    return;
  }

  if (ring != RING_IDLE) {
    if (ev == BTN_LONG) {
      ring = RING_IDLE;
      Serial.println("alarm off");
    } else if (ev == BTN_CLICK && ring == RINGING) {
      ring = SNOOZED;
      snoozeStartMs = now;
      Serial.println("snoozed");
    }
    return;
  }

  if (inSetMode()) {
    if (ev == BTN_CLICK) nextSetField();
    if (ev == BTN_LONG) exitSetMode();
    return;
  }

  switch (ev) {
    case BTN_CLICK: mode = (mode == SHOW_TIME) ? SHOW_ALARM : SHOW_TIME; break;
    case BTN_DOUBLE:
      alarmArmed = !alarmArmed;
      Serial.printf("alarm %s\n", alarmArmed ? "armed" : "disarmed");
      break;
    case BTN_LONG: enterSetMode(); break;
    default: break;
  }
}

void updateAlarm(uint32_t now) {
  if (ring == SNOOZED && now - snoozeStartMs >= SNOOZE_MS) {
    ring = RINGING;
    Serial.println("snooze over, ringing");
  }

  uint32_t sec = secondsOfDay();
  bool atAlarmTime = (int)(sec / 3600) == alarmHour && (int)((sec / 60) % 60) == alarmMinute;
  if (!atAlarmTime) {
    alarmFiredThisMinute = false;
  } else if (alarmArmed && !alarmFiredThisMinute && ring == RING_IDLE && !inSetMode()) {
    alarmFiredThisMinute = true;
    ring = RINGING;
    mode = SHOW_TIME;
    Serial.println("ALARM ringing");
  }
}

// ---- Display ----

const int SCREEN_WIDTH = 128;
const int SCREEN_HEIGHT = 64;
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);

// Layout (many of these OLEDs have the top 16 rows in yellow, so the title fits there):
//   y  0-15  title, size 2. Shown inverted in set mode; flashes inverted while ringing.
//   y 20-43  HH:MM, size 3, with AM/PM (size 2) and the field being edited (size 1)
//            to its right
//   y 48-63  alarm status, size 2
// The SSD1306 is frame-buffered, so each frame is drawn off-screen and sent in one go
// (no flicker). Sending takes ~25 ms over I2C, so only send when something changed.
void render(uint32_t now) {
  uint32_t sec = secondsOfDay();
  bool blinkOff = (now / 400) % 2;  // edited field blinks in set mode

  const char *title;
  bool titleInverted = inSetMode();
  if (fireAlarm) {
    title = "FIRE ALARM";
    titleInverted = (now / FLASH_PERIOD_MS) % 2 == 0;
  } else if (ring == RINGING) {
    title = "WAKE UP!";
    titleInverted = (now / FLASH_PERIOD_MS) % 2 == 0;
  } else if (mode == SET_HOUR || mode == SET_MINUTE) {
    title = "SET TIME";
  } else if (mode == SET_ALARM_HOUR || mode == SET_ALARM_MINUTE) {
    title = "SET ALARM";
  } else if (mode == SHOW_ALARM) {
    title = "ALARM";
  } else {
    title = "TIME";
  }

  // Big HH:MM, in 12-hour form.
  int hour, minute;
  bool showingClock = false;
  switch (mode) {
    case SHOW_ALARM:
    case SET_ALARM_HOUR:
    case SET_ALARM_MINUTE: hour = alarmHour; minute = alarmMinute; break;
    case SET_HOUR:
    case SET_MINUTE: hour = editHour; minute = editMinute; break;
    default:
      hour = sec / 3600;
      minute = (sec / 60) % 60;
      showingClock = true;
      break;
  }
  char hourText[3], minuteText[3];
  snprintf(hourText, sizeof(hourText), "%2d", hour % 12 == 0 ? 12 : hour % 12);
  snprintf(minuteText, sizeof(minuteText), "%02d", minute);
  if (blinkOff && (mode == SET_HOUR || mode == SET_ALARM_HOUR)) strcpy(hourText, "  ");
  if (blinkOff && (mode == SET_MINUTE || mode == SET_ALARM_MINUTE)) strcpy(minuteText, "  ");
  char colon = (showingClock && sec % 2) ? ' ' : ':';  // colon ticks once a second
  char timeText[8];
  snprintf(timeText, sizeof(timeText), "%s%c%s", hourText, colon, minuteText);
  const char *ampm = hour < 12 ? "AM" : "PM";

  const char *label = "";
  if (mode == SET_HOUR || mode == SET_ALARM_HOUR) label = "HOUR";
  if (mode == SET_MINUTE || mode == SET_ALARM_MINUTE) label = "MIN";

  char status[16];
  if (fireAlarm) {
    strcpy(status, "PRESS=OFF");
  } else if (AlarmLink::silenced()) {
    strcpy(status, "SILENCED");
  } else if (ring == RINGING) {
    strcpy(status, "ALARMING");
  } else if (ring == SNOOZED) {
    uint32_t left = (SNOOZE_MS - (now - snoozeStartMs) + 999) / 1000;
    snprintf(status, sizeof(status), "SNOOZE %u", (unsigned)left);
  } else {
    strcpy(status, alarmArmed ? "ALARM SET" : "ALARM OFF");
  }

  char frame[64];
  snprintf(frame, sizeof(frame), "%s|%d|%s|%s|%s|%s", title, titleInverted, timeText, ampm,
           label, status);
  static char lastFrame[64] = "";
  if (strcmp(frame, lastFrame) == 0) return;
  strcpy(lastFrame, frame);

  display.clearDisplay();
  if (titleInverted) {
    display.fillRect(0, 0, SCREEN_WIDTH, 16, SSD1306_WHITE);
    display.setTextColor(SSD1306_BLACK);
  } else {
    display.setTextColor(SSD1306_WHITE);
  }
  display.setTextSize(2);
  display.setCursor(2, 0);
  display.print(title);

  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(3);
  display.setCursor(0, 20);
  display.print(timeText);
  display.setTextSize(2);
  display.setCursor(96, 20);
  display.print(ampm);
  display.setTextSize(1);
  display.setCursor(96, 38);
  display.print(label);

  display.setTextSize(2);
  display.setCursor(0, 48);
  display.print(status);
  display.display();
}

// ---- Screen check ----

uint8_t oledAddress = 0;  // 0 = no screen answered at startup

// Scans the I2C bus, prints everything that answers, and returns the OLED's address
// (0x3C or 0x3D), or 0 if neither answered.
uint8_t findOled() {
  uint8_t found = 0;
  int count = 0;
  Serial.printf("I2C scan on SDA=%d SCL=%d:\n", OLED_SDA_PIN, OLED_SCL_PIN);
  for (uint8_t addr = 1; addr < 127; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      count++;
      Serial.printf("  device at 0x%02X\n", addr);
      if ((addr == 0x3C || addr == 0x3D) && !found) found = addr;
    }
  }
  if (count == 0) Serial.println("  nothing found");
  if (found) {
    Serial.printf("OLED found at 0x%02X\n", found);
  } else {
    Serial.println("OLED NOT FOUND: check VCC/GND, and that SDA->SDA (GPIO 4), SCL->SCL "
                   "(GPIO 33) aren't swapped");
  }
  return found;
}

// ---- Main ----

void setup() {
  Serial.begin(115200);

  pwmBegin();
  pwmWrite(0);

  pinMode(MOTOR_TEST_PIN, INPUT_PULLUP);
  pinMode(ENC_A_PIN, INPUT_PULLUP);
  pinMode(ENC_B_PIN, INPUT_PULLUP);
  pinMode(ENC_BUTTON_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(ENC_A_PIN), onEncoderChange, CHANGE);
  attachInterrupt(digitalPinToInterrupt(ENC_B_PIN), onEncoderChange, CHANGE);

  // The pixel's supply is switched by NEOPIXEL_POWER (GPIO 8), so that has to be turned on first.
  pinMode(NEOPIXEL_POWER, OUTPUT);
  digitalWrite(NEOPIXEL_POWER, HIGH);
  setPixel(0, 40, 0);

  Wire.begin(OLED_SDA_PIN, OLED_SCL_PIN);
  Wire.setClock(400000);
  oledAddress = findOled();
  // periphBegin = false: Wire is already started on our pins above. display.begin()
  // only fails if it can't allocate the frame buffer; it doesn't check the screen is
  // there, which is why findOled() does.
  if (!display.begin(SSD1306_SWITCHCAPVCC, oledAddress ? oledAddress : OLED_ADDRESS, true,
                     false)) {
    Serial.println("OLED: out of memory for the frame buffer");
  }
  display.setRotation(SCREEN_ROTATION);
  display.clearDisplay();
  display.display();

  setClock(0, 0);
  AlarmLink::begin(-1);  // -1: the encoder button is read here and calls AlarmLink::silence()
  Serial.println("QT Py alarm clock ready");
}

void loop() {
  uint32_t now = millis();

  bool fireNow = AlarmLink::update();
  if (fireNow && !fireAlarm) {
    Serial.println("FIRE ALARM from main unit");
    if (inSetMode()) exitSetMode();
    mode = SHOW_TIME;
  } else if (!fireNow && fireAlarm) {
    Serial.println(AlarmLink::silenced() ? "fire alarm: silenced" : "fire alarm: cleared");
  }
  fireAlarm = fireNow;

  bool detectDouble = !fireAlarm && ring == RING_IDLE && !inSetMode();
  ButtonEvent ev = readButton(detectDouble);
  int clicks = readEncoderClicks();
  if (ev != BTN_NONE || clicks != 0) lastInputMs = now;

  handleButton(ev);
  if (clicks != 0 && inSetMode()) adjustSetField(clicks);
  if (inSetMode() && now - lastInputMs >= SET_MODE_TIMEOUT_MS) exitSetMode();

  updateAlarm(now);

  bool ringing = ring == RINGING;
  bool motorTest = digitalRead(MOTOR_TEST_PIN) == LOW;
  uint32_t duty = motorTest   ? PWM_MAX
                  : fireAlarm ? PWM_MAX * FIRE_MOTOR_DUTY_PERCENT / 100
                  : ringing   ? PWM_MAX * MOTOR_DUTY_PERCENT / 100
                              : 0;
  pwmWrite(duty);
  static uint32_t lastDuty = 0;
  if (duty != lastDuty) {
    lastDuty = duty;
    Serial.printf("motor duty %u%%%s\n", duty * 100 / PWM_MAX, motorTest ? " (BOOT test)" : "");
  }

  // NeoPixel: flashing red = fire alarm or clock alarm, yellow = snoozed, green = idle.
  if (fireAlarm || ringing) {
    setPixel((now / FLASH_PERIOD_MS) % 2 == 0 ? 40 : 0, 0, 0);
  } else if (ring == SNOOZED) {
    setPixel(30, 20, 0);
  } else {
    setPixel(0, 40, 0);
  }

  render(now);

  // Keep reporting a missing screen, so it's visible whenever the monitor is opened.
  static uint32_t lastOledWarn = 0;
  if (!oledAddress && now - lastOledWarn >= 3000) {
    lastOledWarn = now;
    Serial.println("OLED NOT FOUND at startup (reset the board after fixing the wiring)");
  }
  delay(2);
}
