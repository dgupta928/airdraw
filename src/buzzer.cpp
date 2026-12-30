// ============================================================================
// buzzer.cpp - passive buzzer on GPIO 7
//
// One output, two sources:
//   - the wall buzz: a steady tone that stays on while the cursor is pushing
//     into the edge of the board (the page turns it on and off)
//   - chirps: short beeps for feedback (button, colors, calibration).
//     A chirp can have a second note after it (used for the "confirm" sound).
// A chirp wins while it plays, then the wall tone (or silence) comes back.
// ============================================================================
#include "buzzer.h"
#include "config.h"

namespace {
bool wallOn = false;
bool chirping = false;
uint32_t chirpUntil = 0;
int nextHz = 0; uint32_t nextMs = 0;   // optional second note
int outHz = 0;   // what the pin is currently playing (0 = silent)

// Only touch the pin when the pitch actually changes (calling tone() again
// every loop would restart the sound and make it click)
void play(int hz) {
  if (hz == outHz) return;
  if (hz) tone(PIN_BUZZER, hz); else noTone(PIN_BUZZER);
  outHz = hz;
}
}  // namespace

namespace buzzer {
void begin() { pinMode(PIN_BUZZER, OUTPUT); }
void setContinuous(bool on) { wallOn = on; }

// Short beep at hz for ms, optionally followed by hz2 for ms2
void chirp(int hz, uint32_t ms, int hz2, uint32_t ms2) {
  nextHz = hz2; nextMs = ms2;
  outHz = -1;          // force play() to retrigger
  play(hz);
  chirping = true;
  chirpUntil = millis() + ms;
}

// Call every loop: ends chirps on time, starts the second note, then goes back to the wall tone
void update() {
  if (chirping && (int32_t)(millis() - chirpUntil) < 0) return;
  if (chirping && nextHz) { int h = nextHz; nextHz = 0; chirp(h, nextMs); return; }
  if (chirping) { chirping = false; outHz = -1; }
  play(wallOn ? BUZZ_HZ : 0);
}
}  // namespace buzzer
