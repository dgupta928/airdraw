// emg.h: MyoWare 2.0 envelope reading, normalized squeeze 0..1, calibration
#pragma once
#include <Arduino.h>

namespace emg {
void  begin();          // load saved min/max
void  update();         // call often; runs the calibration state machine too
float squeeze();        // 0 (relaxed) .. 1 (full squeeze)
int   raw();            // smoothed ADC value
int   base();            // tracked relaxed baseline
bool  ok();             // false when the signal looks like a floating pin (no electrodes)
void  startCalibration();   // relax 2 s, then squeeze 2 s (non-blocking)
bool  calibrating();
void  printBatch(const char* phase);   // one line of raw stats for the guided test
}
