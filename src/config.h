// ============================================================================
// config.h - every pin number and tuning number for AirDraw in one place.
// If something feels off (too sensitive, too slow, etc.) this is the file to tweak.
// ============================================================================
#pragma once
#include <Arduino.h>

// ---- Pins (match the soldered perfboard) ----
constexpr int PIN_SDA    = 8;    // MPU-6050 SDA
constexpr int PIN_SCL    = 9;    // MPU-6050 SCL
constexpr int PIN_EMG    = 4;    // MyoWare 2.0 ENV output (ADC1)
constexpr int PIN_BUTTON = 15;   // 12 mm button to GND (internal pull-up)
constexpr int PIN_BUZZER = 7;    // passive buzzer, driven with tone()
constexpr int PIN_RGB    = 48;   // onboard RGB LED (status)

// ---- IMU ----
constexpr uint8_t MPU_ADDR      = 0x68;
constexpr uint32_t IMU_PERIOD_US = 5000;   // sample the IMU at a steady 200 Hz
constexpr float   COMP_ALPHA    = 0.98f;   // complementary filter: trust gyro 98%, accel 2% (0.25 s time constant at 200 Hz)
constexpr float   OUT_SMOOTH    = 0.35f;   // light low-pass on the output angles (~10 ms), kills jitter without lag
constexpr uint32_t GYRO_CAL_MS  = 2000;    // hold still this long at boot
constexpr uint32_t NEUTRAL_CAL_MS = 1000;  // re-measure gyro bias when "Calibrate neutral" is pressed
constexpr float   STILL_GYRO_DPS = 1.5f;   // below this (after bias) we treat the sensor as still...
constexpr float   BIAS_TRACK    = 0.0005f;  // ...and slowly nudge the bias toward the reading (fixes warm-up drift)

constexpr float   AIR_DEADZONE_DPS = 3.0f; // hand turning slower than this is ignored (tremor, breathing)
constexpr float   UP_TRUST_ACCEL = 0.01f;  // how hard the accelerometer pulls the 'up' vector each sample (200 Hz)

// ---- EMG ----
constexpr int   EMG_SAMPLES       = 4;      // analogRead()s averaged per 1 ms sample
constexpr int   EMG_RING          = 33;     // 33 x 1 ms = 2 cycles of 60 Hz mains: cancels the hum
constexpr int   EMG_DEFAULT_RANGE = 1500;   // counts above relaxed = full squeeze, until calibrated
constexpr int   EMG_MIN_RANGE     = 300;    // a calibration with less squeeze-vs-relax difference is rejected
constexpr float EMG_NOISE_LIMIT   = 250.0f; // sample spread above this = floating pin
constexpr int   EMG_SATURATED     = 3400;   // stuck above this for EMG_SATURATED_MS = not on skin
constexpr uint32_t EMG_SATURATED_MS = 3000;
constexpr float EMG_BASE_FALL_S   = 0.3f;   // relaxed baseline follows the signal down quickly...
constexpr float EMG_BASE_RISE_S   = 15.0f;  // ...and up slowly, so pad contact drift doesn't read as a squeeze
constexpr uint32_t EMG_CAL_PHASE_MS = 2000; // relax 2 s, then squeeze 2 s

// ---- Button / buzzer ----
constexpr uint32_t DEBOUNCE_MS = 30;
constexpr uint32_t DOUBLE_MS   = 350;   // second press within this = double press
constexpr uint32_t WHEEL_MS    = 500;   // hold this long = open the color wheel
constexpr int      PALETTE_SIZE = 8;    // drawing colors, must match PALETTE in data/app.js
constexpr int BUZZ_HZ  = 2000;   // wall buzz
constexpr int CHIRP_HZ = 2600;   // button feedback

// ---- Network ----
constexpr const char* AP_SSID = "AirDraw";   // open network, page at http://192.168.4.1
constexpr uint32_t BROADCAST_MS = 20;        // 50 Hz to the web app
