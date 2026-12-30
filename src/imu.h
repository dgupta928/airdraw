// imu.h: MPU-6050 via raw I2C register reads, complementary filter for pitch/roll
#pragma once
#include <Arduino.h>

namespace imu {
bool  begin();               // wake sensor, set filter/ranges; false if not found
void  calibrateGyro();       // average gyro while still -> bias (blocking, GYRO_CAL_MS)
void  update();              // call often; integrates gyro + accel
void  setNeutral();          // current orientation becomes 0/0
float pitch();               // degrees, relative to neutral
float roll();                // degrees, relative to neutral
bool  ok();
uint32_t sampleCount();   // total IMU samples (for measuring rate)
float yawRate();     // deg/s, hand sweeping left/right (air mouse X), rotation around vertical
float pitchRate();   // deg/s, hand sweeping up/down   (air mouse Y)
float yawAngle();    // degrees, running total of left/right sweep (air mouse)
float pitchAngle();  // degrees, running total of up/down sweep (air mouse)
void  learnStart(char axis);   // 'x' or 'y': start integrating a Set directions move
float learnStop();             // finish it, returns degrees turned (axis saved if big enough)
void  debugPrint();  // one line: raw gyro, up vector, sweep rates
}
