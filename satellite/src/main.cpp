// Satellite unit: bed shaker or shower light.
//
// Listens for the main unit's ESP-NOW AlarmStateMessage (see
// ../../docs/esp-now-protocol.md - this file follows that contract) and runs
// an alert pattern on one MOSFET-switched output while the alarm is active.
// Its button broadcasts the same message back, so pressing it silences (or
// tests) the whole system, not just this unit.
//
// Which unit and which board are picked by build flags in ../platformio.ini:
//   UNIT_BED_SHAKER / UNIT_SHOWER_LIGHT, and OUTPUT_PIN, BUTTON_PIN, BATT_PIN,
//   STATUS_PIXEL_PIN, STATUS_PIXEL_POWER_PIN.
//
// Never drive the motor or LED from a GPIO or from the 3V3 pin. OUTPUT_PIN
// goes to the gate of a logic-level N-MOSFET (e.g. AO3400) that switches the
// load from 5V/USB or the battery - see README.md in this folder.

#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <Adafruit_NeoPixel.h>

#if !defined(UNIT_BED_SHAKER) && !defined(UNIT_SHOWER_LIGHT)
#error "Build with -D UNIT_BED_SHAKER or -D UNIT_SHOWER_LIGHT (see platformio.ini)"
#endif
#if !defined(OUTPUT_PIN) || !defined(BUTTON_PIN) || !defined(BATT_PIN)
#error "Board pins not set - build one of the envs in platformio.ini"
#endif

// --- ESP-NOW contract (must match src/main.cpp and docs/esp-now-protocol.md)
#define ESPNOW_WIFI_CHANNEL 1
#define ESPNOW_MSG_ALARM_STATE 1

typedef struct {
  uint8_t msgType;
  uint8_t triggered;
} AlarmStateMessage;

uint8_t broadcastAddress[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// The main unit resends triggered=1 every second while the alarm is on. If
// nothing arrives for this long, assume the main unit lost power or crashed
// and stop. Deliberately long: stopping a real alert early is worse than a
// shaker that runs a bit after a main unit failure. The button always stops
// it immediately.
#define LINK_TIMEOUT_MS 60000

// --- Output pattern -------------------------------------------------------
// PWM at 20 kHz so neither the motor nor the MOSFET whines audibly.
#define OUT_LEDC_CH   0
#define OUT_PWM_HZ    20000
#define OUT_PWM_BITS  8

#if defined(UNIT_BED_SHAKER)
// Long buzzes with short gaps: the change between on and off is what wakes
// people, and a steady buzz is easier to sleep through.
#define UNIT_NAME   "bed shaker"
#define PATTERN_ON_MS   1000
#define PATTERN_OFF_MS  400
#define PATTERN_DUTY    255
#else
// Short bright flashes at 1 Hz. UL 1971 strobes run at 1-2 Hz; stay under
// 3 Hz to keep clear of photosensitive-seizure range.
#define UNIT_NAME   "shower light"
#define PATTERN_ON_MS   100
#define PATTERN_OFF_MS  900
#define PATTERN_DUTY    255
#endif

// --- Battery --------------------------------------------------------------
// Both supported boards put a /2 divider on BATT_PIN. On the QT Py + LiPo
// BFF it measures the 5V line after a Schottky diode, so it reads ~4.7 V on
// USB and the battery voltage (minus the diode) on battery.
#define BATT_DIVIDER      2.0f
#define BATT_USB_V        4.3f  // above this, assume USB power
#define BATT_LOW_V        3.5f  // warn below this
#define BATT_CHECK_MS     10000

#define DEBOUNCE_MS 30
#define BUTTON_RESEND_COUNT 3   // button broadcasts are repeated, since there's no ack

Adafruit_NeoPixel statusPixel(1, STATUS_PIXEL_PIN, NEO_GRB + NEO_KHZ800);

// Written from the ESP-NOW receive callback (WiFi task), read in loop().
volatile bool hasPendingRemote = false;
volatile bool pendingRemoteTriggered = false;

bool alerting = false;
unsigned long lastAlarmMsgAt = 0;
unsigned long patternStartAt = 0;
bool batteryLow = false;
bool onUsb = true;

void onEspNowRecv(const uint8_t *mac, const uint8_t *data, int len) {
  if (len < (int)sizeof(AlarmStateMessage)) return;
  AlarmStateMessage msg;
  memcpy(&msg, data, sizeof(msg));
  if (msg.msgType != ESPNOW_MSG_ALARM_STATE) return; // unknown type - ignore
  pendingRemoteTriggered = msg.triggered != 0;
  hasPendingRemote = true;
}

void setupEspNow() {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(ESPNOW_WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(false);

  if (esp_now_init() != ESP_OK) {
    Serial.println("ESP-NOW init failed");
    return;
  }
  esp_now_register_recv_cb(onEspNowRecv);

  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, broadcastAddress, 6);
  peer.channel = ESPNOW_WIFI_CHANNEL;
  peer.encrypt = false;
  if (esp_now_add_peer(&peer) != ESP_OK) {
    Serial.println("ESP-NOW: failed to add broadcast peer");
  }
}

void broadcastAlarmState(bool triggered) {
  AlarmStateMessage msg = {ESPNOW_MSG_ALARM_STATE, (uint8_t)(triggered ? 1 : 0)};
  for (int i = 0; i < BUTTON_RESEND_COUNT; i++) {
    esp_now_send(broadcastAddress, (uint8_t *)&msg, sizeof(msg));
    delay(20);
  }
}

void setAlerting(bool on, const char *why) {
  if (on == alerting) return;
  alerting = on;
  patternStartAt = millis();
  if (!on) ledcWrite(OUT_LEDC_CH, 0);
  Serial.printf("%s %s (%s)\n", UNIT_NAME, on ? "ON" : "off", why);
}

void runPattern() {
  if (!alerting) return;
  unsigned long t = (millis() - patternStartAt) % (PATTERN_ON_MS + PATTERN_OFF_MS);
  ledcWrite(OUT_LEDC_CH, t < PATTERN_ON_MS ? PATTERN_DUTY : 0);
}

// Returns true once per press (falling edge, debounced). Button to GND.
bool buttonPressed() {
  static bool lastStable = HIGH;
  static bool lastRead = HIGH;
  static unsigned long changedAt = 0;
  bool r = digitalRead(BUTTON_PIN);
  if (r != lastRead) {
    lastRead = r;
    changedAt = millis();
  }
  if (millis() - changedAt > DEBOUNCE_MS && r != lastStable) {
    lastStable = r;
    return r == LOW;
  }
  return false;
}

void checkBattery() {
  static unsigned long lastCheck = 0;
  if (lastCheck != 0 && millis() - lastCheck < BATT_CHECK_MS) return;
  lastCheck = millis();
  float v = analogReadMilliVolts(BATT_PIN) * BATT_DIVIDER / 1000.0f;
  onUsb = v > BATT_USB_V;
  batteryLow = !onUsb && v < BATT_LOW_V;
  Serial.printf("power: %.2f V (%s)%s\n", v, onUsb ? "USB" : "battery", batteryLow ? " LOW" : "");
}

// Onboard NeoPixel: red while alerting, amber blink on low battery, dim
// green otherwise (listening).
void updateStatusPixel() {
  uint32_t c;
  if (alerting) {
    c = statusPixel.Color(80, 0, 0);
  } else if (batteryLow) {
    c = (millis() / 500) % 2 ? statusPixel.Color(40, 15, 0) : 0;
  } else {
    c = statusPixel.Color(0, 6, 0);
  }
  static uint32_t last = 0xFFFFFFFF;
  if (c != last) {
    statusPixel.setPixelColor(0, c);
    statusPixel.show();
    last = c;
  }
}

void setup() {
  // Hold the output low before anything else, so the MOSFET doesn't
  // flicker the load on at boot (also add a 10k gate pull-down).
  pinMode(OUTPUT_PIN, OUTPUT);
  digitalWrite(OUTPUT_PIN, LOW);
  ledcSetup(OUT_LEDC_CH, OUT_PWM_HZ, OUT_PWM_BITS);
  ledcAttachPin(OUTPUT_PIN, OUT_LEDC_CH);
  ledcWrite(OUT_LEDC_CH, 0);

  pinMode(BUTTON_PIN, INPUT_PULLUP);
  analogReadResolution(12);

#ifdef STATUS_PIXEL_POWER_PIN
  pinMode(STATUS_PIXEL_POWER_PIN, OUTPUT);
  digitalWrite(STATUS_PIXEL_POWER_PIN, HIGH);
#endif
  statusPixel.begin();
  statusPixel.setBrightness(255);

  Serial.begin(115200);
  delay(200);
  Serial.printf("Satellite: %s\n", UNIT_NAME);
  setupEspNow();
}

void loop() {
  if (hasPendingRemote) {
    hasPendingRemote = false;
    bool t = pendingRemoteTriggered;
    if (t) lastAlarmMsgAt = millis();
    setAlerting(t, "main unit");
  }

  if (alerting && lastAlarmMsgAt != 0 && millis() - lastAlarmMsgAt > LINK_TIMEOUT_MS) {
    setAlerting(false, "no message from main unit - link timeout");
  }

  if (buttonPressed()) {
    // Toggle: silences an active alarm everywhere, or starts a system-wide
    // test when idle. Same message the main unit sends (per the protocol doc).
    bool next = !alerting;
    broadcastAlarmState(next);
    if (next) lastAlarmMsgAt = millis();
    setAlerting(next, "button");
  }

  runPattern();
  checkBattery();
  updateStatusPixel();
}
