#include <Arduino.h>
#include <arduinoFFT.h>
#include <Adafruit_NeoPixel.h>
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

// --- Status NeoPixel ------------------------------------------------------
// One pixel, replacing the old plain "armed" LED (was GPIO4) and recording
// LED (was also GPIO17, now shared with this). This module's data order is
// RGB, not the usual NeoPixel GRB, hence NEO_RGB below.
#define NEOPIXEL_PIN 17
#define IDLE_BLINK_MS 250 // on/off period while waiting; each "on" steps to the next rainbow hue
Adafruit_NeoPixel pixel(1, NEOPIXEL_PIN, NEO_RGB + NEO_KHZ800);

uint16_t idleHue = 0;
bool idlePixelOn = false;
unsigned long lastIdleBlink = 0;

void setPixelIdle() { // call once right before returning to the waiting state
  idlePixelOn = false;
  lastIdleBlink = millis();
  pixel.setPixelColor(0, 0);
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

// The clap detector turns this on; the arm button is now only how you turn it
// back off, not how you start it.
bool latched = false;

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
  pixel.setPixelColor(0, pixel.Color(0, 255, 0)); // green: recording a test sound
  pixel.show();

  uint32_t totalSamples = CAPTURE_PRE_SAMPLES + CAPTURE_POST_SAMPLES;
  Serial.printf("CLIP label=%s rate=%d samples=%u\n", label, FFT_SAMPLE_RATE, totalSamples);

  // Oldest sample in the ring is the one about to be overwritten next.
  for (uint32_t i = 0; i < CAPTURE_PRE_SAMPLES; i++) {
    uint32_t idx = (ringWriteIndex + i) % CAPTURE_PRE_SAMPLES;
    Serial.println(preTriggerRing[idx]);
  }

  const uint32_t sampleIntervalUs = 1000000UL / FFT_SAMPLE_RATE;
  uint32_t nextSampleTime = micros();
  for (uint32_t i = 0; i < CAPTURE_POST_SAMPLES; i++) {
    while ((int32_t)(micros() - nextSampleTime) < 0) {}
    int raw = sampleMic();
    nextSampleTime += sampleIntervalUs;
    Serial.println((int16_t)constrain((raw - 2048) * 16, -32768, 32767));
  }

  Serial.println("END");
  setPixelIdle();
}

// Samples for GAIN_CHECK_MS, tracking the raw min/max, and prints a verdict
// on whether the preamp's gain needs to go up or down. Blocks for about
// GAIN_CHECK_MS while it samples.
void performGainCheck() {
  pixel.setPixelColor(0, pixel.Color(255, 0, 0)); // red: recording the gain check
  pixel.show();
  Serial.println("Gain check: make noise near the mic for the next 1s...");

  int peakMin = ADC_MAX_COUNT, peakMax = 0;
  const uint32_t sampleIntervalUs = 1000000UL / FFT_SAMPLE_RATE;
  uint32_t nextSampleTime = micros();
  for (uint32_t i = 0; i < GAIN_CHECK_SAMPLES; i++) {
    while ((int32_t)(micros() - nextSampleTime) < 0) {}
    int raw = sampleMic();
    if (raw < peakMin) peakMin = raw;
    if (raw > peakMax) peakMax = raw;
    nextSampleTime += sampleIntervalUs;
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

  setPixelIdle();
}

void setup() {
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(CAPTURE_CLAP_BUTTON_PIN, INPUT_PULLUP);
  pinMode(CAPTURE_NOTCLAP_BUTTON_PIN, INPUT_PULLUP);

  pixel.begin();
  setPixelIdle();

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
}

void loop() {
  // The arm button can only disarm - only a detected clap arms it. It also
  // runs the mic gain check, which is a no-op for arming either way.
  if (armButton.pressedEdge(BUTTON_PIN)) {
    latched = false;
    performGainCheck();
  }

  // Clip capture takes priority over a blink/detection cycle so the recorded
  // audio starts right at the button press, not up to 16ms late.
  if (clapButton.pressedEdge(CAPTURE_CLAP_BUTTON_PIN)) performClipCapture("clap");
  if (notClapButton.pressedEdge(CAPTURE_NOTCLAP_BUTTON_PIN)) performClipCapture("not_clap");

  if (captureAndCheckForClap()) latched = true;

  if (!latched) wordPlaying = false; // disarming cuts the speech

  // Waiting-state indicator: blink on/off every IDLE_BLINK_MS, stepping to the
  // next rainbow hue each time it turns on. No longer shows armed vs.
  // disarmed - just "board is alive and not currently recording something."
  unsigned long nowBlink = millis();
  if (nowBlink - lastIdleBlink >= IDLE_BLINK_MS) {
    lastIdleBlink = nowBlink;
    idlePixelOn = !idlePixelOn;
    if (idlePixelOn) {
      pixel.setPixelColor(0, pixel.ColorHSV(idleHue));
      idleHue += 65536 / 12; // 12 steps around the wheel before it repeats
    } else {
      pixel.setPixelColor(0, 0);
    }
    pixel.show();
  }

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
