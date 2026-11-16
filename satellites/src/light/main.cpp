// Alarm satellite: ESP32 Feather V2 driving a few external NeoPixels. Flashes
// them red while the main unit's ESP-NOW alarm is active; otherwise shows a
// slow, dim rainbow so it's obvious the unit is powered and listening.
// ESP-NOW link: lib/AlarmLink. Protocol: docs/esp-now-protocol.md.
//
// Wiring:
//   Feather pin 27  -> 330 ohm resistor -> NeoPixel DIN
//   Feather USB     -> NeoPixel 5V/VCC (3 pixels at full red is ~60 mA)
//   Feather GND     -> NeoPixel GND
//   Off button      -> Feather pin 15 and GND (internal pull-up)
#include <Arduino.h>
#include <Adafruit_NeoPixel.h>
#include "AlarmLink.h"

const int STRIP_PIN = 27;
const int NUM_PIXELS = 3;

// Pressing this while the alarm is active silences this unit and broadcasts
// "cleared" to turn the alarm off everywhere. See lib/AlarmLink.
const int BUTTON_PIN = 15;  // use 38 for the Feather's built-in user button

const uint32_t FLASH_PERIOD_MS = 250;  // red on/off time while the alarm is active
const uint8_t ALARM_BRIGHTNESS = 255;  // full red, to be seen across a room

const uint32_t RAINBOW_CYCLE_MS = 6000;  // one full trip around the color wheel
const uint8_t IDLE_BRIGHTNESS = 60;     // out of 255; visible but not distracting

const uint32_t FRAME_MS = 20;  // strip refresh interval (50 fps)

// These pixels take RGB byte order (most NeoPixels are GRB). If red shows as green,
// the order is wrong.
Adafruit_NeoPixel strip(NUM_PIXELS, STRIP_PIN, NEO_RGB + NEO_KHZ800);

void showAlarm(uint32_t now) {
  bool redOn = (now / FLASH_PERIOD_MS) % 2 == 0;
  strip.fill(redOn ? strip.Color(ALARM_BRIGHTNESS, 0, 0) : 0);
}

// Each pixel sits at a different point on the color wheel, and the whole wheel
// slowly rotates, so the colors chase around the strip.
void showIdle(uint32_t now) {
  uint16_t baseHue = (uint32_t)(now % RAINBOW_CYCLE_MS) * 65536 / RAINBOW_CYCLE_MS;
  for (int i = 0; i < NUM_PIXELS; i++) {
    uint16_t hue = baseHue + (uint32_t)i * 65536 / NUM_PIXELS;
    strip.setPixelColor(i, strip.gamma32(strip.ColorHSV(hue, 255, IDLE_BRIGHTNESS)));
  }
}

void setup() {
  Serial.begin(115200);
  strip.begin();
  strip.clear();
  strip.show();

  AlarmLink::begin(BUTTON_PIN);
}

void loop() {
  bool active = AlarmLink::update();
  uint32_t now = millis();

  static uint32_t lastFrame = 0;
  if (now - lastFrame >= FRAME_MS) {
    lastFrame = now;
    if (active) {
      showAlarm(now);
    } else {
      showIdle(now);
    }
    strip.show();
  }

  static const char *lastState = "";
  const char *state = active ? "ALARM" : (AlarmLink::silenced() ? "SILENCED" : "IDLE");
  if (strcmp(state, lastState) != 0) {
    lastState = state;
    Serial.printf("state -> %s\n", state);
  }
  delay(5);
}
