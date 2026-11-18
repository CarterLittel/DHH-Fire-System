// Copy this file to secrets.h (same folder) and fill it in. secrets.h is in
// .gitignore so your WiFi password and push keys never reach GitHub.
#pragma once

// Your phone's Personal Hotspot (or any 2.4 GHz WiFi). On iPhone, turn on
// Settings > Personal Hotspot > Maximize Compatibility: the ESP32 can't use 5 GHz.
#define WIFI_SSID "Your iPhone"
#define WIFI_PASSWORD "hotspot-password"

// Enable one or both services by setting it to 1.

// Pushover (https://pushover.net): create an application to get the app token;
// your user key is on the Pushover dashboard.
#define USE_PUSHOVER 0
#define PUSHOVER_APP_TOKEN "your-pushover-app-token"
#define PUSHOVER_USER_KEY "your-pushover-user-key"

// ntfy (https://ntfy.sh): install the app and subscribe to this topic. Anyone who
// knows the topic can read and send to it, so make it long and random.
#define USE_NTFY 0
#define NTFY_SERVER "https://ntfy.sh"
#define NTFY_TOPIC "dhh-fire-change-me-to-something-random"
