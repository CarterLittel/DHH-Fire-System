// Alarm satellite for the shower: Adafruit QT Py ESP32-S3 (no PSRAM) with a LiPo BFF, driving
// three single-color COB LEDs. Flashes them while the DHH main unit's ESP-NOW alarm
// is active; the button silences this unit and broadcasts "cleared" to the system.
// Same behavior as the light unit (src/light/), with COB LEDs instead of NeoPixels.
// ESP-NOW link: lib/AlarmLink. Protocol: docs/esp-now-protocol.md.
//
// Wiring (see docs/pinout.md):
//   QT Py A0 (GPIO 18) -> 1k -> COB 1 transistor base
//   QT Py A1 (GPIO 17) -> 1k -> COB 2 transistor base
//   QT Py A2 (GPIO 9)  -> 1k -> COB 3 transistor base
//   Off button         -> QT Py A3 (GPIO 8) and GND (internal pull-up)
//
// The COBs draw more current than a GPIO pin can supply, so each pin switches a
// BC212 PNP transistor on the LED's + side: emitter to 3V, collector to COB +,
// COB - to GND, 10k from base to 3V. The pin goes LOW to turn the LED on.
//
// Onboard NeoPixel: dim green = idle and listening, flashing red = alarm,
// yellow = silenced.
#include <Arduino.h>
#include "AlarmLink.h"

const int NUM_COBS = 3;
const int COB_PINS[NUM_COBS] = {A0, A1, A2};  // GPIO 18, 17, 9

const int BUTTON_PIN = A3;  // GPIO 8

// true for PNP high-side switches (BC212): pin LOW = LED on. Set false for an NPN
// transistor or N-channel MOSFET on the LED's - side (pin HIGH = LED on).
const bool COB_ACTIVE_LOW = true;

const uint32_t FLASH_PERIOD_MS = 250;  // on/off time while the alarm is active

// COB brightness while flashing, as PWM duty (chosen by eye on the bench).
const uint32_t ALARM_BRIGHTNESS_PERCENT = 75;
const uint8_t ALARM_BRIGHTNESS = ALARM_BRIGHTNESS_PERCENT * 255 / 100;  // 191 of 255
// COB brightness while idle (no alarm). 0 = off: the COBs only light during an alarm,
// which also saves battery. The onboard NeoPixel still shows the unit is on.
const uint8_t IDLE_BRIGHTNESS = 0;

const int PWM_FREQ_HZ = 5000;  // above flicker for eyes and phone cameras
const int PWM_BITS = 8;

// The duty for "off", so each pin starts dark. LEDC starts a channel at duty 0, which
// for active-low wiring is fully ON, so without this every COB flashed at startup.
const uint32_t PWM_FULL = 1 << PWM_BITS;  // 256: pin held HIGH the whole period
const uint32_t OFF_DUTY = COB_ACTIVE_LOW ? PWM_FULL : 0;

#if ESP_ARDUINO_VERSION_MAJOR >= 3
void cobBegin(int i) {
  ledcAttach(COB_PINS[i], PWM_FREQ_HZ, PWM_BITS);
  ledcWrite(COB_PINS[i], OFF_DUTY);
}
void cobPwm(int i, uint32_t duty) { ledcWrite(COB_PINS[i], duty); }
#else
void cobBegin(int i) {
  // Drive the pin to "off" first, then set the channel's duty before attaching it,
  // so the pin never sees duty 0.
  pinMode(COB_PINS[i], OUTPUT);
  digitalWrite(COB_PINS[i], COB_ACTIVE_LOW ? HIGH : LOW);
  ledcSetup(i, PWM_FREQ_HZ, PWM_BITS);  // one LEDC channel per COB
  ledcWrite(i, OFF_DUTY);
  ledcAttachPin(COB_PINS[i], i);
}
void cobPwm(int i, uint32_t duty) { ledcWrite(i, duty); }
#endif

// level = brightness, 0 (off) to 255 (full). Inverts the duty for active-low wiring.
// 8-bit LEDC tops out at 255/256 duty, so full brightness for active-low is a duty of
// 0, which holds the pin solidly LOW; 256 = solid HIGH, so active-low "off" is fully off.
void cobWrite(int i, uint8_t level) {
  uint32_t duty = (level == 255) ? PWM_FULL : level;
  cobPwm(i, COB_ACTIVE_LOW ? PWM_FULL - duty : duty);
}

void setCobs(uint8_t level) {
  static int last = -1;  // -1 so the first call always writes
  if (level == last) return;
  last = level;
  for (int i = 0; i < NUM_COBS; i++) cobWrite(i, level);
}

// Only touch the NeoPixel when the color changes; each write is a short RMT burst.
void setPixel(uint8_t r, uint8_t g, uint8_t b) {
  static int32_t last = -1;
  int32_t color = (r << 16) | (g << 8) | b;
  if (color == last) return;
  last = color;
  neopixelWrite(PIN_NEOPIXEL, r, g, b);
}

void setup() {
  Serial.begin(115200);
  for (int i = 0; i < NUM_COBS; i++) cobBegin(i);
  setCobs(IDLE_BRIGHTNESS);

  // The pixel's supply is switched by NEOPIXEL_POWER (GPIO 38), so that has to be turned on first.
  pinMode(NEOPIXEL_POWER, OUTPUT);
  digitalWrite(NEOPIXEL_POWER, HIGH);
  setPixel(0, 20, 0);

  AlarmLink::begin(BUTTON_PIN);
  Serial.printf("shower unit ready, alarm brightness %u%%\n", (unsigned)ALARM_BRIGHTNESS_PERCENT);
}

void loop() {
  bool active = AlarmLink::update();
  uint32_t now = millis();
  bool flashOn = (now / FLASH_PERIOD_MS) % 2 == 0;

  if (active) {
    setCobs(flashOn ? ALARM_BRIGHTNESS : 0);
    setPixel(flashOn ? 40 : 0, 0, 0);
  } else {
    setCobs(IDLE_BRIGHTNESS);
    if (AlarmLink::silenced()) setPixel(30, 20, 0);
    else setPixel(0, 20, 0);
  }

  static const char *lastState = "";
  const char *state = active ? "ALARM" : (AlarmLink::silenced() ? "SILENCED" : "IDLE");
  if (strcmp(state, lastState) != 0) {
    lastState = state;
    Serial.printf("state -> %s\n", state);
  }
  delay(5);
}
