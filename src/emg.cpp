// ============================================================================
// emg.cpp - muscle sensor (MyoWare 2.0, ENV output on GPIO 4)
//
// Turns the MyoWare's analog voltage into a "squeeze" number from 0 to 1:
//
//   squeeze = (signal - relaxed baseline) / range
//
//   signal:   the ADC reading after the hum filter (see update())
//   baseline: what the signal reads when you're relaxed. Tracked automatically
//             (drops fast, rises slowly) so the gel pads drifting over minutes
//             doesn't turn into fake squeezes.
//   range:    how far above relaxed a normal fist goes. Default 1500 counts,
//             "Calibrate squeeze" measures it for your arm and saves it.
//
// The page decides when the pen is down using two levels (hysteresis): the pen
// goes down above one level and only lifts below a lower one, so it doesn't
// flicker on and off right at the edge.
// ============================================================================
#include "emg.h"
#include "config.h"
#include "buzzer.h"
#include <Preferences.h>
#include <algorithm>

namespace {
float smoothed = 0;            // ADC after the 33 ms hum filter
float baseline = 0;            // relaxed level
float range = EMG_DEFAULT_RANGE;
float spread = 0;              // how much the quick reads disagree (a floating, unplugged pin is very noisy)
uint32_t lastUnsaturated = 0;
uint32_t lastMs = 0;
float bMean = 0, bMin = 0, bMax = 0, bSd = 0;   // last batch of reads, for the guided test log

enum CalState { IDLE, RELAX, SQUEEZE };
CalState cal = IDLE;
uint32_t calStart = 0;
float relaxSum = 0; int relaxN = 0; float squeezePeak = 0;
// Squeeze-phase samples (one every 8 ms) so calibration can use a typical fist, not a one-off spike
constexpr int CAL_MAX = 300;
float calBuf[CAL_MAX]; int calN = 0; uint32_t lastCalSample = 0;
}  // namespace

namespace emg {

// Set up the ADC and load the saved squeeze range (ignores a bad saved value)
void begin() {
  analogReadResolution(12);
  Preferences p; p.begin("airdraw", false);
  range = p.getFloat("emgRange", EMG_DEFAULT_RANGE);
  p.end();
  if (range < EMG_MIN_RANGE) range = EMG_DEFAULT_RANGE;
  smoothed = baseline = analogRead(PIN_EMG);
  lastUnsaturated = lastMs = millis();
  Serial.printf("EMG: squeeze range %.0f counts above relaxed\n", range);
}

void update() {
  // One sample per millisecond (each the average of 4 quick reads), then the average of the last
  // 33 ms. 33 ms is exactly 2 cycles of 60 Hz wall power, so the mains hum that rides on the
  // signal (worst when the laptop is plugged in) cancels out instead of making the number jump
  // by hundreds between readings. Before, all 16 reads happened within 0.2 ms, which can't cancel it.
  static uint32_t lastSampleUs = 0;
  static float ring[EMG_RING] = {0};
  static int ringI = 0;
  static float ringSum = 0;
  static bool ringFull = false;
  uint32_t us = micros();
  if (us - lastSampleUs < 1000) return;
  lastSampleUs = us;

  float sum = 0, sumSq = 0, mn = 4095, mx = 0;
  for (int i = 0; i < EMG_SAMPLES; i++) {
    float v = analogRead(PIN_EMG);
    sum += v; sumSq += v * v; mn = fminf(mn, v); mx = fmaxf(mx, v);
  }
  float mean = sum / EMG_SAMPLES;
  float sd = sqrtf(fmaxf(0, sumSq / EMG_SAMPLES - mean * mean));
  bMean = mean; bMin = mn; bMax = mx; bSd = sd;

  if (!ringFull) {   // first fill: start from the current level
    for (int i = 0; i < EMG_RING; i++) ring[i] = mean;
    ringSum = mean * EMG_RING; ringFull = true;
  }
  ringSum += mean - ring[ringI];
  ring[ringI] = mean;
  ringI = (ringI + 1) % EMG_RING;
  smoothed = ringSum / EMG_RING;
  spread = 0.01f * sd + 0.99f * spread;
  if (smoothed < EMG_SATURATED) lastUnsaturated = millis();

  // Baseline tracker (time based, so it doesn't depend on loop speed)
  uint32_t now = millis();
  float dt = (now - lastMs) / 1000.0f;
  lastMs = now;
  // While you're squeezing (above ~10% of range) the baseline only follows the signal down, never up,
  // so holding a fist for a long stroke doesn't slowly turn into "relaxed".
  // Safety: after 20 s of nonstop "squeeze" it's more likely the pads drifted, so tracking resumes.
  static uint32_t squeezeSince = 0;
  bool squeezing = smoothed - baseline > 0.1f * range;
  if (!squeezing) squeezeSince = now;
  bool freeze = squeezing && now - squeezeSince < 20000;
  if (cal == IDLE && dt > 0 && !(freeze && smoothed > baseline)) {
    float tau = smoothed < baseline ? EMG_BASE_FALL_S : EMG_BASE_RISE_S;
    baseline += (smoothed - baseline) * fminf(1.0f, dt / tau);
  }

  // Calibration state machine (driven from the web app)
  if (cal == RELAX) {
    relaxSum += smoothed; relaxN++;
    if (now - calStart > EMG_CAL_PHASE_MS) {
      cal = SQUEEZE; calStart = now; squeezePeak = 0;
      buzzer::chirp(3000, 150);   // "now squeeze"
    }
  } else if (cal == SQUEEZE) {
    squeezePeak = fmaxf(squeezePeak, smoothed);
    if (now - lastCalSample >= 8 && calN < CAL_MAX) { calBuf[calN++] = smoothed; lastCalSample = now; }
    if (now - calStart > EMG_CAL_PHASE_MS) {
      float relaxed = relaxN ? relaxSum / relaxN : baseline;
      // Full squeeze = the 70th percentile of the fist phase: a normal fist, not the single hardest spike
      std::sort(calBuf, calBuf + calN);
      float fist = calN ? calBuf[(int)(calN * 0.7f)] : squeezePeak;
      float newRange = fist - relaxed;
      if (newRange > EMG_MIN_RANGE) {
        range = newRange; baseline = relaxed;
        Preferences p; p.begin("airdraw", false); p.putFloat("emgRange", range); p.end();
        buzzer::chirp(2000, 80);
      } else {
        buzzer::chirp(800, 300);   // low tone = squeeze wasn't strong enough, nothing changed
      }
      Serial.printf("EMG cal: relaxed %.0f fist %.0f peak %.0f -> range %.0f (%s)\n", relaxed, fist, squeezePeak, range,
                    newRange > EMG_MIN_RANGE ? "saved" : "rejected");
      cal = IDLE;
    }
  }
}

// squeeze = how far above relaxed, as a fraction of a normal fist (0 to 1)
float squeeze() { return constrain((smoothed - baseline) / range, 0.0f, 1.0f); }
int   raw()     { return (int)smoothed; }
int   base()    { return (int)baseline; }
// "No sensor" only for clearly broken signals: a floating (very noisy) pin or stuck at the top.
// Normal squeeze swings never trip this.
bool  ok()      { return spread < EMG_NOISE_LIMIT && millis() - lastUnsaturated < EMG_SATURATED_MS; }
bool  calibrating() { return cal != IDLE; }
// One line of raw stats for the guided muscle test
void  printBatch(const char* phase) {
  Serial.printf("G %s %lu mean %.0f min %.0f max %.0f sd %.0f smooth %.0f base %.0f spread %.0f\n",
                phase, (unsigned long)millis(), bMean, bMin, bMax, bSd, smoothed, baseline, spread);
}

// Calibrate squeeze (button on the page): relax 2 s, high beep, fist 2 s.
// The state machine in update() does the rest.
void startCalibration() {
  cal = RELAX; calStart = millis(); relaxSum = 0; relaxN = 0; calN = 0;
  buzzer::chirp(1500, 150);   // "relax"
}
}  // namespace emg
