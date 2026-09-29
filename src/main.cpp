#include <Arduino.h>
#include <arduinoFFT.h>
#include "words.h"

#define LED_PIN 7
#define POT_PIN 6 // ADC1_CH5
#define BUTTON_PIN 5 // button to GND, uses internal pull-up
#define LED2_PIN 4   // follows the latched button state
#define BUZZER_PIN 3 // passive buzzer module I/O pin, driven by LEDC PWM
#define MIC_AOUT_PIN 8 // HW-485 mic's analog output (ADC1_CH7), not its DOUT pin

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
// than trusting the sensor board's built-in threshold comparator. A clap is a
// short, broadband, sudden burst of energy - quite different from a sustained
// tone or a hum - so three features tell it apart from other loud sounds:
//   1. energy      - is it loud at all? (rejects background noise)
//   2. flatness    - is the sound broadband, not one dominant pitch? (rejects
//                    tones, buzzes, hums, and most sustained speech)
//   3. onsetRatio  - did it appear suddenly, versus rising gradually? (rejects
//                    something that's just been getting louder, like music)
// All three must pass for a window to count as a clap. Tune the thresholds
// below against the live feature prints on serial - clap, talk, and make
// background noise near the mic, watch the numbers, and set the thresholds
// just above what background/talking reaches and just below what claps reach.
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

// The clap detector turns this on; the button is now only how you turn it back
// off, not how you start it.
bool latched = false;
bool lastButtonReading = HIGH;     // raw reading from the previous loop
bool stableButtonState = HIGH;     // debounced state
unsigned long lastButtonChange = 0;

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

// Captures one window from the mic and returns true if it looks like a clap.
// Blocks for about FFT_SAMPLES / FFT_SAMPLE_RATE seconds (16ms at the defaults)
// while it samples - short enough not to hurt the blink/button responsiveness.
bool captureAndCheckForClap() {
  const uint32_t sampleIntervalUs = 1000000UL / FFT_SAMPLE_RATE;
  uint32_t nextSampleTime = micros();
  for (int i = 0; i < FFT_SAMPLES; i++) {
    while ((int32_t)(micros() - nextSampleTime) < 0) {} // wait until this sample is due
    vReal[i] = (double)analogRead(MIC_AOUT_PIN);
    vImag[i] = 0.0;
    nextSampleTime += sampleIntervalUs;
  }

  // Remove the mic board's DC bias so the FFT sees only the AC waveform.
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

void setup() {
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  pinMode(LED2_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  ledcSetup(BUZZER_LEDC_CH, BUZZER_PWM_HZ, BUZZER_PWM_BITS);
  ledcAttachPin(BUZZER_PIN, BUZZER_LEDC_CH);
  ledcWrite(BUZZER_LEDC_CH, 0);
  sampleTimer = timerBegin(0, 80, true); // 80 MHz / 80 = 1 MHz tick
  timerAttachInterrupt(sampleTimer, &onSampleTimer, true);
  timerAlarmWrite(sampleTimer, 1000000 / WORD_SAMPLE_RATE, true);
  timerAlarmEnable(sampleTimer);

  analogReadResolution(12);
  smoothedPot = analogRead(POT_PIN) / 4095.0f;
}

void loop() {
  // Pressed pulls the pin to GND (LOW) because of the pull-up.
  // Debounce, then turn the latch off on each press. The button can no longer
  // turn it on - only a detected clap does that now.
  bool reading = digitalRead(BUTTON_PIN);
  if (reading != lastButtonReading) lastButtonChange = millis();
  lastButtonReading = reading;
  if (millis() - lastButtonChange >= DEBOUNCE_MS && reading != stableButtonState) {
    stableButtonState = reading;
    if (stableButtonState == LOW) latched = false;
  }

  if (captureAndCheckForClap()) latched = true;

  digitalWrite(LED2_PIN, latched);
  if (!latched) wordPlaying = false; // turning the button off cuts the speech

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
