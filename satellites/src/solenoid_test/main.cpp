// BENCH TEST: ESP32-S3 dev board firing a small 12 V solenoid through a DRV8871,
// with the DRV8871's motor supply coming from a boost converter (3.3 V -> 12 V).
// Fires every 500 ms and blinks the onboard NeoPixel green in time with it.
//
// Wiring:
//   GPIO 8  -> DRV8871 IN1  (pulsed)
//   GPIO 9  -> DRV8871 IN2  (held LOW)
//   Solenoid across DRV8871 OUT1 and OUT2
//
// If the board keeps restarting, the solenoid is probably pulling the 3.3 V rail down;
// setup() prints the reason for each restart. See docs/pinout.md.
#include <Arduino.h>
#include <esp_system.h>

const int SOL_IN1_PIN = 8;
const int SOL_IN2_PIN = 9;
const int PIXEL_PIN = 48;  // onboard NeoPixel; some DevKitC-1 v1.1 boards use 38 instead

const uint32_t SOL_PERIOD_MS = 500;
const uint32_t SOL_PULSE_MS = 50;  // long enough to fully pull in; tune for your solenoid

const uint8_t PIXEL_GREEN = 40;  // out of 255

void setup() {
  Serial.begin(115200);

  pinMode(SOL_IN1_PIN, OUTPUT);
  pinMode(SOL_IN2_PIN, OUTPUT);
  digitalWrite(SOL_IN1_PIN, LOW);
  digitalWrite(SOL_IN2_PIN, LOW);
  neopixelWrite(PIXEL_PIN, 0, 0, 0);

  // ESP_RST_BROWNOUT (9) here means the supply sagged when the solenoid fired.
  Serial.printf("solenoid test ready, reset reason %d\n", (int)esp_reset_reason());
}

void loop() {
  static uint32_t fires = 0;

  neopixelWrite(PIXEL_PIN, 0, PIXEL_GREEN, 0);
  digitalWrite(SOL_IN1_PIN, HIGH);
  delay(SOL_PULSE_MS);

  digitalWrite(SOL_IN1_PIN, LOW);
  neopixelWrite(PIXEL_PIN, 0, 0, 0);
  Serial.printf("fire %u\n", (unsigned)++fires);
  delay(SOL_PERIOD_MS - SOL_PULSE_MS);
}
