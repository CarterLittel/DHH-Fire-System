#include "AlarmLink.h"

#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>

namespace AlarmLink {
namespace {

// ESP-NOW link settings, from the protocol doc. Must match the main unit.
const int ESPNOW_WIFI_CHANNEL = 1;
// Symmetric: the main unit and every satellite send and receive this same type.
const uint8_t MSG_TYPE_ALARM_STATE = 1;
const uint8_t BROADCAST_ADDR[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
// Broadcasts aren't acknowledged, so while we're silenced but the main unit is
// still sending "on", keep re-sending "cleared" at this interval.
const uint32_t CLEARED_RESEND_MS = 1000;
// The main unit repeats triggered=1 every second while armed. If nothing arrives
// for this long, assume it lost power or crashed and go back to idle.
const uint32_t ALARM_TIMEOUT_MS = 3000;
const uint32_t BUTTON_DEBOUNCE_MS = 30;

typedef struct {
  uint8_t msgType;    // 1 = alarm state
  uint8_t triggered;  // 1 = alarm active, 0 = cleared
} AlarmStateMessage;

int buttonPin = -1;
bool isSilenced = false;
uint32_t lastClearedSend = 0;

// Written from the WiFi task's receive callback, read in update().
// millis() of the last triggered=1 message, or 0 if the alarm has been cleared.
volatile uint32_t lastAlarmMsgMs = 0;

void handleMessage(const uint8_t *data, int len) {
  if (len < (int)sizeof(AlarmStateMessage)) return;
  AlarmStateMessage msg;
  memcpy(&msg, data, sizeof(msg));
  if (msg.msgType != MSG_TYPE_ALARM_STATE) return;  // unknown type: ignore
  lastAlarmMsgMs = msg.triggered ? max(millis(), (unsigned long)1) : 0;
}

#if ESP_ARDUINO_VERSION_MAJOR >= 3
void onDataRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  handleMessage(data, len);
}
#else
void onDataRecv(const uint8_t *mac, const uint8_t *data, int len) { handleMessage(data, len); }
#endif

// Same message the main unit sends when its own button disarms the alarm. The main
// unit and any other satellites in range switch to match. ESP-NOW doesn't deliver
// a device's own broadcasts back to it, so this doesn't loop back into onDataRecv.
void sendAlarmCleared() {
  AlarmStateMessage msg = {MSG_TYPE_ALARM_STATE, 0};
  esp_err_t result = esp_now_send(BROADCAST_ADDR, (const uint8_t *)&msg, sizeof(msg));
  Serial.printf("ESP-NOW send cleared -> %s\n", result == ESP_OK ? "ok" : "FAILED");
}

// True on the press (not release) of a debounced active-low button.
bool buttonPressed() {
  static bool stable = HIGH, lastRaw = HIGH;
  static uint32_t lastChange = 0;
  bool raw = digitalRead(buttonPin);
  if (raw != lastRaw) {
    lastRaw = raw;
    lastChange = millis();
  }
  if (raw != stable && millis() - lastChange >= BUTTON_DEBOUNCE_MS) {
    stable = raw;
    return stable == LOW;
  }
  return false;
}

}  // namespace

void begin(int pin) {
  buttonPin = pin;
  if (buttonPin >= 0) pinMode(buttonPin, INPUT_PULLUP);

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  // No AP to follow, so force the channel; promiscuous mode is needed for the set to stick.
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(ESPNOW_WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(false);

  if (esp_now_init() != ESP_OK) {
    Serial.println("ESP-NOW init FAILED");
    return;
  }
  esp_now_register_recv_cb(onDataRecv);

  // Sending (even to the broadcast address) needs a registered peer.
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, BROADCAST_ADDR, 6);
  peer.channel = ESPNOW_WIFI_CHANNEL;
  peer.ifidx = WIFI_IF_STA;
  peer.encrypt = false;
  if (esp_now_add_peer(&peer) != ESP_OK) Serial.println("ESP-NOW add broadcast peer FAILED");
  Serial.printf("ESP-NOW listening on channel %d, MAC %s\n", ESPNOW_WIFI_CHANNEL,
                WiFi.macAddress().c_str());
}

// The button broadcasts "cleared", which turns off the main unit and every other
// satellite in range. The main unit might be out of range or miss it, though, and
// it keeps re-sending "on" every second while armed, so the button also silences
// this unit locally until the alarm ends - a "cleared" message arrives or the
// repeats stop for ALARM_TIMEOUT_MS. The next alarm then works normally.
static bool alarmHeard(uint32_t now, uint32_t lastMsg) {
  return lastMsg != 0 && now - lastMsg < ALARM_TIMEOUT_MS;
}

bool update() {
  uint32_t lastMsg = lastAlarmMsgMs;  // read before millis() so now - lastMsg can't wrap
  uint32_t now = millis();
  bool heard = alarmHeard(now, lastMsg);

  if (!heard) isSilenced = false;
  if (buttonPin >= 0 && buttonPressed() && heard) {
    isSilenced = true;
    sendAlarmCleared();
    lastClearedSend = now;
  } else if (isSilenced && now - lastClearedSend >= CLEARED_RESEND_MS) {
    sendAlarmCleared();  // main unit is still sending "on", so it missed the last one
    lastClearedSend = now;
  }
  return heard && !isSilenced;
}

void silence() {
  uint32_t lastMsg = lastAlarmMsgMs;
  uint32_t now = millis();
  if (!alarmHeard(now, lastMsg) || isSilenced) return;
  isSilenced = true;
  sendAlarmCleared();
  lastClearedSend = now;
}

bool silenced() { return isSilenced; }

}  // namespace AlarmLink
