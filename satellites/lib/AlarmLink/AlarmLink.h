// ESP-NOW alarm link shared by every satellite unit (motor, light, ...).
// Protocol: docs/esp-now-protocol.md.
//
// Listens for the main unit's alarm-state broadcasts and handles the satellite's
// off button: a press during an alarm silences this unit and broadcasts "cleared"
// so the main unit and every other satellite turn off too.
#pragma once
#include <Arduino.h>

namespace AlarmLink {

// Starts WiFi/ESP-NOW on the protocol's channel and sets up the off button
// (active LOW, wired to GND, internal pull-up). Call once from setup().
// Pass -1 to handle the button yourself and call silence() instead.
void begin(int buttonPin);

// Call every loop(). Returns true while this unit should be alerting:
// the alarm is active and the off button hasn't silenced it.
bool update();

// True while the off button has silenced this unit during an alarm.
bool silenced();

// Same as pressing the off button: if an alarm is active, silences this unit and
// broadcasts "cleared". For units that read their own button (begin(-1)).
void silence();

}  // namespace AlarmLink
