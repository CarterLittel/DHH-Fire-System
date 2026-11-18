// Phone / Apple Watch notifier: an Adafruit QT Py ESP32-S3 wired to the DHH main
// unit. The main unit holds its NOTIFY pin (GPIO 4) HIGH while the alarm is active;
// this board stays connected to a phone's hotspot (or any 2.4 GHz WiFi) and sends a
// push notification through Pushover and/or ntfy when the alarm starts and ends.
//
// It doesn't use ESP-NOW: joining WiFi puts the radio on the hotspot's channel, so
// the wire from the main unit carries the alarm instead. The main unit stays on the
// ESP-NOW channel for the satellites.
//
// Wiring (see docs/notifier.md):
//   Main unit GPIO 4 -> QT Py A0 (GPIO 18)
//   Main unit GND    -> QT Py GND
//
// Settings: copy secrets.example.h to secrets.h and fill it in.
//
// Onboard NeoPixel: blue = connecting to WiFi, dim green = connected and ready,
// flashing red = alarm, yellow = the last notification failed to send.
// BOOT button: send a test notification.
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "Copy src/notifier/secrets.example.h to src/notifier/secrets.h and fill it in"
#endif

#if !USE_PUSHOVER && !USE_NTFY
#error "Set USE_PUSHOVER and/or USE_NTFY to 1 in secrets.h"
#endif

const int ALARM_IN_PIN = A0;        // GPIO 18, from the main unit's NOTIFY pin
const int TEST_BUTTON_PIN = 0;      // onboard BOOT button
const uint32_t INPUT_DEBOUNCE_MS = 200;  // alarm line must hold steady this long

// ntfy has no "repeat until acknowledged" like Pushover's emergency priority, so
// re-send the alert this often while the alarm stays active. 0 = never.
const uint32_t NTFY_REMINDER_MS = 60000;
const uint32_t RETRY_MS = 5000;         // retry a failed send this often
const uint32_t KEEPALIVE_MS = 60000;    // a little traffic so the iPhone keeps its hotspot on
const uint32_t FLASH_PERIOD_MS = 250;

const char *ALERT_TITLE = "FIRE ALARM";
const char *ALERT_MESSAGE = "The DHH fire alarm is going off.";
const char *CLEAR_TITLE = "Alarm cleared";
const char *CLEAR_MESSAGE = "The DHH fire alarm has stopped.";

// ---- NeoPixel ----

void setPixel(uint8_t r, uint8_t g, uint8_t b) {
  static int32_t last = -1;
  int32_t color = (r << 16) | (g << 8) | b;
  if (color == last) return;
  last = color;
  neopixelWrite(PIN_NEOPIXEL, r, g, b);
}

// ---- HTTP ----

// Prototype shortcut: HTTPS without checking the server's certificate. The message
// is still encrypted, but a network that impersonates the server could read it.
// For a product, pin the services' root certificates with setCACert().
int httpPost(const String &url, const String &body, const char *contentType,
             const char *headerNames[] = nullptr, const char *headerValues[] = nullptr,
             int headerCount = 0, String *response = nullptr) {
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(10000);
  if (!http.begin(client, url)) return -1;
  http.addHeader("Content-Type", contentType);
  for (int i = 0; i < headerCount; i++) http.addHeader(headerNames[i], headerValues[i]);
  int code = http.POST(body);
  if (response && code > 0) *response = http.getString();
  http.end();
  return code;
}

String urlEncode(const char *s) {
  String out;
  for (; *s; s++) {
    char c = *s;
    if (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += c;
    } else {
      char buf[4];
      snprintf(buf, sizeof(buf), "%%%02X", (unsigned char)c);
      out += buf;
    }
  }
  return out;
}

// ---- Pushover ----

#if USE_PUSHOVER
String pushoverReceipt;  // receipt of the active emergency alert, so it can be cancelled

// emergency = priority 2: repeats every `retry` seconds until acknowledged in the app
// (or `expire` seconds pass), and can come through silent mode as an iOS Critical
// Alert if that's allowed in the Pushover app's settings.
bool sendPushover(const char *title, const char *message, bool emergency) {
  String body = "token=" + urlEncode(PUSHOVER_APP_TOKEN) + "&user=" + urlEncode(PUSHOVER_USER_KEY) +
                "&title=" + urlEncode(title) + "&message=" + urlEncode(message);
  if (emergency) body += "&priority=2&retry=30&expire=3600&sound=siren";
  String response;
  int code = httpPost("https://api.pushover.net/1/messages.json", body,
                      "application/x-www-form-urlencoded", nullptr, nullptr, 0, &response);
  Serial.printf("Pushover -> HTTP %d\n", code);
  if (code != 200) {
    Serial.println(response);
    return false;
  }
  if (emergency) {
    // Response is JSON like {"status":1,"receipt":"abc123",...}; no JSON library needed.
    int i = response.indexOf("\"receipt\":\"");
    pushoverReceipt = i >= 0 ? response.substring(i + 11, response.indexOf('"', i + 11)) : "";
  }
  return true;
}

// Stops an emergency alert from repeating once the alarm has ended.
void cancelPushoverEmergency() {
  if (pushoverReceipt.isEmpty()) return;
  int code = httpPost("https://api.pushover.net/1/receipts/" + pushoverReceipt + "/cancel.json",
                      "token=" + urlEncode(PUSHOVER_APP_TOKEN), "application/x-www-form-urlencoded");
  Serial.printf("Pushover cancel repeats -> HTTP %d\n", code);
  if (code == 200) pushoverReceipt = "";
}
#endif

// ---- ntfy ----

#if USE_NTFY
// urgent = ntfy priority 5 (max): long vibration bursts and a pop-over on the phone.
bool sendNtfy(const char *title, const char *message, bool urgent) {
  const char *names[] = {"Title", "Priority", "Tags"};
  const char *values[] = {title, urgent ? "urgent" : "default", urgent ? "rotating_light,fire" : "white_check_mark"};
  int code = httpPost(String(NTFY_SERVER) + "/" + NTFY_TOPIC, message, "text/plain", names, values, 3);
  Serial.printf("ntfy -> HTTP %d\n", code);
  return code == 200;
}
#endif

// Sends through every enabled service. True only if all of them succeeded.
bool notify(const char *title, const char *message, bool urgent) {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("notify: WiFi not connected");
    return false;
  }
  bool ok = true;
#if USE_PUSHOVER
  ok &= sendPushover(title, message, urgent);
#endif
#if USE_NTFY
  ok &= sendNtfy(title, message, urgent);
#endif
  return ok;
}

// ---- Main ----

enum Pending { NONE, SEND_ALERT, SEND_CLEAR };
Pending pending = NONE;
uint32_t lastAttemptMs = 0;
bool lastSendFailed = false;

bool alarmActive = false;  // debounced state of the alarm line

void updateAlarmInput(uint32_t now) {
  static bool lastRaw = false;
  static uint32_t lastChange = 0;
  bool raw = digitalRead(ALARM_IN_PIN) == HIGH;
  if (raw != lastRaw) {
    lastRaw = raw;
    lastChange = now;
  }
  if (raw != alarmActive && now - lastChange >= INPUT_DEBOUNCE_MS) {
    alarmActive = raw;
    Serial.printf("alarm line -> %s\n", alarmActive ? "ACTIVE" : "clear");
    pending = alarmActive ? SEND_ALERT : SEND_CLEAR;
    lastAttemptMs = now - RETRY_MS;  // send right away
  }
}

void updateWifi(uint32_t now) {
  static wl_status_t lastStatus = WL_IDLE_STATUS;
  wl_status_t status = WiFi.status();
  if (status != lastStatus) {
    lastStatus = status;
    if (status == WL_CONNECTED) {
      Serial.printf("WiFi connected to \"%s\", IP %s, channel %d\n", WIFI_SSID,
                    WiFi.localIP().toString().c_str(), WiFi.channel());
    } else {
      Serial.printf("WiFi status %d (not connected)\n", status);
    }
  }
  // The core retries on its own (setAutoReconnect), but an iPhone hotspot that turned
  // itself off may need a fresh connection attempt once it's back.
  static uint32_t lastKick = 0;
  if (status != WL_CONNECTED && now - lastKick >= 15000) {
    lastKick = now;
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }
  // Keepalive: a DNS lookup now and then, so the hotspot sees an active client.
  static uint32_t lastKeepalive = 0;
  if (status == WL_CONNECTED && now - lastKeepalive >= KEEPALIVE_MS) {
    lastKeepalive = now;
    IPAddress ip;
    WiFi.hostByName("api.pushover.net", ip);
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(ALARM_IN_PIN, INPUT_PULLDOWN);  // unplugged wire = no alarm
  pinMode(TEST_BUTTON_PIN, INPUT_PULLUP);

  pinMode(NEOPIXEL_POWER, OUTPUT);
  digitalWrite(NEOPIXEL_POWER, HIGH);
  setPixel(0, 0, 40);

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.printf("notifier ready; connecting to \"%s\"\n", WIFI_SSID);
}

void loop() {
  uint32_t now = millis();
  updateWifi(now);
  updateAlarmInput(now);

  // Send (and keep retrying) whatever the latest state change needs.
  if (pending != NONE && now - lastAttemptMs >= RETRY_MS) {
    lastAttemptMs = now;
    bool ok;
    if (pending == SEND_ALERT) {
      ok = notify(ALERT_TITLE, ALERT_MESSAGE, true);
    } else {
#if USE_PUSHOVER
      cancelPushoverEmergency();
#endif
      ok = notify(CLEAR_TITLE, CLEAR_MESSAGE, false);
    }
    lastSendFailed = !ok;
    if (ok) pending = NONE;
  }

#if USE_NTFY
  // Reminders while the alarm stays on (Pushover repeats on its own).
  static uint32_t lastReminder = 0;
  if (alarmActive && pending == NONE && NTFY_REMINDER_MS > 0 && now - lastReminder >= NTFY_REMINDER_MS) {
    if (lastReminder != 0) sendNtfy(ALERT_TITLE, "Still going off.", true);
    lastReminder = now;
  }
  if (!alarmActive) lastReminder = 0;
#endif

  // BOOT button: test notification (normal priority, doesn't repeat).
  static bool lastButton = HIGH;
  bool button = digitalRead(TEST_BUTTON_PIN);
  if (button == LOW && lastButton == HIGH) {
    Serial.println("test button");
    lastSendFailed = !notify("DHH notifier test", "Test notification from the DHH fire alarm notifier.", false);
  }
  lastButton = button;

  if (alarmActive) {
    setPixel((now / FLASH_PERIOD_MS) % 2 == 0 ? 40 : 0, 0, 0);
  } else if (WiFi.status() != WL_CONNECTED) {
    setPixel(0, 0, 40);
  } else if (lastSendFailed) {
    setPixel(30, 20, 0);
  } else {
    setPixel(0, 20, 0);
  }
  delay(10);
}
