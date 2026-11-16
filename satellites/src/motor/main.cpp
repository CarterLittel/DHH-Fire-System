// Alarm satellite: ESP32 Feather V2 that runs a DC motor and a pulsing solenoid
// (each through its own DRV8871) while the main unit's ESP-NOW alarm is active.
// ESP-NOW link: lib/AlarmLink. Protocol: docs/esp-now-protocol.md.
//
// Wiring:
//   Feather pin 27  -> motor DRV8871 IN1     (PWM)
//   Feather pin 33  -> motor DRV8871 IN2     (held LOW)
//   Feather pin 32  -> solenoid DRV8871 IN1  (pulsed)
//   Feather pin 14  -> solenoid DRV8871 IN2  (held LOW)
//   Motor pot wiper    -> Feather A2 (GPIO 34)
//   Solenoid pot wiper -> Feather A3 (GPIO 39)
//   Pot ends        -> 3V and GND  (NOT USB/5V - the ADC maxes out at 3.3V)
//   Off button      -> Feather pin 15 and GND (internal pull-up)
//
// NeoPixel: solid green = idle, flashing red = alarm active.
#include <Arduino.h>
#include "AlarmLink.h"

// Drive/coast mode: IN1 is PWM'd and IN2 stays LOW, so the driver alternates
// between forward (IN1 HIGH) and coast (IN1 LOW). IN1's duty is the motor's duty,
// which keeps scope traces easy to read.
const int MOTOR_IN1_PIN = 27;
const int MOTOR_IN2_PIN = 33;
const int POT_PIN = A2;  // GPIO 34, ADC1 so it keeps working with WiFi on (ADC2 doesn't)

// The solenoid fires at full power for SOL_PULSE_MS, then releases and returns to
// rest. Its pot sets how often that happens; the bottom of the knob is off.
const int SOL_IN1_PIN = 32;
const int SOL_IN2_PIN = 14;
const int SOL_POT_PIN = A3;  // GPIO 39, also ADC1
const uint32_t SOL_PULSE_MS = 50;           // long enough to fully pull in; tune for your solenoid
// Keep the fastest period comfortably above SOL_PULSE_MS so the plunger has time
// to return between fires (125 ms = 50 ms on, 75 ms off).
const uint32_t SOL_SLOWEST_PERIOD_MS = 750;  // knob just past off: ~1.3 fires per second
const uint32_t SOL_FASTEST_PERIOD_MS = 125;  // knob at max: 8 fires per second

// Pressing this while the alarm is active silences this unit and broadcasts
// "cleared" to turn the alarm off everywhere. See lib/AlarmLink.
const int BUTTON_PIN = 15;  // use 38 for the Feather's built-in user button

const uint32_t FLASH_PERIOD_MS = 250;  // red on/off time while the alarm is active

const int PWM_FREQ_HZ = 5000;  // audible, but low enough for the motor to start at low duty
const int PWM_BITS = 10;
const int PWM_MAX = (1 << PWM_BITS) - 1;

// Pot readings below this count as "off", so the motor stops cleanly at
// the bottom of the knob instead of buzzing on a duty too low to turn it.
const int POT_DEADBAND = 80;  // out of 4095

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

// duty is motor speed, 0..PWM_MAX. 0 lets the motor coast (both inputs LOW).
void motorWrite(uint32_t duty) { pwmWrite(duty); }

// Only touch the NeoPixel when the color changes; each write is a short RMT burst.
void setPixel(uint8_t r, uint8_t g, uint8_t b) {
  static int32_t last = -1;
  int32_t color = (r << 16) | (g << 8) | b;
  if (color == last) return;
  last = color;
  neopixelWrite(PIN_NEOPIXEL, r, g, b);
}


// ---- Main ----

float smoothedPot = 0;
float smoothedSolPot = 0;

void setup() {
  Serial.begin(115200);
  analogReadResolution(12);
  pinMode(MOTOR_IN2_PIN, OUTPUT);
  digitalWrite(MOTOR_IN2_PIN, LOW);
  pwmBegin();
  motorWrite(0);
  smoothedPot = analogRead(POT_PIN);

  pinMode(SOL_IN1_PIN, OUTPUT);
  pinMode(SOL_IN2_PIN, OUTPUT);
  digitalWrite(SOL_IN1_PIN, LOW);
  digitalWrite(SOL_IN2_PIN, LOW);
  smoothedSolPot = analogRead(SOL_POT_PIN);

  // The pixel's supply is switched by NEOPIXEL_I2C_POWER, so that has to be turned on first.
  pinMode(NEOPIXEL_I2C_POWER, OUTPUT);
  digitalWrite(NEOPIXEL_I2C_POWER, HIGH);
  setPixel(0, 40, 0);  // dim green; 255 is blinding

  AlarmLink::begin(BUTTON_PIN);
}

void loop() {
  bool active = AlarmLink::update();
  uint32_t now = millis();

  // Light low-pass filter; the ESP32 ADC is noisy and jitter shows up as speed wobble.
  // Pots are read even when idle so the serial readout shows the knob settings.
  smoothedPot += 0.15f * (analogRead(POT_PIN) - smoothedPot);
  int pot = (int)smoothedPot;

  uint32_t duty = 0;
  if (pot > POT_DEADBAND) {
    duty = map(pot, POT_DEADBAND, 4095, 0, PWM_MAX);
  }
  motorWrite(active ? duty : 0);

  smoothedSolPot += 0.15f * (analogRead(SOL_POT_PIN) - smoothedSolPot);
  int solPot = (int)smoothedSolPot;

  uint32_t solPeriod = 0;  // 0 = solenoid off
  if (solPot > POT_DEADBAND) {
    solPeriod = map(solPot, POT_DEADBAND, 4095, SOL_SLOWEST_PERIOD_MS, SOL_FASTEST_PERIOD_MS);
  }

  static uint32_t lastFire = 0;
  static bool solOn = false;
  if (solOn && now - lastFire >= SOL_PULSE_MS) {
    solOn = false;
    digitalWrite(SOL_IN1_PIN, LOW);
  }
  if (active && !solOn && solPeriod > 0 && now - lastFire >= solPeriod) {
    solOn = true;
    lastFire = now;
    digitalWrite(SOL_IN1_PIN, HIGH);
  }

  if (active) {
    bool redOn = (now / FLASH_PERIOD_MS) % 2 == 0;
    setPixel(redOn ? 40 : 0, 0, 0);
  } else {
    setPixel(0, 40, 0);
  }

  static uint32_t lastPrint = 0;
  if (now - lastPrint >= 100) {
    lastPrint = now;
    const char *state = active ? "ALARM" : (AlarmLink::silenced() ? "SILENCED" : "IDLE");
    uint32_t percent = duty * 100 / PWM_MAX;
    const char *speed;
    if (duty == 0) speed = "OFF";
    else if (percent < 33) speed = "SLOW";
    else if (percent < 66) speed = "MEDIUM";
    else speed = "FAST";
    Serial.printf("%-8s | pot=%4d  duty=%4u/%d (%3u%%)  %-6s", state, pot, duty, PWM_MAX,
                  percent, speed);
    if (solPeriod > 0) {
      Serial.printf("  | sol pot=%4d  every %4u ms\n", solPot, solPeriod);
    } else {
      Serial.printf("  | sol pot=%4d  OFF\n", solPot);
    }
  }
  delay(5);
}
