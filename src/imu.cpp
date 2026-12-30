// ============================================================================
// imu.cpp - motion sensor (MPU-6050)
//
// We talk to the MPU-6050 directly over I2C instead of using a library, so we
// can see every register we set. This file does three jobs:
//   1. Gyro bias calibration: the gyro never reads exactly 0 when still (ours
//      reads about 47 deg/s on one axis!). We average it for 2 s at boot while
//      the glove is still and subtract that from every reading after.
//   2. Pitch/roll angles for Direct mode, using a complementary filter
//      (mostly gyro because it's smooth, a little accelerometer so it can't drift).
//   3. Air mouse: how far the hand turned left/right and up/down, added up
//      on the board ~200 times a second so no motion gets lost over WiFi.
// ============================================================================
#include "imu.h"
#include "config.h"
#include <Wire.h>
#include <Preferences.h>

namespace {
bool  found = false;
float bias[3] = {0, 0, 0};          // gyro bias, deg/s
float pitchDeg = 0, rollDeg = 0;    // filtered absolute angles
float outPitch = 0, outRoll = 0;    // low-passed angles that we report
float pitch0 = 0, roll0 = 0;        // neutral offsets
uint32_t lastUs = 0;
uint32_t samples = 0;               // for measuring the real sample rate
float yawRateF = 0, pitchRateF = 0; // hand sweep rates in deg/s (air mouse)
float up[3] = {0, 0, 1};            // gravity direction ("up") in the board's frame
float rightAxis[3] = {0, 1, 0};     // horizontal axis for up/down sweeps
float lastG[3] = {0, 0, 0};         // latest bias-corrected gyro, for debugging
float yawAcc = 0, pitchAcc = 0;     // air mouse: total sweep angle in degrees (dead zone applied)
float gravityG = 1.0f;              // measured |accel| at rest (MPU scale is rarely exactly 1 g)
// Learned air mouse axes (board frame, unit vectors), from "Set directions". When both are learned,
// cursor x = gyro . axisX and y = gyro . axisY, so it works however the board is mounted on the glove.
bool  haveX = false, haveY = false;
float axisX[3] = {0, 0, 0}, axisY[3] = {0, 0, 0};
int   learning = 0;                 // 0 = no, 'x' or 'y' = integrating the gyro for that axis
float learnAcc[3] = {0, 0, 0};

// Write one byte to one MPU-6050 register
void writeReg(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(reg); Wire.write(val);
  Wire.endTransmission();
}

// Reads accel (g) and raw gyro (deg/s, bias NOT removed). Registers 0x3B..0x48.
bool readRaw(float a[3], float g[3]) {
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(0x3B);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(MPU_ADDR, (uint8_t)14) != 14) return false;
  int16_t v[7];
  for (int i = 0; i < 7; i++) v[i] = (Wire.read() << 8) | Wire.read();   // v[3] = temperature
  for (int i = 0; i < 3; i++) {
    a[i] = v[i] / 16384.0f;     // +-2 g range
    g[i] = v[4 + i] / 131.0f;   // +-250 deg/s range
  }
  return true;
}

// Keep an angle in -180..180 so a flip from +179 to -179 is a 2 degree step, not 358
float wrap180(float a) { while (a > 180) a -= 360; while (a < -180) a += 360; return a; }

// Tilt angles from gravity alone (accelerometer). Noisy when moving but never drifts.
float accelPitch(const float a[3]) { return atan2f(-a[0], sqrtf(a[1] * a[1] + a[2] * a[2])) * RAD_TO_DEG; }
float accelRoll(const float a[3])  { return atan2f(a[1], a[2]) * RAD_TO_DEG; }

// Gyro bias calibration: average the gyro while the sensor is still. Whatever it
// reads when nothing is moving is its error (bias), so we subtract it later.
// Also grabs which way gravity points so the air mouse knows where "up" is.
void measureBias(uint32_t ms) {
  float sum[3] = {0, 0, 0}, a[3], g[3];
  int n = 0;
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    if (readRaw(a, g)) { for (int i = 0; i < 3; i++) sum[i] += g[i]; n++; }
    delay(2);
  }
  if (n) for (int i = 0; i < 3; i++) bias[i] = sum[i] / n;
  if (readRaw(a, g)) {
    gravityG = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    for (int i = 0; i < 3; i++) up[i] = a[i] / gravityG;
  }
  if (readRaw(a, g)) { pitchDeg = outPitch = accelPitch(a); rollDeg = outRoll = accelRoll(a); }
  lastUs = micros();
  Serial.printf("IMU: gyro bias %.2f %.2f %.2f deg/s (%d samples)\n", bias[0], bias[1], bias[2], n);
}
}  // namespace

namespace imu {

// Finds the sensor (retries a few times), sets its ranges and filter,
// and loads the saved neutral angles and Set directions axes from flash.
bool begin() {
  Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setClock(400000);   // 400 kHz: one read takes ~0.4 ms
  for (int tries = 0; tries < 5 && !found; tries++) {   // sensor can be slow right after power-up
    Wire.beginTransmission(MPU_ADDR);
    found = (Wire.endTransmission() == 0);
    if (!found) delay(100);
  }
  if (!found) {   // print what IS on the bus to help debug wiring
    Serial.print("IMU: I2C scan found:");
    for (uint8_t a = 1; a < 127; a++) { Wire.beginTransmission(a); if (Wire.endTransmission() == 0) Serial.printf(" 0x%02X", a); }
    Serial.println(" (end)");
    return false;
  }
  writeReg(0x6B, 0x01);   // PWR_MGMT_1: wake up, clock from gyro PLL (more stable)
  writeReg(0x1A, 0x02);   // CONFIG: ~94 Hz digital low-pass filter (~3 ms delay)
  writeReg(0x1B, 0x00);   // GYRO_CONFIG: +-250 deg/s
  writeReg(0x1C, 0x00);   // ACCEL_CONFIG: +-2 g
  delay(50);

  Preferences p; p.begin("airdraw", false);
  if (p.isKey("pitch0")) { pitch0 = p.getFloat("pitch0"); roll0 = p.getFloat("roll0"); }
  if (p.isKey("axX")) { p.getBytes("axX", axisX, sizeof axisX); haveX = true; }
  if (p.isKey("axY")) { p.getBytes("axY", axisY, sizeof axisY); haveY = true; }
  Serial.printf("IMU: air mouse axes %s\n", haveX && haveY ? "learned (Set directions)" : "default (gravity based)");
  p.end();
  return true;
}

void calibrateGyro() { if (found) measureBias(GYRO_CAL_MS); }

// Called every loop. Only does work every 5 ms (200 Hz). Each time it:
// reads the sensor, removes the bias, updates the angles, and adds this
// sample's turning to the air mouse totals.
void update() {
  if (!found) return;
  uint32_t now = micros();
  if (now - lastUs < IMU_PERIOD_US) return;   // steady 200 Hz
  float a[3], g[3];
  if (!readRaw(a, g)) return;
  float dt = (now - lastUs) / 1e6f;           // measured, not assumed
  lastUs = now;
  if (dt > 0.1f) return;                      // skip after a long pause
  samples++;

  // Remove bias. If we're clearly still, slowly track the bias (the MPU's bias drifts as it warms up).
  float gx = g[0] - bias[0], gy = g[1] - bias[1], gz = g[2] - bias[2];
  float aMag = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
  if (fabsf(gx) < STILL_GYRO_DPS && fabsf(gy) < STILL_GYRO_DPS && fabsf(gz) < STILL_GYRO_DPS && fabsf(aMag - gravityG) < 0.05f) {
    bias[0] += BIAS_TRACK * gx; bias[1] += BIAS_TRACK * gy; bias[2] += BIAS_TRACK * gz;
  }

  // Convert body rotation rates to pitch/roll rates. This matters when the board isn't flat:
  // ours is mounted upside down (roll ~180), where pitch rate = -gy. Using gy directly made
  // the gyro and accelerometer fight, which showed up as lag and wandering.
  float r = rollDeg * DEG_TO_RAD, pch = pitchDeg * DEG_TO_RAD;
  float rollRate  = gx + tanf(pch) * (sinf(r) * gy + cosf(r) * gz);
  float pitchRate = cosf(r) * gy - sinf(r) * gz;

  // Complementary filter, written as "gyro estimate + small nudge toward accel" so it works across +-180
  float pg = pitchDeg + pitchRate * dt, rg = rollDeg + rollRate * dt;
  pitchDeg = wrap180(pg + (1 - COMP_ALPHA) * wrap180(accelPitch(a) - pg));
  rollDeg  = wrap180(rg + (1 - COMP_ALPHA) * wrap180(accelRoll(a) - rg));

  // ---- Air mouse: mounting-independent sweep rates.
  // Keep a "which way is up" vector in the board's own frame: rotate it with the gyro, nudge it toward
  // the accelerometer. Then:
  //   left/right sweep = rotation around up      (gyro . up)
  //   up/down sweep    = rotation around "right" (gyro . right), right = up x forward, forward = board X axis
  // No angles involved, so it works the same whether the board is flat, upside down or on its side.
  {
    float w[3] = { gx * DEG_TO_RAD, gy * DEG_TO_RAD, gz * DEG_TO_RAD };
    float du[3] = { up[1] * w[2] - up[2] * w[1], up[2] * w[0] - up[0] * w[2], up[0] * w[1] - up[1] * w[0] };  // up x w
    for (int i = 0; i < 3; i++) up[i] += du[i] * dt + UP_TRUST_ACCEL * (a[i] / aMag - up[i]);
    float n = sqrtf(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
    for (int i = 0; i < 3; i++) up[i] /= n;

    float right[3] = { 0, up[2], -up[1] };   // up x (1,0,0)
    float rn = sqrtf(right[1] * right[1] + right[2] * right[2]);
    if (rn > 0.3f) { for (int i = 1; i < 3; i++) rightAxis[i] = right[i] / rn; rightAxis[0] = 0; }   // else keep last
    float yawRate   = gx * up[0] + gy * up[1] + gz * up[2];
    float pitchRate2 = gx * rightAxis[0] + gy * rightAxis[1] + gz * rightAxis[2];
    if (haveX && haveY) {
      // Learned axes. Y is made perpendicular to X so the two directions never mix.
      float d = axisY[0] * axisX[0] + axisY[1] * axisX[1] + axisY[2] * axisX[2];
      float yv[3] = { axisY[0] - d * axisX[0], axisY[1] - d * axisX[1], axisY[2] - d * axisX[2] };
      float yn = sqrtf(yv[0] * yv[0] + yv[1] * yv[1] + yv[2] * yv[2]);
      if (yn > 0.2f) {
        // Sign convention the page expects: moving right makes yaw go negative, moving up makes pitch go positive
        yawRate    = -(gx * axisX[0] + gy * axisX[1] + gz * axisX[2]);
        pitchRate2 = (gx * yv[0] + gy * yv[1] + gz * yv[2]) / yn;
      }
    }
    if (learning) { learnAcc[0] += gx * dt; learnAcc[1] += gy * dt; learnAcc[2] += gz * dt; }
    // Integrate here at ~170 Hz rather than in the browser at 50 Hz: no motion is lost between
    // WiFi packets, so quick flicks move the cursor exactly as far as the hand turned.
    // Angle accumulation: add (rate x time) every sample to get total degrees turned.
    // The dead zone throws away the slowest turning (< AIR_DEADZONE_DPS), which is
    // hand tremor or leftover gyro bias, so the cursor doesn't creep when you hold still.
    // The page only looks at how much these totals changed since the last frame.
    auto dz = [](float r) { float m = fabsf(r) - AIR_DEADZONE_DPS; return m > 0 ? copysignf(m, r) : 0.0f; };
    yawAcc   += dz(yawRate) * dt;
    pitchAcc += dz(pitchRate2) * dt;
    yawRateF   += 0.5f * (yawRate - yawRateF);       // light smoothing, ~10 ms
    pitchRateF += 0.5f * (pitchRate2 - pitchRateF);
    lastG[0] = gx; lastG[1] = gy; lastG[2] = gz;
  }

  outPitch = wrap180(outPitch + OUT_SMOOTH * wrap180(pitchDeg - outPitch));
  outRoll  = wrap180(outRoll  + OUT_SMOOTH * wrap180(rollDeg  - outRoll));
}

// Set directions: while the user makes one move (right, or up) we add up the
// gyro in the board's own frame. The direction of that total is the axis the
// hand turned around. Using it later means the cursor moves the right way no
// matter how the board is stuck on the glove.
void learnStart(char axis) { learning = axis; learnAcc[0] = learnAcc[1] = learnAcc[2] = 0; }

// Ends a learning move. Returns how many degrees the hand turned (too small = rejected, axis unchanged).
float learnStop() {
  char axis = learning; learning = 0;
  float m = sqrtf(learnAcc[0] * learnAcc[0] + learnAcc[1] * learnAcc[1] + learnAcc[2] * learnAcc[2]);
  if (m < 8 || (axis != 'x' && axis != 'y')) return m;
  float* ax = axis == 'x' ? axisX : axisY;
  for (int i = 0; i < 3; i++) ax[i] = learnAcc[i] / m;
  (axis == 'x' ? haveX : haveY) = true;
  Preferences p; p.begin("airdraw", false);
  p.putBytes(axis == 'x' ? "axX" : "axY", ax, 3 * sizeof(float));
  p.end();
  Serial.printf("IMU: learned %c axis %.2f %.2f %.2f (%.0f deg)\n", axis, ax[0], ax[1], ax[2], m);
  return m;
}

// Calibrate neutral: re-measure the gyro bias and make the current hand angle
// the center for Direct mode. Saved to flash so it survives a restart.
void setNeutral() {
  if (!found) return;
  measureBias(NEUTRAL_CAL_MS);   // also re-zero the gyro (user is holding still)
  pitch0 = outPitch; roll0 = outRoll;
  Preferences p; p.begin("airdraw", false);
  p.putFloat("pitch0", pitch0); p.putFloat("roll0", roll0);
  p.end();
}

// Getters used by main.cpp and net.cpp
float pitch() { return wrap180(outPitch - pitch0); }
float roll()  { return wrap180(outRoll - roll0); }
bool  ok()    { return found; }
uint32_t sampleCount() { return samples; }
float yawRate()   { return yawRateF; }
float yawAngle()  { return yawAcc; }
float pitchAngle(){ return pitchAcc; }
float pitchRate() { return pitchRateF; }
// Serial 'd' debug line: raw gyro, up vector, sweep rates
void debugPrint() {
  Serial.printf("gyro %+7.1f %+7.1f %+7.1f | up %+.2f %+.2f %+.2f | sweep LR %+7.1f UD %+7.1f\n",
                lastG[0], lastG[1], lastG[2], up[0], up[1], up[2], yawRateF, pitchRateF);
}
}  // namespace imu
