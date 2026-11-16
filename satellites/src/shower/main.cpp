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
//   Brightness pot     -> wiper to QT Py TX (GPIO 5), ends to 3V and GND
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

// Must be an ADC1 pin (GPIO 1-10 on the S3): ADC2 can't be read while WiFi is on.
// On the QT Py ESP32-S3 that's A2, A3, SDA, SCL and TX; A0, A1 and RX are ADC2.
const int POT_PIN = TX;  // GPIO 5

const int BUTTON_PIN = A3;  // GPIO 8

// true for PNP high-side switches (BC212): pin LOW = LED on. Set false for an NPN
// transistor or N-channel MOSFET on the LED's - side (pin HIGH = LED on).
const bool COB_ACTIVE_LOW = true;

const uint32_t FLASH_PERIOD_MS = 250;  // on/off time while the alarm is active

// Brightness tuning: the pot sets the alarm brightness. With TUNING_MODE on, the COBs
// also show that brightness steadily while idle, and the serial monitor prints it, so
// you can turn the knob and pick a level. Once you've chosen, either leave the pot in
// as a brightness knob, or set ALARM_BRIGHTNESS, USE_POT = false, TUNING_MODE = false.
const bool USE_POT = true;
const bool TUNING_MODE = true;
const uint8_t ALARM_BRIGHTNESS = 255;  // out of 255; used when USE_POT is false
// COB brightness while idle. 0 = off, which saves battery; the onboard NeoPixel still
// shows the unit is on. Set to e.g. 10 for a dim glow.
const uint8_t IDLE_BRIGHTNESS = 0;

const int PWM_FREQ_HZ = 5000;  // above flicker for eyes and phone cameras
const int PWM_BITS = 8;

#if ESP_ARDUINO_VERSION_MAJOR >= 3
void cobBegin(int i) { ledcAttach(COB_PINS[i], PWM_FREQ_HZ, PWM_BITS); }
void cobPwm(int i, uint32_t duty) { ledcWrite(COB_PINS[i], duty); }
#else
void cobBegin(int i) {
  ledcSetup(i, PWM_FREQ_HZ, PWM_BITS);  // one LEDC channel per COB
  ledcAttachPin(COB_PINS[i], i);
}
void cobPwm(int i, uint32_t duty) { ledcWrite(i, duty); }
#endif

// level = brightness, 0 (off) to 255 (full). Inverts the duty for active-low wiring.
// 8-bit LEDC tops out at 255/256 duty, so full brightness for active-low is a duty of
// 0, which holds the pin solidly LOW; 256 = solid HIGH, so active-low "off" is fully off.
void cobWrite(int i, uint8_t level) {
  const uint32_t FULL = 1 << PWM_BITS;  // 256: pin held HIGH the whole period
  uint32_t duty = (level == 255) ? FULL : level;
  cobPwm(i, COB_ACTIVE_LOW ? FULL - duty : duty);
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

float smoothedPot = 0;

// Brightness from the pot, 1..255 (never 0, so the alarm always shows).
uint8_t readBrightness() {
  if (!USE_POT) return ALARM_BRIGHTNESS;
  // Light low-pass filter; the ESP32 ADC is noisy.
  smoothedPot += 0.15f * (analogRead(POT_PIN) - smoothedPot);
  return map((int)smoothedPot, 0, 4095, 1, 255);
}

void setup() {
  Serial.begin(115200);
  analogReadResolution(12);
  smoothedPot = analogRead(POT_PIN);
  for (int i = 0; i < NUM_COBS; i++) cobBegin(i);
  setCobs(IDLE_BRIGHTNESS);

  // The pixel's supply is switched by NEOPIXEL_POWER (GPIO 38), so that has to be turned on first.
  pinMode(NEOPIXEL_POWER, OUTPUT);
  digitalWrite(NEOPIXEL_POWER, HIGH);
  setPixel(0, 20, 0);

  AlarmLink::begin(BUTTON_PIN);
  Serial.println("shower unit ready");
}

void loop() {
  bool active = AlarmLink::update();
  uint32_t now = millis();
  bool flashOn = (now / FLASH_PERIOD_MS) % 2 == 0;

  uint8_t brightness = readBrightness();

  if (active) {
    setCobs(flashOn ? brightness : 0);
    setPixel(flashOn ? 40 : 0, 0, 0);
  } else {
    setCobs(TUNING_MODE ? brightness : IDLE_BRIGHTNESS);
    if (AlarmLink::silenced()) setPixel(30, 20, 0);
    else setPixel(0, 20, 0);
  }

  static uint32_t lastPrint = 0;
  if (TUNING_MODE && now - lastPrint >= 200) {
    lastPrint = now;
    Serial.printf("pot=%4d  brightness=%3u/255 (%3u%%)\n", (int)smoothedPot, brightness,
                  brightness * 100 / 255);
  }

  static const char *lastState = "";
  const char *state = active ? "ALARM" : (AlarmLink::silenced() ? "SILENCED" : "IDLE");
  if (strcmp(state, lastState) != 0) {
    lastState = state;
    Serial.printf("state -> %s\n", state);
  }
  delay(5);
}
