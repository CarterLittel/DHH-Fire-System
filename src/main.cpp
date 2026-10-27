#include <Arduino.h>
#include <arduinoFFT.h>
#include <Adafruit_NeoPixel.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include "words.h"

#define LED_PIN 7
#define POT_PIN 6 // ADC1_CH5
#define BUTTON_PIN 5 // button to GND, uses internal pull-up
// GPIO4 is free - it used to carry a plain "armed" LED, now folded into the
// status NeoPixel below.
// Strapping pin (sets the boot mode) - works fine as an output, but keep it
// in mind if boot problems ever show up (see docs/preamp-and-clap-capture.md).
#define BUZZER_PIN 3 // passive buzzer module I/O pin, driven by LEDC PWM
// Mic signal now comes through the TL072 preamp, not the HW-485 breakout's
// AOUT pin directly - see docs/preamp-and-clap-capture.md for the bias/clamp
// circuit between the preamp and this pin.
#define MIC_PIN 8 // ADC1_CH7

// The S3 has no DAC, so the spoken words are played as PWM: a fixed fast carrier
// whose duty cycle follows the waveform, updated at WORD_SAMPLE_RATE by a timer.
#define BUZZER_LEDC_CH 0
#define BUZZER_PWM_HZ  78125 // 80 MHz / 2^10, well above hearing at 8-bit depth
#define BUZZER_PWM_BITS 8

#define DEBOUNCE_MS 30

#define BLINK_MIN_MS   50   // pot fully one way
#define BLINK_MAX_MS 1000   // pot fully the other way
#define POT_SMOOTHING 0.1f  // one-pole filter, lower = smoother

// --- Clap detector -----------------------------------------------------
// Samples the mic's raw analog signal and runs an FFT on each window, rather
// than trusting a built-in threshold comparator. A clap is a short, broadband,
// sudden burst of energy - quite different from a sustained tone or a hum -
// so three features tell it apart from other loud sounds:
//   1. energy      - is it loud at all? (rejects background noise)
//   2. flatness    - is the sound broadband, not one dominant pitch? (rejects
//                    tones, buzzes, hums, and most sustained speech)
//   3. onsetRatio  - did it appear suddenly, versus rising gradually? (rejects
//                    something that's just been getting louder, like music)
// All three must pass for a window to count as a clap. Tune the thresholds
// below against the live feature prints on serial - clap, talk, and make
// background noise near the mic, watch the numbers, and set the thresholds
// just above what background/talking reaches and just below what claps reach.
// Claps are only a stepping stone toward recognizing smoke/CO alarm sirens -
// see docs/preamp-and-clap-capture.md.
#define FFT_SAMPLES      256
#define FFT_SAMPLE_RATE  16000 // Hz; must be a clean divide for the sample ISR math below
#define ENERGY_MIN_THRESHOLD    3000.0  // minimum loudness to even consider it
#define FLATNESS_MIN_THRESHOLD  0.35    // 0 = pure tone, 1 = white-noise-like burst
#define ONSET_MIN_RATIO         4.0     // energy vs. the recent background average
#define BACKGROUND_EMA_ALPHA    0.05    // how fast the background average adapts
#define REFRACTORY_MS           300     // ignore further claps right after one fires
#define FEATURE_PRINT_INTERVAL_MS 150   // how often to print live tuning numbers

double vReal[FFT_SAMPLES];
double vImag[FFT_SAMPLES];
ArduinoFFT<double> fft(vReal, vImag, FFT_SAMPLES, (double)FFT_SAMPLE_RATE);

double backgroundEnergy = 0.0;
unsigned long lastClapTime = 0;
unsigned long lastFeaturePrint = 0;

// --- Clap capture rig ----------------------------------------------------
// Collects labeled audio clips over serial so they can be tuned/trained on
// offline, instead of just thresholds guessed from the live feature prints.
// A rolling buffer always holds the last CAPTURE_PRE_MS of audio; pressing
// either button saves that pre-roll plus the next CAPTURE_POST_MS, so a clap
// that lands right as the button is pressed is never missed. See
// docs/preamp-and-clap-capture.md for the capture design and the companion
// tools/receive_clip.py script that turns the serial stream into WAV files.
#define CAPTURE_CLAP_BUTTON_PIN    15 // button to GND, uses internal pull-up
#define CAPTURE_NOTCLAP_BUTTON_PIN 16 // button to GND, uses internal pull-up

#define CAPTURE_PRE_MS   500
#define CAPTURE_POST_MS 1000
#define CAPTURE_PRE_SAMPLES  (FFT_SAMPLE_RATE * CAPTURE_PRE_MS / 1000)
#define CAPTURE_POST_SAMPLES (FFT_SAMPLE_RATE * CAPTURE_POST_MS / 1000)

int16_t preTriggerRing[CAPTURE_PRE_SAMPLES];
uint32_t ringWriteIndex = 0; // next slot to write; also the oldest sample once the ring has filled

// The clap detector turns this on; the arm button is now only how you turn it
// back off, not how you start it.
bool latched = false;

// TEMPORARY test wiring (see loop()): non-blocking 3s countdown between
// pressing button 1 and the alarm actually triggering, so the rest-mode
// rainbow keeps animating during the wait instead of freezing.
bool alarmPending = false;
unsigned long alarmPendingStart = 0;
#define ALARM_PENDING_MS 3000

// --- ESP-NOW broadcast link ------------------------------------------------
// Broadcasts the alarm state to satellite units (e.g. a bed shaker) over
// ESP-NOW. This is just the sending side - the satellite's receiving
// firmware is written separately, against the protocol documented in
// docs/esp-now-protocol.md. Keep that doc and this section in sync.
//
// This is a direct broadcast, NOT a multi-hop mesh: anything in direct
// radio range on the same channel hears it, but nothing relays it further.
// Fine for one main unit and nearby satellites; once satellites are spread
// out enough that some are out of the main unit's direct range, reaching
// them needs real relaying (each node forwarding what it hears, with a
// sequence number or TTL to stop messages looping forever) - not built yet.
//
// No router/AP involved yet: both ends just fix on the same WiFi channel.
// Once this moves onto real WiFi (per the README's eventual design, where
// ESP-NOW follows the router's channel), this will need to read the
// connected channel instead of hardcoding one.
#define ESPNOW_WIFI_CHANNEL 1
#define ESPNOW_RESEND_INTERVAL_MS 1000 // while armed, resend periodically in case a packet drops

uint8_t espNowBroadcastAddress[] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// Every field is a uint8_t on purpose - plain bytes, no padding or endianness
// to worry about between different ESP32 variants (see docs/esp-now-protocol.md).
typedef struct {
  uint8_t msgType;   // ESPNOW_MSG_ALARM_STATE for now; room for other message types later
  uint8_t triggered; // 1 = alarm active (shake/alert), 0 = cleared
} AlarmStateMessage;

#define ESPNOW_MSG_ALARM_STATE 1

bool lastSentTriggered = false;
bool espNowSentOnce = false;
unsigned long lastEspNowSend = 0;

// Set from onEspNowRecv() (a different task than loop() - see below) and
// read/cleared in loop(). volatile because it's written from that other
// task; plain bools are fine here (same pattern as wordPlaying/buzzerHot
// above for the timer ISR), no mutex needed for a single flag + value.
volatile bool hasPendingRemoteUpdate = false;
volatile bool pendingRemoteLatched = false;

void onEspNowSent(const uint8_t *mac, esp_now_send_status_t status) {
  Serial.printf("ESP-NOW send -> %s\n", status == ESP_NOW_SEND_SUCCESS ? "ok" : "FAILED (no peer in range?)");
}

// Runs on the WiFi/event task, NOT the loop() task - so it must not touch
// the NeoPixel driver directly (pixel.show() isn't safe to call from two
// different tasks at once). It just records what arrived; loop() picks it
// up and does the actual work. Any satellite that also has an "off" (or
// "on") button should broadcast this same message when pressed, so either
// board's button can bring the other back to its matching state.
void onEspNowRecv(const uint8_t *mac, const uint8_t *data, int len) {
  if (len < (int)sizeof(AlarmStateMessage)) return;
  AlarmStateMessage msg;
  memcpy(&msg, data, sizeof(msg));
  if (msg.msgType != ESPNOW_MSG_ALARM_STATE) return;
  pendingRemoteLatched = msg.triggered != 0;
  hasPendingRemoteUpdate = true;
}

void setupEspNow() {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(); // STA mode is required for ESP-NOW, but don't actually join an AP

  // Fix the channel without an AP connection (the usual ESP-NOW trick).
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(ESPNOW_WIFI_CHANNEL, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(false);

  if (esp_now_init() != ESP_OK) {
    Serial.println("ESP-NOW init failed");
    return;
  }
  esp_now_register_send_cb(onEspNowSent);
  esp_now_register_recv_cb(onEspNowRecv);

  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, espNowBroadcastAddress, 6);
  peer.channel = ESPNOW_WIFI_CHANNEL;
  peer.encrypt = false;
  if (esp_now_add_peer(&peer) != ESP_OK) {
    Serial.println("ESP-NOW: failed to add broadcast peer");
  }
}

void sendAlarmState(bool triggered) {
  AlarmStateMessage msg = {ESPNOW_MSG_ALARM_STATE, (uint8_t)(triggered ? 1 : 0)};
  esp_now_send(espNowBroadcastAddress, (uint8_t *)&msg, sizeof(msg));
  lastSentTriggered = triggered;
  espNowSentOnce = true;
  lastEspNowSend = millis();
}

// Call every loop() iteration. Sends immediately on a state change, and
// keeps resending while armed so a dropped packet doesn't leave the
// satellite stuck - a missed "stop" is much less of a problem than a
// missed "start", so there's no periodic resend while disarmed.
void updateEspNowAlarmState() {
  if (!espNowSentOnce || latched != lastSentTriggered) {
    sendAlarmState(latched);
  } else if (latched && millis() - lastEspNowSend >= ESPNOW_RESEND_INTERVAL_MS) {
    sendAlarmState(true);
  }
}

// --- Status NeoPixel ring -------------------------------------------------
// 16-pixel ring on GPIO17, replacing the old plain "armed" LED (was GPIO4)
// and recording LED (was also GPIO17). We were told this module's data
// order is RGB rather than the usual NeoPixel GRB - but red and orange
// patterns both showed up green, exactly what you'd see if it's actually
// standard GRB after all, so it's set to NEO_GRB below. If colors still
// look wrong, that's the first thing to re-check.
// There are three reference-gathering buttons plus rest/startup, each with
// its own pattern:
//   - startup:              blue, counts up from LED 1 to LED 16 over ~1s
//   - rest (waiting):       all 16 LEDs together, cycling through the rainbow
//   - calibrating the gain: all green, then counts down LED 16 -> LED 1 over
//                            the ~1s gain-check window
//   - listening for claps:  all red, breathing (fades in and out) - the
//                            capture rig's "clap" button; these are the
//                            positive references, what the alarm should
//                            trigger on
//   - listening for ambient noise: all orange, breathing - the capture
//                            rig's "not clap" button; the negative
//                            references, what it should ignore
#define NEOPIXEL_PIN 17
#define NEOPIXEL_COUNT 16
Adafruit_NeoPixel pixel(NEOPIXEL_COUNT, NEOPIXEL_PIN, NEO_GRB + NEO_KHZ800);

#define IDLE_STEP_MS 30               // how often the rest-mode color advances
#define IDLE_HUE_STEP (65536 / 200)   // ~200 steps per lap -> ~6s per full rainbow
uint16_t idleHue = 0;
unsigned long lastIdleStep = 0;

// Non-blocking; call every loop() iteration. Only actually redraws every
// IDLE_STEP_MS, so it's cheap to call unconditionally.
void updateRestRing() {
  unsigned long now = millis();
  if (now - lastIdleStep < IDLE_STEP_MS) return;
  lastIdleStep = now;
  uint32_t color = pixel.ColorHSV(idleHue);
  for (int i = 0; i < NEOPIXEL_COUNT; i++) pixel.setPixelColor(i, color);
  pixel.show();
  idleHue += IDLE_HUE_STEP;
}

// Lights the whole ring green; call once right before the gain check's ~1s
// measurement window starts.
void beginGainCheckRing() {
  for (int i = 0; i < NEOPIXEL_COUNT; i++) pixel.setPixelColor(i, pixel.Color(0, 255, 0));
  pixel.show();
}

// Call on every sample during the gain check's measurement window, with the
// sample index and the window's total sample count. Counts the ring down
// from LED 16 to LED 1 over that span; lastLitCount carries state between
// calls so it only redraws when a LED actually needs to change (16 redraws
// total, not one per sample - calling pixel.show() on every sample would be
// far too slow for the mic sampling loop's timing).
void updateGainCheckRing(uint32_t sampleIndex, uint32_t totalSamples, uint32_t &lastLitCount) {
  uint32_t litCount = NEOPIXEL_COUNT - (sampleIndex * NEOPIXEL_COUNT) / totalSamples;
  if (litCount == lastLitCount) return;
  lastLitCount = litCount;
  for (int i = 0; i < NEOPIXEL_COUNT; i++) {
    pixel.setPixelColor(i, i < (int)litCount ? pixel.Color(0, 255, 0) : 0);
  }
  pixel.show();
}

// Call periodically during a reference-capture window (clap or ambient
// noise), with the sample index (used only to throttle how often it
// redraws), how long the window has been running, and the color to breathe
// in (red for claps, orange for ambient noise - see performClipCapture()).
#define BREATHING_FADE_PERIOD_MS 500   // one dim -> bright -> dim cycle
#define BREATHING_REDRAW_EVERY_N_SAMPLES 200 // ~12.5ms at 16kHz - smooth, not too slow
void updateBreathingRing(uint32_t sampleIndex, unsigned long elapsedMs, uint8_t peakR, uint8_t peakG, uint8_t peakB) {
  if (sampleIndex % BREATHING_REDRAW_EVERY_N_SAMPLES != 0) return;
  float phase = (elapsedMs % BREATHING_FADE_PERIOD_MS) / (float)BREATHING_FADE_PERIOD_MS;
  float level = (sinf(phase * 2.0f * PI) + 1.0f) / 2.0f; // 0..1
  uint32_t color = pixel.Color((uint8_t)(level * peakR), (uint8_t)(level * peakG), (uint8_t)(level * peakB));
  for (int i = 0; i < NEOPIXEL_COUNT; i++) pixel.setPixelColor(i, color);
  pixel.show();
}

// Blocking; call once at the end of setup(). Counts the ring up from LED 1
// to LED 16 in blue, taking about a second - nothing else needs to run yet,
// so blocking here is fine.
void playStartupAnimation() {
  const unsigned long stepMs = 1000 / NEOPIXEL_COUNT;
  for (int i = 0; i < NEOPIXEL_COUNT; i++) {
    pixel.setPixelColor(i, pixel.Color(0, 0, 255));
    pixel.show();
    delay(stepMs);
  }
}

// Alarm state (latched == true): the whole ring blinks red. Non-blocking;
// call every loop() iteration while latched.
#define ALARM_BLINK_MS 300
bool alarmPixelOn = false;
unsigned long lastAlarmBlink = 0;

void updateAlarmRing() {
  unsigned long now = millis();
  if (now - lastAlarmBlink < ALARM_BLINK_MS) return;
  lastAlarmBlink = now;
  alarmPixelOn = !alarmPixelOn;
  uint32_t color = alarmPixelOn ? pixel.Color(255, 0, 0) : 0;
  for (int i = 0; i < NEOPIXEL_COUNT; i++) pixel.setPixelColor(i, color);
  pixel.show();
}

// Call once right when entering alarm state, so the ring reacts instantly
// instead of waiting up to ALARM_BLINK_MS for the next updateAlarmRing() tick.
void beginAlarmRing() {
  alarmPixelOn = true;
  lastAlarmBlink = millis();
  for (int i = 0; i < NEOPIXEL_COUNT; i++) pixel.setPixelColor(i, pixel.Color(255, 0, 0));
  pixel.show();
}

// --- Mic gain check ------------------------------------------------------
// Run this before recording anything: it tells you whether to turn the
// preamp's gain up or down, instead of guessing from the clap-detector's
// feature prints. Pressing the arm/disarm button samples for GAIN_CHECK_MS
// and reports the raw min/max and a verdict - make noise near the mic
// (eventually a smoke/CO alarm sound) during that window.
#define GAIN_CHECK_MS 1000
#define GAIN_CHECK_SAMPLES (FFT_SAMPLE_RATE * GAIN_CHECK_MS / 1000)
#define ADC_MAX_COUNT 4095
#define ADC_FULL_SCALE_V 3.1f    // approx, with ADC_11db attenuation (see docs/preamp-and-clap-capture.md)
#define RAIL_MARGIN_COUNTS 50    // this close to 0/4095 counts as hitting the rail
#define LINEAR_LOW_COUNTS  200   // ~0.15V, the ADC's documented linear floor
#define LINEAR_HIGH_COUNTS 3300  // ~2.5V, the ADC's documented linear ceiling
#define GOOD_SWING_MIN_COUNTS 800 // starting guess for "loud enough" - retune by ear/eye

float smoothedPot = 0.0f;
bool ledOn = false;
unsigned long lastToggle = 0;

hw_timer_t *sampleTimer = nullptr;
volatile bool wordPlaying = false;
volatile bool buzzerHot = false;   // PWM is off-zero and needs returning to 0
volatile const uint8_t *wordData = nullptr;
volatile uint32_t wordLength = 0;
volatile uint32_t wordPos = 0;
int nextWord = 0;                  // which word the next blink says

// Debounces one momentary button and reports the press edge (HIGH -> LOW)
// exactly once per press, however long it's held.
struct Debouncer {
  bool lastReading = HIGH;
  bool stableState = HIGH;
  unsigned long lastChange = 0;

  bool pressedEdge(int pin) {
    bool reading = digitalRead(pin);
    if (reading != lastReading) lastChange = millis();
    lastReading = reading;
    if (millis() - lastChange >= DEBOUNCE_MS && reading != stableState) {
      stableState = reading;
      return stableState == LOW;
    }
    return false;
  }
};

Debouncer armButton;
Debouncer clapButton;
Debouncer notClapButton;

// Runs at WORD_SAMPLE_RATE: outputs the next sample as a PWM duty cycle.
void IRAM_ATTR onSampleTimer() {
  if (wordPlaying) {
    ledcWrite(BUZZER_LEDC_CH, wordData[wordPos]);
    buzzerHot = true;
    if (++wordPos >= wordLength) wordPlaying = false;
  } else if (buzzerHot) {
    ledcWrite(BUZZER_LEDC_CH, 0); // idle low so the buzzer draws no DC
    buzzerHot = false;
  }
}

// Reads one mic sample, centers it around 0 (raw readings sit near mid-scale,
// biased there by the preamp circuit - see docs/preamp-and-clap-capture.md),
// and pushes it into the rolling pre-trigger ring buffer. Returns the raw
// (uncentered) reading for callers that also need it, e.g. for the FFT.
int sampleMic() {
  int raw = analogRead(MIC_PIN);
  int16_t centered = (int16_t)constrain((raw - 2048) * 16, -32768, 32767);
  preTriggerRing[ringWriteIndex] = centered;
  ringWriteIndex = (ringWriteIndex + 1) % CAPTURE_PRE_SAMPLES;
  return raw;
}

// Captures one window from the mic and returns true if it looks like a clap.
// Blocks for about FFT_SAMPLES / FFT_SAMPLE_RATE seconds (16ms at the defaults)
// while it samples - short enough not to hurt the blink/button responsiveness.
bool captureAndCheckForClap() {
  const uint32_t sampleIntervalUs = 1000000UL / FFT_SAMPLE_RATE;
  uint32_t nextSampleTime = micros();
  for (int i = 0; i < FFT_SAMPLES; i++) {
    while ((int32_t)(micros() - nextSampleTime) < 0) {} // wait until this sample is due
    vReal[i] = (double)sampleMic();
    vImag[i] = 0.0;
    nextSampleTime += sampleIntervalUs;
  }

  // Remove the mic's DC bias so the FFT sees only the AC waveform.
  double mean = 0.0;
  for (int i = 0; i < FFT_SAMPLES; i++) mean += vReal[i];
  mean /= FFT_SAMPLES;
  for (int i = 0; i < FFT_SAMPLES; i++) vReal[i] -= mean;

  fft.windowing(FFTWindow::Hamming, FFTDirection::Forward);
  fft.compute(FFTDirection::Forward);
  fft.complexToMagnitude();

  // Bin 0 is DC (already removed); use bins 1..N/2 (up to Nyquist).
  const int binCount = FFT_SAMPLES / 2;
  double energy = 0.0;
  double logMagSum = 0.0;
  for (int i = 1; i <= binCount; i++) {
    double mag = vReal[i];
    energy += mag * mag;
    logMagSum += log(mag + 1e-6); // epsilon avoids log(0) on a silent bin
  }
  double geoMean = exp(logMagSum / binCount);
  double arithMean = 0.0;
  for (int i = 1; i <= binCount; i++) arithMean += vReal[i];
  arithMean /= binCount;
  double flatness = (arithMean > 0.0) ? (geoMean / arithMean) : 0.0;

  double onsetRatio = (backgroundEnergy > 1.0) ? (energy / backgroundEnergy) : 0.0;

  bool isClap = energy > ENERGY_MIN_THRESHOLD &&
                flatness > FLATNESS_MIN_THRESHOLD &&
                onsetRatio > ONSET_MIN_RATIO &&
                (millis() - lastClapTime) > REFRACTORY_MS;

  // Let the background average track quiet/ambient levels, but don't let a
  // clap itself drag the average up - skip updating it right after one fires.
  if (millis() - lastClapTime > REFRACTORY_MS) {
    backgroundEnergy += BACKGROUND_EMA_ALPHA * (energy - backgroundEnergy);
  }

  if (millis() - lastFeaturePrint >= FEATURE_PRINT_INTERVAL_MS) {
    lastFeaturePrint = millis();
    Serial.printf("energy=%.0f flatness=%.2f onsetRatio=%.1f background=%.0f%s\n",
                  energy, flatness, onsetRatio, backgroundEnergy, isClap ? "  <-- CLAP" : "");
  }

  if (isClap) lastClapTime = millis();
  return isClap;
}

// Streams one labeled clip over serial: the pre-trigger ring buffer (audio
// from just before the button press), then CAPTURE_POST_SAMPLES captured live
// - one sample per line, plain decimal, so tools/receive_clip.py can read it
// with nothing fancier than readline(). Blocks for about CAPTURE_POST_MS.
void performClipCapture(const char *label) {
  bool isClap = strcmp(label, "clap") == 0; // "not_clap" breathes orange instead of red

  uint32_t totalSamples = CAPTURE_PRE_SAMPLES + CAPTURE_POST_SAMPLES;
  Serial.printf("CLIP label=%s rate=%d samples=%u\n", label, FFT_SAMPLE_RATE, totalSamples);

  // Oldest sample in the ring is the one about to be overwritten next.
  for (uint32_t i = 0; i < CAPTURE_PRE_SAMPLES; i++) {
    uint32_t idx = (ringWriteIndex + i) % CAPTURE_PRE_SAMPLES;
    Serial.println(preTriggerRing[idx]);
  }

  unsigned long captureStartMs = millis();
  const uint32_t sampleIntervalUs = 1000000UL / FFT_SAMPLE_RATE;
  uint32_t nextSampleTime = micros();
  for (uint32_t i = 0; i < CAPTURE_POST_SAMPLES; i++) {
    while ((int32_t)(micros() - nextSampleTime) < 0) {}
    int raw = sampleMic();
    nextSampleTime += sampleIntervalUs;
    Serial.println((int16_t)constrain((raw - 2048) * 16, -32768, 32767));
    if (isClap) updateBreathingRing(i, millis() - captureStartMs, 255, 0, 0);     // red: listening for claps (positive reference)
    else updateBreathingRing(i, millis() - captureStartMs, 255, 110, 0);          // orange: listening for ambient noise (negative reference)
  }

  Serial.println("END");
}

// Samples for GAIN_CHECK_MS, tracking the raw min/max, and prints a verdict
// on whether the preamp's gain needs to go up or down. Blocks for about
// GAIN_CHECK_MS while it samples.
void performGainCheck() {
  beginGainCheckRing();
  Serial.println("Gain check: make noise near the mic for the next 1s...");

  int peakMin = ADC_MAX_COUNT, peakMax = 0;
  uint32_t lastLitCount = NEOPIXEL_COUNT;
  const uint32_t sampleIntervalUs = 1000000UL / FFT_SAMPLE_RATE;
  uint32_t nextSampleTime = micros();
  for (uint32_t i = 0; i < GAIN_CHECK_SAMPLES; i++) {
    while ((int32_t)(micros() - nextSampleTime) < 0) {}
    int raw = sampleMic();
    if (raw < peakMin) peakMin = raw;
    if (raw > peakMax) peakMax = raw;
    nextSampleTime += sampleIntervalUs;
    updateGainCheckRing(i, GAIN_CHECK_SAMPLES, lastLitCount);
  }

  int swing = peakMax - peakMin;
  Serial.printf("  min=%d (%.2fV)  max=%d (%.2fV)  swing=%d counts\n",
                peakMin, peakMin * ADC_FULL_SCALE_V / ADC_MAX_COUNT,
                peakMax, peakMax * ADC_FULL_SCALE_V / ADC_MAX_COUNT, swing);

  if (peakMin <= RAIL_MARGIN_COUNTS || peakMax >= ADC_MAX_COUNT - RAIL_MARGIN_COUNTS) {
    Serial.println("  CLIPPING AT THE RAILS - decrease gain");
  } else if (peakMin < LINEAR_LOW_COUNTS || peakMax > LINEAR_HIGH_COUNTS) {
    Serial.println("  Outside the ADC's linear range - decrease gain a bit");
  } else if (swing < GOOD_SWING_MIN_COUNTS) {
    Serial.println("  Too quiet - increase gain");
  } else {
    Serial.println("  Gain looks good");
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(CAPTURE_CLAP_BUTTON_PIN, INPUT_PULLUP);
  pinMode(CAPTURE_NOTCLAP_BUTTON_PIN, INPUT_PULLUP);

  pixel.begin();

  ledcSetup(BUZZER_LEDC_CH, BUZZER_PWM_HZ, BUZZER_PWM_BITS);
  ledcAttachPin(BUZZER_PIN, BUZZER_LEDC_CH);
  ledcWrite(BUZZER_LEDC_CH, 0);
  sampleTimer = timerBegin(0, 80, true); // 80 MHz / 80 = 1 MHz tick
  timerAttachInterrupt(sampleTimer, &onSampleTimer, true);
  timerAlarmWrite(sampleTimer, 1000000 / WORD_SAMPLE_RATE, true);
  timerAlarmEnable(sampleTimer);

  analogReadResolution(12);
  analogSetPinAttenuation(MIC_PIN, ADC_11db); // ~0-3.1V range, most linear 0.15-2.5V
  smoothedPot = analogRead(POT_PIN) / 4095.0f;

  setupEspNow();
  playStartupAnimation();
}

void loop() {
  // --- TEMPORARY: manual alarm/off test wiring ---------------------------
  // Button 1 (normally gain check) now arms the alarm after a non-blocking
  // 3s countdown - the rest-mode rainbow keeps animating during the wait,
  // since nothing here blocks loop(). Button 3 (normally "clap" reference
  // capture) now just turns it off. Their real behavior (performGainCheck(),
  // performClipCapture("clap")) is untouched below - swap these blocks back
  // to restore it.
  if (armButton.pressedEdge(BUTTON_PIN) && !latched) {
    Serial.println("TEST: alarm triggering in 3s...");
    alarmPending = true;
    alarmPendingStart = millis();
  }
  if (alarmPending && millis() - alarmPendingStart >= ALARM_PENDING_MS) {
    alarmPending = false;
    latched = true;
    beginAlarmRing();
    Serial.println("TEST: alarm ON");
  }
  if (clapButton.pressedEdge(CAPTURE_CLAP_BUTTON_PIN)) {
    alarmPending = false; // cancel a pending countdown too, not just an active alarm
    latched = false;
    Serial.println("TEST: alarm OFF");
  }
  if (notClapButton.pressedEdge(CAPTURE_NOTCLAP_BUTTON_PIN)) performClipCapture("not_clap");
  // --- end temporary test wiring -----------------------------------------

  // Not temporary: a satellite's own on/off button should be able to bring
  // this board back in sync too, not just the other way around.
  if (hasPendingRemoteUpdate) {
    hasPendingRemoteUpdate = false;
    alarmPending = false; // a remote update always overrides a local countdown
    if (pendingRemoteLatched != latched) {
      latched = pendingRemoteLatched;
      Serial.printf("ESP-NOW recv -> remote set alarm %s\n", latched ? "ON" : "OFF");
      if (latched) beginAlarmRing();
    }
  }

  // TEMPORARY: the real clap detector's thresholds haven't been retuned
  // since the TL072 preamp went in (ambient energy alone was already
  // hundreds of millions, way above ENERGY_MIN_THRESHOLD=3000 - see
  // docs/preamp-and-clap-capture.md), so it's very likely flagging ordinary
  // room noise as a clap on every loop. That would re-set latched = true
  // the instant the test "off" button clears it, making the alarm ring
  // look stuck on. Still runs and prints for later tuning, just doesn't
  // drive latched while testing the manual buttons above - restore the
  // `if (...) latched = true;` once the thresholds are retuned.
  captureAndCheckForClap();

  if (!latched) wordPlaying = false; // disarming cuts the speech

  updateEspNowAlarmState();

  // Alarm state: the whole ring blinks red. Otherwise, the rest-mode
  // rainbow cycle - just "board is alive and not currently measuring
  // something," not specifically armed vs. disarmed.
  if (latched) updateAlarmRing();
  else updateRestRing();

  float raw = analogRead(POT_PIN) / 4095.0f;
  smoothedPot += POT_SMOOTHING * (raw - smoothedPot);

  // Non-blocking timing so pot changes apply immediately, not after a delay().
  unsigned long interval = BLINK_MIN_MS + smoothedPot * (BLINK_MAX_MS - BLINK_MIN_MS);
  unsigned long now = millis();
  if (now - lastToggle >= interval) {
    lastToggle = now;
    ledOn = !ledOn;
    digitalWrite(LED_PIN, ledOn);
    // Say the next word on each blink-on, cycling through the list. If the
    // previous word is still playing (fast blink), let it finish and keep the
    // order intact rather than skipping ahead or cutting it off.
    if (ledOn && latched && !wordPlaying) {
      wordData = words[nextWord].data;
      wordLength = words[nextWord].length;
      wordPos = 0;
      wordPlaying = true;
      nextWord = (nextWord + 1) % WORD_COUNT;
    }
  }
}
