# ESP-NOW alarm protocol

How the main unit (ESP32-S3, `src/main.cpp`) and satellite units (e.g. a
bed shaker) tell each other to turn on or off. It's symmetric: **either
side's on/off button should bring the other back in sync** - the main unit
both broadcasts its own state changes and listens for the same message
from satellites, updating its own state to match whatever it receives.
This doc is the contract for anyone writing a satellite (reference
firmware for the QT Py ESP32-S3 and the Feather V2 is in
[satellite/](../satellite/)) - keep it in sync with `src/main.cpp` if
either side changes.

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
  armed) - on either end.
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

## It's symmetric - satellites send too

The main unit now also calls `esp_now_register_recv_cb()` and updates its
own alarm state to match whatever `triggered` value it receives (see
`onEspNowRecv()` / the `hasPendingRemoteUpdate` handling in `src/main.cpp`).
So: if a satellite has its own on/off button, pressing it should broadcast
the exact same `AlarmStateMessage` (same struct, same broadcast address,
same channel) that the main unit sends - not a different message type.
That's the only way for a satellite's button to bring the main unit (and
any other satellite) back in sync.

One subtlety if a satellite also receives: ESP-NOW's receive callback runs
on a separate task, not whatever task drives motors/LEDs in `loop()`/
`setup()`. Don't do anything on a shared peripheral (an LED strip, certain
motor driver libraries) directly inside the callback - record what
arrived in a flag/variable instead, and act on it from the main loop.
This is exactly why the main unit's own callback only sets
`hasPendingRemoteUpdate` / `pendingRemoteLatched` and leaves the actual
NeoPixel work to `loop()`. A plain `digitalWrite()` to a transistor or
relay is simple enough that calling it straight from the callback is
probably fine either way, but when in doubt, flag-and-handle-in-loop is
the safer default.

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

void onDataRecv(const uint8_t *mac, const uint8_t *data, int len) {
  if (len < (int)sizeof(AlarmStateMessage)) return;
  AlarmStateMessage msg;
  memcpy(&msg, data, sizeof(msg));
  if (msg.msgType != 1) return; // unknown message type - ignore, don't crash

  // msg.triggered: 1 = turn the motor on, 0 = turn it off - just record it
  // in a flag/variable here; do the actual motor/LED work from loop() (see
  // the task-safety note above).
}

// If your button is wired with INPUT_PULLUP, pressing it reads LOW - adapt
// if wired differently. Broadcasting the SAME message type when your own
// button is pressed is what makes this symmetric with the main unit.
void sendAlarmState(bool triggered) {
  AlarmStateMessage msg = {1, (uint8_t)(triggered ? 1 : 0)};
  uint8_t broadcastAddress[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  esp_now_send(broadcastAddress, (uint8_t *)&msg, sizeof(msg));
}

void setup() {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(ESPNOW_WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(false);

  esp_now_init();
  esp_now_register_recv_cb(onDataRecv);

  // Needed even for sending, not just receiving.
  esp_now_peer_info_t peer = {};
  uint8_t broadcastAddress[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  memcpy(peer.peer_addr, broadcastAddress, 6);
  peer.channel = ESPNOW_WIFI_CHANNEL;
  peer.encrypt = false;
  esp_now_add_peer(&peer);
}

void loop() {
  // your button-reading, your own safety-timeout logic, motor driver code,
  // etc. - call sendAlarmState(true)/(false) when your own button changes
  // the local state, same as the main unit does.
}
```

The `onDataRecv(const uint8_t *mac, const uint8_t *data, int len)` signature
above is confirmed correct for the main unit's pinned platform
(`platform = espressif32@7.0.1` in its `platformio.ini`, which resolves to
`framework-arduinoespressif32 @ 3.20017.241212`). The exact signature has
changed across arduino-esp32 core versions though - if the Feather project
ends up on a different one and the compiler complains about `onDataRecv`,
it likely wants the newer `(const esp_now_recv_info_t *info, const
uint8_t *data, int len)` form instead.

## Verifying the main unit is actually sending

The main unit prints `ESP-NOW send -> ok` or `ESP-NOW send -> FAILED` on
serial every time it sends (every state change, and every 1s while armed).
"ok" only means the radio sent the packet - not that anything received it,
since it's a broadcast with no acknowledgment. Confirm actual delivery by
checking the receiver's own logs/behavior once that side exists.
