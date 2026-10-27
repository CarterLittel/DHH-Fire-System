# ESP-NOW alarm protocol

How the main unit (ESP32-S3, `src/main.cpp`) tells satellite units (e.g. a
bed shaker) to turn on. The main unit only sends; it doesn't expect or read
anything back. This doc is the contract for anyone writing a receiver
(the Feather's firmware, written separately) - keep it in sync with
`src/main.cpp` if the sending side changes.

**This is a direct broadcast, not a multi-hop mesh.** A satellite only
hears the main unit if it's in direct radio range on the same channel -
nothing relays or forwards messages on to satellites further away. That's
fine for the current scope (one main unit, nearby satellites). Real
multi-hop relaying - each node forwarding what it hears, with a sequence
number or TTL so messages don't loop forever - is a real feature to add
later if satellites end up spread out enough to need it, not something
either end does today.

## Link setup

- **No router/AP.** Both ends call `WiFi.mode(WIFI_STA)` and stay
  disconnected from any access point - just enough for the WiFi radio to be
  up, which ESP-NOW needs.
- **Fixed channel 1.** The main unit force-sets this with
  `esp_wifi_set_channel()` (the usual trick to pick a channel without an AP
  connection). The receiver needs to set the same channel the same way, or
  it won't see the packets. If this is later changed to follow a real
  router's channel, this doc and both ends' code need to move together.
- **Broadcast, not paired.** Sent to `FF:FF:FF:FF:FF:FF`, unencrypted. Any
  device listening on channel 1 with ESP-NOW initialized will receive it -
  no MAC-address pairing needed on either side.

## Message format

A 2-byte struct, sent as raw bytes via `esp_now_send()`:

```c
typedef struct {
  uint8_t msgType;   // 1 = alarm state (see below)
  uint8_t triggered; // 1 = alarm active, 0 = cleared
} AlarmStateMessage;
```

Both fields are `uint8_t` on purpose - plain single bytes, so there's no
struct padding or endianness mismatch to worry about between the ESP32-S3
and the Feather (or any other receiver), even though neither side can see
the other's exact compiler/struct layout. The receiver just needs to read
the first byte it gets as `msgType` and the second as `triggered`:

| Byte 0 (`msgType`) | Byte 1 (`triggered`) | Meaning |
| --- | --- | --- |
| `1` | `1` | Alarm is active - turn the shaker/alert on |
| `1` | `0` | Alarm cleared - turn it off |

`msgType` is there so other message types can be added later (per the
README's roadmap - satellite lights, etc.) without breaking old receivers:
a receiver should check `msgType == 1` before reading `triggered`, and
ignore (not crash on) any `msgType` it doesn't recognize.

## When it's sent

- **Immediately** on every transition of the alarm state (armed <-> not
  armed).
- **Repeated every 1 second while armed**, so a single dropped packet
  doesn't leave a satellite stuck in the triggered state. There is no
  periodic repeat while disarmed - a missed "turn off" is far less of a
  safety problem than a missed "turn on", so it isn't worth the extra
  radio traffic during normal standby.

A receiver should treat **any** `triggered=1` message as "make sure the
alert is on" (not just a one-shot trigger), and may want its own timeout
(e.g. auto-off if nothing arrives for N seconds) as a safety fallback in
case the main unit loses power or crashes while a satellite is left on -
that fallback lives entirely in the receiver's own firmware.

## Minimal receiver sketch (Arduino/ESP32)

```cpp
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>

#define ESPNOW_WIFI_CHANNEL 1

typedef struct {
  uint8_t msgType;
  uint8_t triggered;
} AlarmStateMessage;

void onDataRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if (len < (int)sizeof(AlarmStateMessage)) return;
  AlarmStateMessage msg;
  memcpy(&msg, data, sizeof(msg));
  if (msg.msgType != 1) return; // unknown message type - ignore, don't crash

  // msg.triggered: 1 = turn the motor on, 0 = turn it off
}

void setup() {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(ESPNOW_WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(false);

  esp_now_init();
  esp_now_register_recv_cb(onDataRecv);
}

void loop() {
  // your own safety-timeout logic, motor driver code, etc.
}
```

(The exact `esp_now_register_recv_cb` callback signature has changed across
arduino-esp32 core versions - check whichever version the Feather project
ends up pinned to and adjust if the compiler complains.)

## Verifying the main unit is actually sending

The main unit prints `ESP-NOW send -> ok` or `ESP-NOW send -> FAILED` on
serial every time it sends (every state change, and every 1s while armed).
"ok" only means the radio sent the packet - not that anything received it,
since it's a broadcast with no acknowledgment. Confirm actual delivery by
checking the receiver's own logs/behavior once that side exists.
