// buzzer.h: passive buzzer with a continuous "wall" tone and short chirps on top
#pragma once
#include <Arduino.h>

namespace buzzer {
void begin();
void setContinuous(bool on);        // wall buzz from the web app
void chirp(int hz, uint32_t ms, int hz2 = 0, uint32_t ms2 = 0);   // short beep, optionally followed by a second note
void update();                      // call every loop
}
