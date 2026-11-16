# DHH Fire System

An outlet-mounted, nightlight-style device that **listens for smoke and CO alarm
sirens and turns them into light and vibration** for people who are deaf or hard
of hearing. It is aimed at people who rely on hearing aids or cochlear implants
to hear at all, and who take those devices off to sleep or shower, which is
exactly when an alarm is most likely to be missed.

> Status: early prototype. The firmware in `src/` is a clap-triggered test rig
> used to develop the sound-detection pipeline. See [NOTES.md](NOTES.md) for the
> current hardware, wiring and tuning notes.

## The problem

- Standard alarms rely on sound. Once hearing aids or implants come off, a
  smoke alarm can go unheard, and interviewees report sirens alone did not wake
  them.
- Accessible alarm setups (strobes, bed shakers) are usually hard-wired into a
  building's fire system. Students and renters often can't add them, and they
  only exist in certain dorms or rooms. One interviewee had to fight their
  college to live in the one accessible dorm; another's dorm strobe was
  abandoned once its batteries died.
- Existing consumer products tend to look like medical devices or 1970s alarm
  clocks, and bed shakers fall off the bed.

## Who it's for

Deaf **college students, renters and travelers**: people who can't wire into a
building's alarm system and need something that works in a dorm, an apartment,
a hotel or an Airbnb with no special wiring. It must work on campuses.

## Requirements

What the product must achieve:

- **Portable** enough to travel. Airline battery limits mainly affect our own
  bed shaker (a separate add-on product); the sensor unit only needs a small
  backup battery to keep alerting for a short while if power is cut.
- **No wiring to the smoke or CO alarm.** It hears the alarm acoustically.
- **Triggers remote devices** such as a bed shaker, extra light units in other
  rooms, and eventually lamps on smart outlets and wearables.
- **Doesn't look like a medical device** or an old alarm clock; it should pass
  as a sleek nightlight.
- **Reasonably priced** (target still flexible).
- **Keeps working even if the company doesn't exist.** Device-to-device
  alerting must never depend on our servers or accounts.
- **Ordinary product listing only** (UL / normal consumer electronics), not a
  medical or fire-safety-code device. We will still follow UL 1971 limits
  (e.g. strobe flash rates), but won't pursue UL 1971 certification unless it
  becomes required or is very easy.

Constraints: marketed toward young people and toward colleges.

Specifications (measurable targets) are still to be written.

## System design (current plan)

```
  smoke / CO siren ──sound──▶  MAIN UNIT (outlet)  ──ESP-NOW mesh──▶  bed shaker
                               mic + FFT detector                  ──▶  satellite light (e.g. bathroom)
                               light patterns        ──Bluetooth──▶  phone app ─▶ watch / 3rd-party shakers
                                                     ──home Wi-Fi─▶  remote contacts (optional)
```

- **Main unit:** plugs into an outlet, listens with a microphone, runs an FFT
  detector, and flashes its light. Target chip is an ESP32-S3 (dev board:
  ESP32-S3 DevKitC-1 N16R8, 16 MB flash, 8 MB PSRAM).
- **Bed shaker and satellite units:** linked to the main unit over an ESP-NOW
  mesh, so one alarm reaches the bedroom, the bathroom, and so on. Our own bed
  shaker is a separate add-on product; the system should also work with bed
  shakers already on the market.
- **Backup battery:** a small battery in the main unit keeps it alerting briefly
  if a fire cuts the power.
- **One chip does it all:** detection, the ESP-NOW mesh, Bluetooth, and joining
  the user's home Wi-Fi run together on a single ESP32-S3. The device never runs
  its own Wi-Fi hotspot, so a phone never has to leave its home network. ESP-NOW
  follows the router's channel.
- **Companion app (secondary to the hardware):** phone alerts, and bridging to
  wearables like Apple Watch and to third-party bed shakers.
- **Distinct light patterns** for emergencies (fire/CO) versus non-emergencies.

### Works without us

- Pairing is a button press over Bluetooth. No accounts.
- Units find and trigger each other directly; no cloud involved.
- Phone alerts go over Bluetooth first, with home Wi-Fi as an optional path.
- **Open requirement:** alerts to people elsewhere (for example, a parent of a
  deaf child home alone) must also work without our servers, using something
  standard such as email or a user-chosen open push service. Not yet decided.
- Known gap: locked-down campus Wi-Fi can block remote alerts. The device itself
  (detection, lights, shaker, phone over Bluetooth) must work on campus; remote
  notifications there are lower priority. A cellular module is a possible,
  non-preferred future option.

## Detection

Alarm sounds are recognized with a hand-tuned FFT heuristic on the ESP32-S3
(energy, spectral flatness, onset), not a trained model. Doorbells are being
used as the proof of concept for detection and noise rejection. Doorbell
alerts are planned as a secondary feature later. There is no smart-doorbell
(e.g. Ring) integration.

The detector will recognize both common smoke-alarm sounds: the
traditional ~3.1 kHz T3 chirp and the 520 Hz low-frequency sounder that NFPA 72
now requires in sleeping areas.

## Standards and research notes

- **UL 1971** (signaling devices for the hearing impaired) sets strobe
  intensity, distribution and flash-rate rules, including flash limits to avoid
  triggering seizures.
- **NFPA 72** is the US fire alarm code; it adopts UL 1971 strobe rules and
  covers tactile alerts (bed shakers). It moved sleeping areas to 520 Hz
  low-frequency sounders because 3.1 kHz chirps failed to wake many sleepers.
- **ADA 702 / 215** govern where visual alarms go in public and residential
  buildings.
- Most people with hearing loss lose high frequencies before low ones.
- Leading incumbent (Bellman) reads as an elderly/medical product.

### What users told us

- Vibration works better than sound or light alone; a siren didn't wake one
  interviewee, a bed shaker did. Shakers must stay put, since one user's kept
  falling off the bed.
- Lights need good placement; a flashing light behind a corner didn't help.
- People already stack alerts (wristband, lamp, phone flash) when it matters,
  and carry their own shaker or band when traveling.
- Tornado alarms didn't trigger a dorm's accessible system.
- Other worries raised: doorbells, intruders, and knowing when a shared bathroom
  is occupied.
- Interest in smart outlets that switch on lamps when an alarm sounds.

## Roadmap

1. Sound detection (in progress: clap/doorbell FFT prototype)
2. Patent check
3. Microphone and main-unit parts
4. Bed shaker
5. Mesh link between units
6. Alert light patterns
7. Enclosure
8. Companion app MVP
9. Third-party bridging (wearables, other shakers)
10. Certification

## Repository layout

| Path | What it is |
| --- | --- |
| `src/main.cpp` | Prototype firmware: FFT sound detector, LEDs, buzzer |
| `src/words.h` | Generated PCM sample for the buzzer's spoken "fire" |
| `tools/make_words.py` | Generates `words.h` (macOS `say` + `afconvert`) |
| `NOTES.md` | Hardware, wiring, detector tuning and open items |
| `satellites/` | Remote units (shower light, alarm clock bed shaker, motor and light units): firmware and docs. See [satellites/README.md](satellites/README.md) |
| `platformio.ini` | PlatformIO build config |

## Building

PlatformIO with the Arduino framework, board `esp32-s3-devkitc-1`:

```sh
pio run -t upload
pio device monitor   # 115200 baud; prints live detector features for tuning
```
