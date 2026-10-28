#include <Arduino.h>
#include <arduinoFFT.h>
#include <Adafruit_NeoPixel.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <driver/i2s.h>
#include "words.h"

#define LED_PIN 7
#define BUTTON_PIN 5 // "arm" button to GND, uses internal pull-up - starts listening for a clap
#define RECORD_CLAP_BUTTON_PIN 6 // button to GND, uses internal pull-up - records a "clap" reference clip
// GPIO4 is free - it used to carry a plain "armed" LED, now folded into the
// status NeoPixel below. The potentiometer that used to be on GPIO6 is
// gone too - the blink rate is a fixed BLINK_INTERVAL_MS now.
// Strapping pin (sets the boot mode) - works fine as an output, but keep it
// in mind if boot problems ever show up (see docs/preamp-and-clap-capture.md).
#define BUZZER_PIN 3 // passive buzzer module I/O pin, driven by LEDC PWM
// I2S MEMS mic (Adafruit SPH0645), replacing the old TL072-preamp analog
// mic entirely - no more gain to adjust, no ADC pin, no bias/clamp network
// (see docs/preamp-and-clap-capture.md for that retired circuit). SEL is
// left unconnected - the Adafruit breakout (unlike some bare/clone SPH0645
// modules) has an onboard pull-down on SEL, defaulting to left channel,
// matching I2S_CHANNEL_FMT_ONLY_LEFT in setupI2sMic(). If the mic sanity
// check at boot comes back silent/near-zero even while talking at it,
// try I2S_CHANNEL_FMT_ONLY_RIGHT there first.
#define I2S_MIC_PORT  I2S_NUM_0
#define I2S_BCLK_PIN  14
#define I2S_LRCL_PIN  12 // aka WS/FS
#define I2S_DOUT_PIN  13 // mic's DOUT -> this pin

// The S3 has no DAC, so the spoken words are played as PWM: a fixed fast carrier
// whose duty cycle follows the waveform, updated at WORD_SAMPLE_RATE by a timer.
#define BUZZER_LEDC_CH 0
#define BUZZER_PWM_HZ  78125 // 80 MHz / 2^10, well above hearing at 8-bit depth
#define BUZZER_PWM_BITS 8

#define DEBOUNCE_MS 30

#define BLINK_INTERVAL_MS 500 // fixed now that the rate potentiometer is gone - arbitrary pick, change freely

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
#define RECORD_NOTCLAP_BUTTON_PIN 15 // button to GND, uses internal pull-up - records a "not clap" reference clip
#define DISARM_BUTTON_PIN         16 // button to GND, uses internal pull-up - clears listening and the alarm

#define CAPTURE_PRE_MS   500
#define CAPTURE_POST_MS 1000
#define CAPTURE_PRE_SAMPLES  (FFT_SAMPLE_RATE * CAPTURE_PRE_MS / 1000)
#define CAPTURE_POST_SAMPLES (FFT_SAMPLE_RATE * CAPTURE_POST_MS / 1000)

int16_t preTriggerRing[CAPTURE_PRE_SAMPLES];
uint32_t ringWriteIndex = 0; // next slot to write; also the oldest sample once the ring has filled

// latched = alarm actually active (red blink, buzzer, ESP-NOW broadcast).
// listening = armed and watching for a clap, but hasn't heard one yet.
// Button 1 enables listening; the clap detector is what sets latched once
// it actually hears one; the disarm button clears both back to idle.
bool latched = false;
bool listening = false;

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
// There are reference-gathering buttons plus rest/startup/alarm, each with
// its own pattern:
//   - startup:              blue, counts up from LED 1 to LED 16 over ~1s
//   - rest (waiting):       all 16 LEDs together, cycling through the rainbow
//   - alarm (latched):      all red, blinking on/off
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
// A plain linear hue sweep looks uneven on these LEDs, even with gamma
// correction: in the RGB hexcone math, red stays maxed while another
// channel ramps across a wide stretch (red->yellow and violet->red both
// do this), so red/orange/green visually dominate while blue/violet flash
// past. Instead of stepping hue at a constant rate, step through named
// waypoints with an assigned relative WEIGHT each - how long to spend
// travelling from the previous waypoint to this one. Deliberately
// under-weighted here: orange/yellow/green (so they go by quickly);
// over-weighted: cyan/blue/violet (so they get real presence). The first
// and last points also double as the ~40-degree margins that keep the
// cycle away from anything reddish enough to be mistaken for the alarm's
// solid red blink. Tune RAINBOW_WEIGHT by eye if the balance still looks off.
#define RAINBOW_POINTS 7
const uint16_t RAINBOW_HUE[RAINBOW_POINTS] =
    {7282, 10922, 21845, 32768, 43690, 54613, 58253}; // orange,yellow,green,cyan,blue,violet,near-red
const float RAINBOW_WEIGHT[RAINBOW_POINTS - 1] =
    {0.5f, 0.5f, 1.5f, 2.0f, 2.0f, 0.5f}; // weight to travel point[i] -> point[i+1]
#define RAINBOW_TOTAL_WEIGHT 7.0f         // must equal the sum of RAINBOW_WEIGHT - kept in sync by hand
#define IDLE_CYCLE_SPEED 0.035f           // total-weight units per tick -> ~6s per full lap

float idleCyclePos = 0.0f; // 0..RAINBOW_TOTAL_WEIGHT, wraps
unsigned long lastIdleStep = 0;

// Non-blocking; call every loop() iteration. Only actually redraws every
// IDLE_STEP_MS, so it's cheap to call unconditionally.
void updateRestRing() {
  unsigned long now = millis();
  if (now - lastIdleStep < IDLE_STEP_MS) return;
  lastIdleStep = now;

  int seg = 0;
  float pos = idleCyclePos;
  while (seg < RAINBOW_POINTS - 2 && pos >= RAINBOW_WEIGHT[seg]) {
    pos -= RAINBOW_WEIGHT[seg];
    seg++;
  }
  float frac = pos / RAINBOW_WEIGHT[seg];
  uint16_t hue = RAINBOW_HUE[seg] + (uint16_t)(frac * (RAINBOW_HUE[seg + 1] - RAINBOW_HUE[seg]));

  // Raw HSV->RGB on these LEDs isn't perceptually even either - red/green
  // render disproportionately bright, blue/violet render dim. gamma32()
  // corrects for that (the standard NeoPixel fix).
  uint32_t color = pixel.gamma32(pixel.ColorHSV(hue));
  for (int i = 0; i < NEOPIXEL_COUNT; i++) pixel.setPixelColor(i, color);
  pixel.show();

  idleCyclePos += IDLE_CYCLE_SPEED;
  if (idleCyclePos >= RAINBOW_TOTAL_WEIGHT) idleCyclePos -= RAINBOW_TOTAL_WEIGHT;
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
Debouncer recordClapButton;
Debouncer recordNotClapButton;
Debouncer disarmButton;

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

// One-time I2S peripheral setup for the mic. ONLY_LEFT matches SEL tied to
// GND, so each i2s_read() word is one mono sample, not an interleaved
// stereo pair. Sampling itself is DMA-paced in hardware at sample_rate, so
// (unlike the old analogRead()-based mic) nothing here needs to busy-wait
// on micros() for correct timing - i2s_read() just blocks until the next
// sample is ready.
void setupI2sMic() {
  i2s_config_t config = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
    .sample_rate = FFT_SAMPLE_RATE,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT,
    .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 8,
    .dma_buf_len = 64,
    .use_apll = false,
    .tx_desc_auto_clear = false,
    .fixed_mclk = 0,
  };
  i2s_pin_config_t pins = {
    .mck_io_num = I2S_PIN_NO_CHANGE,
    .bck_io_num = I2S_BCLK_PIN,
    .ws_io_num = I2S_LRCL_PIN,
    .data_out_num = I2S_PIN_NO_CHANGE,
    .data_in_num = I2S_DOUT_PIN,
  };
  if (i2s_driver_install(I2S_MIC_PORT, &config, 0, NULL) != ESP_OK) {
    Serial.println("I2S mic driver install failed");
    return;
  }
  i2s_set_pin(I2S_MIC_PORT, &pins);
}

// Reads one sample from the I2S mic and pushes it into the rolling
// pre-trigger ring buffer. The SPH0645 has a well-documented one-bit data
// alignment quirk (not a config option - it's how the chip behaves), fixed
// here with a 1-bit left shift before taking the top 16 bits as a normal
// signed PCM sample. Unlike the old analog mic, there's no DC bias to
// subtract first - a digital mic's output is already a proper signed
// value centered on 0.
//
// The exact shift/scaling here is the commonly-documented fix for this
// chip, but hasn't been verified against this specific board yet - watch
// the first real sample prints after flashing (very quiet/near-zero even
// when talking at it, or pegged at the extremes even at rest, both mean
// this needs adjusting) and report back what you see.
int16_t sampleMic() {
  int32_t raw32 = 0;
  size_t bytesRead = 0;
  i2s_read(I2S_MIC_PORT, &raw32, sizeof(raw32), &bytesRead, portMAX_DELAY);
  int32_t shifted = (int32_t)(((uint32_t)raw32) << 1);
  int16_t sample = (int16_t)(shifted >> 16);
  preTriggerRing[ringWriteIndex] = sample;
  ringWriteIndex = (ringWriteIndex + 1) % CAPTURE_PRE_SAMPLES;
  return sample;
}

// Captures one window from the mic and returns true if it looks like a clap.
// Blocks for about FFT_SAMPLES / FFT_SAMPLE_RATE seconds (16ms at the defaults)
// while it samples - short enough not to hurt the blink/button responsiveness.
// sampleMic()'s i2s_read() call is itself DMA-paced at FFT_SAMPLE_RATE, so
// no manual timing loop is needed here (unlike the old analog mic).
bool captureAndCheckForClap() {
  for (int i = 0; i < FFT_SAMPLES; i++) {
    vReal[i] = (double)sampleMic();
    vImag[i] = 0.0;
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

  // sampleMic()'s i2s_read() is DMA-paced at FFT_SAMPLE_RATE already, so no
  // manual timing loop is needed here (unlike the old analog mic).
  unsigned long captureStartMs = millis();
  for (uint32_t i = 0; i < CAPTURE_POST_SAMPLES; i++) {
    int16_t sample = sampleMic();
    Serial.println(sample);
    if (isClap) updateBreathingRing(i, millis() - captureStartMs, 255, 0, 0);     // red: listening for claps (positive reference)
    else updateBreathingRing(i, millis() - captureStartMs, 255, 110, 0);          // orange: listening for ambient noise (negative reference)
  }

  Serial.println("END");
}

// No gain to check anymore - the SPH0645 has a fixed, factory-calibrated
// sensitivity, no external gain stage. This just prints raw min/max from a
// short burst at boot, purely informational, so the SPH0645 bit-shift fix
// in sampleMic() can be sanity-checked against this specific board: pegged
// near +-32767 (even at rest) means the shift/scaling needs adjusting;
// near-zero even while talking at it suggests a wiring issue (check SEL,
// and that BCLK/LRCL/DOUT match I2S_BCLK_PIN/I2S_LRCL_PIN/I2S_DOUT_PIN).
#define MIC_SANITY_CHECK_SAMPLES 4000 // 1/4s at 16kHz
void printMicSanityCheck() {
  int16_t peakMin = 32767, peakMax = -32768;
  for (int i = 0; i < MIC_SANITY_CHECK_SAMPLES; i++) {
    int16_t sample = sampleMic();
    if (sample < peakMin) peakMin = sample;
    if (sample > peakMax) peakMax = sample;
  }
  Serial.printf("Mic sanity check: min=%d max=%d (expect well inside +-32767 at rest, "
                "swinging noticeably wider when you talk at it)\n", peakMin, peakMax);
}

void setup() {
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(RECORD_CLAP_BUTTON_PIN, INPUT_PULLUP);
  pinMode(RECORD_NOTCLAP_BUTTON_PIN, INPUT_PULLUP);
  pinMode(DISARM_BUTTON_PIN, INPUT_PULLUP);

  pixel.begin();

  ledcSetup(BUZZER_LEDC_CH, BUZZER_PWM_HZ, BUZZER_PWM_BITS);
  ledcAttachPin(BUZZER_PIN, BUZZER_LEDC_CH);
  ledcWrite(BUZZER_LEDC_CH, 0);
  sampleTimer = timerBegin(0, 80, true); // 80 MHz / 80 = 1 MHz tick
  timerAttachInterrupt(sampleTimer, &onSampleTimer, true);
  timerAlarmWrite(sampleTimer, 1000000 / WORD_SAMPLE_RATE, true);
  timerAlarmEnable(sampleTimer);

  setupI2sMic();
  printMicSanityCheck();
  setupEspNow();
  playStartupAnimation();
}

void loop() {
  // Four buttons: button 1 arms (starts listening for a clap); button 2
  // records a labeled "clap" reference clip (positive examples); button 3
  // records a "not clap" reference clip (ambient noise / stuff to ignore);
  // button 4 disarms (stops listening, and silences an active alarm).
  if (armButton.pressedEdge(BUTTON_PIN)) {
    listening = true;
    Serial.println("Listening for a clap...");
  }
  if (recordClapButton.pressedEdge(RECORD_CLAP_BUTTON_PIN)) performClipCapture("clap");
  if (recordNotClapButton.pressedEdge(RECORD_NOTCLAP_BUTTON_PIN)) performClipCapture("not_clap");
  if (disarmButton.pressedEdge(DISARM_BUTTON_PIN)) {
    listening = false;
    latched = false;
    Serial.println("Disarmed");
  }

  // A satellite's own on/off button should be able to bring this board
  // back in sync too, not just the other way around.
  if (hasPendingRemoteUpdate) {
    hasPendingRemoteUpdate = false;
    if (pendingRemoteLatched != latched) {
      latched = pendingRemoteLatched;
      if (!latched) listening = false; // match the local disarm button's full reset
      Serial.printf("ESP-NOW recv -> remote set alarm %s\n", latched ? "ON" : "OFF");
      if (latched) beginAlarmRing();
    }
  }

  // The clap detector's thresholds haven't been tuned at all yet for the
  // new I2S mic (a completely different signal source from the old analog
  // preamp) - expect false triggers until ENERGY_MIN_THRESHOLD etc. are
  // retuned against real readings. "Clap" prints whenever it fires,
  // whether or not currently listening, so you can see that happening.
  if (captureAndCheckForClap()) {
    Serial.println("Clap");
    if (listening) {
      latched = true;
      beginAlarmRing();
    }
  }

  if (!latched) wordPlaying = false; // disarming cuts the speech

  updateEspNowAlarmState();

  // Alarm state: the whole ring blinks red. Otherwise, the rest-mode
  // rainbow cycle - just "board is alive and not currently measuring
  // something," not specifically armed vs. disarmed.
  if (latched) updateAlarmRing();
  else updateRestRing();

  unsigned long now = millis();
  if (now - lastToggle >= BLINK_INTERVAL_MS) {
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
