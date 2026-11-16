// TEST BUILD of the motor unit: a standalone alarm clock. The motor and solenoid
// run at fixed rates when the alarm goes off; a rotary encoder (with push button)
// is the only control and a 1.44" 128x128 ST7735 TFT shows the time.
// The regular ESP-NOW motor unit is untouched in src/motor/ (env "motor").
//
// Wiring:
//   Feather pin 27  -> motor DRV8871 IN1     (PWM)
//   Feather pin 33  -> motor DRV8871 IN2     (held LOW)
//   Feather pin 32  -> solenoid DRV8871 IN1  (pulsed)
//   Feather pin 14  -> solenoid DRV8871 IN2  (held LOW)
//   Encoder CLK     -> Feather A0 (GPIO 26)
//   Encoder DT      -> Feather A1 (GPIO 25)
//   Encoder SW      -> Feather pin 15 (other side of the switch to GND)
//   Encoder + / GND -> 3V / GND
//   TFT SCL (SCK)   -> Feather SCK (GPIO 5)
//   TFT SDA (MOSI)  -> Feather MO  (GPIO 19)
//   TFT CS          -> Feather A5  (GPIO 4)
//   TFT DC (A0/RS)  -> Feather TX  (GPIO 8)
//   TFT RES         -> Feather RX  (GPIO 7)
//   TFT VCC / BL    -> 3V,  TFT GND -> GND
//
// Controls:
//   Clock or alarm view:  press = toggle clock/alarm view, double press = arm/disarm
//                         alarm, hold 2 s = set mode
//   Set mode:             turn = change value, press = next field
//                         (hour -> minute -> alarm hour -> alarm minute -> done),
//                         hold 2 s = save and exit
//   Alarm ringing:        press = snooze 30 s, hold 2 s = turn off
//   Snoozed:              hold 2 s = turn off
//
// There's no RTC, so the time resets to 12:00 AM whenever the board loses power.
#include <Arduino.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>

// ---- Pins ----

const int MOTOR_IN1_PIN = 27;
const int MOTOR_IN2_PIN = 33;
const int SOL_IN1_PIN = 32;
const int SOL_IN2_PIN = 14;

const int ENC_A_PIN = A0;       // GPIO 26, encoder CLK
const int ENC_B_PIN = A1;       // GPIO 25, encoder DT
const int ENC_BUTTON_PIN = 15;  // encoder SW

// SCK and MOSI are the Feather's hardware SPI pins (5 and 19).
const int TFT_CS_PIN = A5;   // GPIO 4
const int TFT_DC_PIN = TX;   // GPIO 8
const int TFT_RST_PIN = RX;  // GPIO 7

// ---- Tuning ----

// Fixed alarm outputs (the pots are gone in this build).
const uint32_t MOTOR_DUTY_PERCENT = 75;
const uint32_t SOL_PULSE_MS = 50;
const uint32_t SOL_PERIOD_MS = 250;  // 4 fires per second
const uint32_t SNOOZE_MS = 30000;

const uint32_t BUTTON_DEBOUNCE_MS = 30;
const uint32_t LONG_PRESS_MS = 2000;
const uint32_t DOUBLE_PRESS_MS = 350;   // max gap between the two presses of a double press
const uint32_t SET_MODE_TIMEOUT_MS = 30000;  // leave set mode (saving) after this long idle

// Quadrature steps per detent click; most encoders are 4. If it takes two clicks to
// change the value by one, set this to 2. If one click changes it by two, set it to 8.
const int ENC_STEPS_PER_DETENT = 4;
const bool ENC_REVERSED = false;  // flip if turning clockwise counts down

const uint8_t SCREEN_ROTATION = 2;  // 0-3; change if the image is sideways or upside down

const uint32_t FLASH_PERIOD_MS = 250;  // NeoPixel and "WAKE UP!" banner flash rate

const int PWM_FREQ_HZ = 5000;
const int PWM_BITS = 10;
const int PWM_MAX = (1 << PWM_BITS) - 1;

#if ESP_ARDUINO_VERSION_MAJOR >= 3
void pwmBegin() { ledcAttach(MOTOR_IN1_PIN, PWM_FREQ_HZ, PWM_BITS); }
void pwmWrite(uint32_t duty) { ledcWrite(MOTOR_IN1_PIN, duty); }
#else
const int PWM_CHANNEL = 0;
void pwmBegin() {
  ledcSetup(PWM_CHANNEL, PWM_FREQ_HZ, PWM_BITS);
  ledcAttachPin(MOTOR_IN1_PIN, PWM_CHANNEL);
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

void handleButton(ButtonEvent ev) {
  if (ev == BTN_NONE) return;
  uint32_t now = millis();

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

Adafruit_ST7735 tft(TFT_CS_PIN, TFT_DC_PIN, TFT_RST_PIN);

const uint16_t COLOR_GRAY = 0x7BEF;
const uint16_t COLOR_DARK_GRAY = 0x39E7;

// Text that's only redrawn when its contents or colors change. Every string drawn
// into a field is padded to the same width, and text is drawn with a background
// color, so new text fully covers the old without clearing (no flicker).
struct TextField {
  int16_t x, y;
  uint8_t size;
  char last[16];
  uint16_t lastFg, lastBg;
};

TextField titleField = {4, 2, 2, "", 0, 0};
TextField timeField = {4, 34, 4, "", 0, 0};
TextField labelField = {4, 72, 2, "", 0, 0};
TextField ampmField = {100, 72, 2, "", 0, 0};
TextField alarmField = {4, 104, 2, "", 0, 0};

void drawField(TextField &f, const char *text, uint16_t fg, uint16_t bg) {
  if (strcmp(text, f.last) == 0 && fg == f.lastFg && bg == f.lastBg) return;
  strncpy(f.last, text, sizeof(f.last) - 1);
  f.lastFg = fg;
  f.lastBg = bg;
  tft.setTextSize(f.size);
  tft.setTextColor(fg, bg);
  tft.setCursor(f.x, f.y);
  tft.print(text);
}

void render(uint32_t now) {
  uint32_t sec = secondsOfDay();
  bool blinkOff = (now / 400) % 2;  // edited field blinks in set mode

  // Title banner: a colored band across the top.
  const char *title;
  uint16_t titleFg = ST77XX_WHITE, titleBg;
  if (ring == RINGING) {
    title = "WAKE UP!  ";
    titleBg = (now / FLASH_PERIOD_MS) % 2 ? ST77XX_BLACK : ST77XX_RED;
  } else if (mode == SET_HOUR || mode == SET_MINUTE) {
    title = "SET TIME  ";
    titleBg = ST77XX_BLUE;
  } else if (mode == SET_ALARM_HOUR || mode == SET_ALARM_MINUTE) {
    title = "SET ALARM ";
    titleBg = ST77XX_MAGENTA;
  } else if (mode == SHOW_ALARM) {
    title = "ALARM     ";
    titleBg = ST77XX_MAGENTA;
  } else {
    title = "TIME      ";
    titleBg = COLOR_DARK_GRAY;
  }
  if (titleBg != titleField.lastBg) tft.fillRect(0, 0, tft.width(), 20, titleBg);
  drawField(titleField, title, titleFg, titleBg);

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
  drawField(timeField, timeText, ST77XX_WHITE, ST77XX_BLACK);

  // Which field is being edited, and AM/PM.
  const char *label = "    ";
  if (mode == SET_HOUR || mode == SET_ALARM_HOUR) label = "HOUR";
  if (mode == SET_MINUTE || mode == SET_ALARM_MINUTE) label = "MIN ";
  drawField(labelField, label, ST77XX_CYAN, ST77XX_BLACK);
  drawField(ampmField, hour < 12 ? "AM" : "PM", ST77XX_YELLOW, ST77XX_BLACK);

  // Alarm status line. All strings padded to 10 characters so a shorter one fully
  // covers a longer one.
  char status[16];
  uint16_t statusColor;
  if (ring == RINGING) {
    strcpy(status, "ALARMING  ");
    statusColor = ST77XX_RED;
  } else if (ring == SNOOZED) {
    uint32_t left = (SNOOZE_MS - (now - snoozeStartMs) + 999) / 1000;
    snprintf(status, sizeof(status), "SNOOZE %-3u", (unsigned)left);
    statusColor = ST77XX_YELLOW;
  } else if (alarmArmed) {
    strcpy(status, "ALARM SET ");
    statusColor = ST77XX_GREEN;
  } else {
    strcpy(status, "ALARM OFF ");
    statusColor = COLOR_GRAY;
  }
  drawField(alarmField, status, statusColor, ST77XX_BLACK);
}

// ---- Main ----

void setup() {
  Serial.begin(115200);

  pinMode(MOTOR_IN2_PIN, OUTPUT);
  digitalWrite(MOTOR_IN2_PIN, LOW);
  pwmBegin();
  pwmWrite(0);

  pinMode(SOL_IN1_PIN, OUTPUT);
  pinMode(SOL_IN2_PIN, OUTPUT);
  digitalWrite(SOL_IN1_PIN, LOW);
  digitalWrite(SOL_IN2_PIN, LOW);

  pinMode(ENC_A_PIN, INPUT_PULLUP);
  pinMode(ENC_B_PIN, INPUT_PULLUP);
  pinMode(ENC_BUTTON_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(ENC_A_PIN), onEncoderChange, CHANGE);
  attachInterrupt(digitalPinToInterrupt(ENC_B_PIN), onEncoderChange, CHANGE);

  // The pixel's supply is switched by NEOPIXEL_I2C_POWER, so that has to be turned on first.
  pinMode(NEOPIXEL_I2C_POWER, OUTPUT);
  digitalWrite(NEOPIXEL_I2C_POWER, HIGH);
  setPixel(0, 40, 0);

  tft.initR(INITR_144GREENTAB);
  tft.setRotation(SCREEN_ROTATION);
  tft.fillScreen(ST77XX_BLACK);
  tft.drawFastHLine(0, 96, tft.width(), COLOR_DARK_GRAY);

  setClock(0, 0);
  Serial.println("alarm clock test build ready");
}

void loop() {
  uint32_t now = millis();

  bool detectDouble = ring == RING_IDLE && !inSetMode();
  ButtonEvent ev = readButton(detectDouble);
  int clicks = readEncoderClicks();
  if (ev != BTN_NONE || clicks != 0) lastInputMs = now;

  handleButton(ev);
  if (clicks != 0 && inSetMode()) adjustSetField(clicks);
  if (inSetMode() && now - lastInputMs >= SET_MODE_TIMEOUT_MS) exitSetMode();

  updateAlarm(now);

  bool ringing = ring == RINGING;
  pwmWrite(ringing ? PWM_MAX * MOTOR_DUTY_PERCENT / 100 : 0);

  static uint32_t lastFire = 0;
  static bool solOn = false;
  if (solOn && now - lastFire >= SOL_PULSE_MS) {
    solOn = false;
    digitalWrite(SOL_IN1_PIN, LOW);
  }
  if (ringing && !solOn && now - lastFire >= SOL_PERIOD_MS) {
    solOn = true;
    lastFire = now;
    digitalWrite(SOL_IN1_PIN, HIGH);
  }

  // NeoPixel: flashing red = ringing, yellow = snoozed, green = idle.
  if (ringing) {
    setPixel((now / FLASH_PERIOD_MS) % 2 == 0 ? 40 : 0, 0, 0);
  } else if (ring == SNOOZED) {
    setPixel(30, 20, 0);
  } else {
    setPixel(0, 40, 0);
  }

  render(now);
  delay(2);
}
