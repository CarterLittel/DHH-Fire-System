// BENCH TEST: blink the onboard NeoPixel green to check a board works.
// Used by env:qtpy_blink (QT Py ESP32 Pico) and env:feather_blink (Feather ESP32 V2).
// Both boards switch the pixel's power with a GPIO, which has to be turned on first;
// it's just named differently in each board's definition.
#include <Arduino.h>

const uint32_t BLINK_MS = 500;
const uint8_t BRIGHTNESS = 40;  // out of 255

#if defined(NEOPIXEL_POWER)
const int PIXEL_POWER_PIN = NEOPIXEL_POWER;  // QT Py
#else
const int PIXEL_POWER_PIN = NEOPIXEL_I2C_POWER;  // Feather V2
#endif

void setup() {
  Serial.begin(115200);
  pinMode(PIXEL_POWER_PIN, OUTPUT);
  digitalWrite(PIXEL_POWER_PIN, HIGH);
  Serial.println("blink test ready");
}

void loop() {
  static bool on = false;
  on = !on;
  neopixelWrite(PIN_NEOPIXEL, 0, on ? BRIGHTNESS : 0, 0);
  Serial.println(on ? "on" : "off");
  delay(BLINK_MS);
}
