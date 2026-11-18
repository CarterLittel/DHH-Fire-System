# Phone notifier

Sends a push notification to your phone, and from there to your Apple Watch, when
the DHH main unit's alarm goes off, and another when it stops.

- **Board:** an Adafruit QT Py ESP32-S3 (no PSRAM), wired to the main unit
- **Firmware:** [`src/notifier/main.cpp`](../src/notifier/main.cpp), env `notifier`
- **Main unit change:** `NOTIFY_PIN` (GPIO 4) in the main unit's `src/main.cpp`
- **Services:** [Pushover](https://pushover.net), [ntfy](https://ntfy.sh), or both

## How it works

```
main unit ──ESP-NOW, channel 1──▶ satellites (bed shaker, shower, ...)
    │
  GPIO 4 (HIGH while the alarm is active)
    │
    ▼
notifier QT Py ──WiFi──▶ phone hotspot ──cellular──▶ Pushover / ntfy ──▶ phone + watch
```

**Why a wire and not ESP-NOW?** An ESP32 has one radio, and it can only be on one
channel at a time. Joining WiFi puts the radio on the hotspot's channel, and an
iPhone picks that channel itself. ESP-NOW needs every unit on channel 1. With the
wire, the main unit stays on channel 1 for the satellites, and the notifier stays
connected to the hotspot.

## Wiring

| Main unit (ESP32-S3 DevKitC-1) | Notifier QT Py ESP32-S3 |
| --- | --- |
| GPIO 4 | A0 (GPIO 18) |
| GND | GND |

- **Logic level:** both boards use 3.3 V logic, so no resistor or level shifter
  is needed.
- **Unplugged wire:** A0 has a pull-down, so a disconnected wire reads as "no
  alarm".
- **Power:** use the QT Py's own USB, or the main unit's 5V pin into the QT Py's
  5V pin. Don't do both at once: unplug the 5V wire before connecting the QT Py's
  USB to a computer.

## Setup

1. **Pick a service and install its app:**
   - **Pushover:** about $5 one-time. Create an account and an "application",
     then note your **user key** and the **app token**. In the Pushover app,
     allow **Critical Alerts** so fire alerts come through silent mode and Focus.
   - **ntfy:** free, with no account. Install the app and subscribe to a long,
     random topic name. Anyone who knows the topic can read and send to it.
2. **Fill in your settings:** copy `src/notifier/secrets.example.h` to
   `src/notifier/secrets.h`. Add your hotspot's name and password, set
   `USE_PUSHOVER` and/or `USE_NTFY` to 1, and fill in that service's keys or
   topic. `secrets.h` is in `.gitignore`, so it never goes to GitHub.
3. **Set up the iPhone hotspot:** turn on **Settings → Personal Hotspot → Allow
   Others to Join** and **Maximize Compatibility**. The ESP32 can't connect to
   5 GHz.
4. **Upload:** `pio run -e notifier -t upload`. It shares a port pattern with
   `env:shower`, so plug in only one S3 at a time.
5. **Test it:** open `pio device monitor -e notifier`. Once it prints `WiFi
   connected`, press the QT Py's **BOOT** button. A test notification should
   arrive on your phone and watch.

## Notifications

| When | Pushover | ntfy |
| --- | --- | --- |
| Alarm starts | "FIRE ALARM", emergency priority: siren sound, repeats every 30 s until you acknowledge it (up to 1 h) | "FIRE ALARM", urgent priority, repeated every 60 s while the alarm is on |
| Alarm stops | Stops the emergency repeats, then sends "Alarm cleared" | "Alarm cleared" |
| BOOT pressed | Test message, normal priority | Test message, normal priority |

A failed send, for example while the hotspot is down, is retried every 5 s until
it goes through. If the alarm starts and stops before WiFi is back, only the
latest state is sent.

## Onboard LED

| LED | Meaning |
| --- | --- |
| Blue | Connecting to WiFi |
| Dim green | Connected and ready |
| Flashing red | Alarm active |
| Yellow | The last notification failed to send |

## Limits

- **The alerts follow your phone.** They only work while your phone, and its
  hotspot, is in WiFi range of the notifier. They don't reach you, or anyone
  else, while you're out with the phone, and they stop if the phone's battery
  dies.
- **iPhones turn the hotspot off when nothing is connected.** The notifier stays
  connected and does a DNS lookup every 60 s to keep it alive, and it reconnects
  every 15 s if the hotspot drops. Test it overnight before relying on it.
- **Certificates aren't checked.** The HTTPS connection is still encrypted, but
  the server's certificate isn't verified (`setInsecure()`). That's fine for a
  prototype; a product should pin the services' root certificates.
- **Other WiFi works too:** home WiFi is fine. Locked-down campus WiFi with a
  login page won't work, but the phone hotspot gets around that.

## Troubleshooting

| Problem | Check |
| --- | --- |
| Build error "Copy src/notifier/secrets.example.h…" | Create `secrets.h` (setup step 2) |
| LED stays blue | Wrong hotspot name or password, Maximize Compatibility off, or the hotspot turned itself off (open Settings → Personal Hotspot) |
| LED yellow after a test | The serial monitor shows the HTTP code: 400 or 401 for Pushover means a wrong key or token; for ntfy, check the topic |
| Alarm goes off but no notification | The serial monitor should print `alarm line -> ACTIVE`. If it doesn't, check the GPIO 4 → A0 wire and the shared GND, and that the main unit has the `NOTIFY_PIN` firmware |
