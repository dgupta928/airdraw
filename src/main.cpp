// ============================================================================
// main.cpp - AirDraw glove firmware (ESP32-S3)
//
// This is the "glue" file. It starts everything up and then runs one big loop
// that never blocks for long:
//   - reads the motion sensor (imu) and the muscle sensor (emg)
//   - handles the glove button (tap = eraser, double tap = next color,
//     hold = color wheel)
//   - takes commands that came in from the web page (net)
//   - sends one JSON frame with all the sensor data to the page 50 times a second
//
// Hardware: ESP32-S3 + MPU-6050 (motion) + MyoWare 2.0 (squeeze)
//           + push button (eraser / color) + passive buzzer (feedback)
// To use it: join the WiFi "AirDraw" and open http://192.168.4.1
// ============================================================================
#include <Arduino.h>
#include "config.h"
#include "imu.h"
#include "emg.h"
#include "buzzer.h"
#include "net.h"

bool eraser = false;    // true = the pen erases instead of drawing
int colorIdx = 0;   // index into the page's palette (same order as PALETTE in app.js)

// Each color gets its own note (C major scale) so you can hear which one you picked.
const int COLOR_TONES[PALETTE_SIZE] = {523, 587, 659, 698, 784, 880, 988, 1047};

// Switch to palette color i (wraps around, so -1 means the last color).
// Also turns the eraser off and plays that color's note.
void setColor(int i) {
  colorIdx = (i + PALETTE_SIZE) % PALETTE_SIZE;
  eraser = false;                                   // picking a color means you want to draw
  buzzer::chirp(COLOR_TONES[colorIdx], 120);
  Serial.printf("Color -> %d\n", colorIdx);
}

// Button gestures:
//   single press -> toggle eraser (waits DOUBLE_MS to make sure it isn't a double press)
//   double press -> next color
//   hold 0.5 s   -> color wheel opens on the page. Point at a color, release to pick (the page sends the pick back).
//
// How it works: the button is debounced first (the reading has to stay the same
// for DEBOUNCE_MS before we believe it). On a release we don't know yet if it
// was a single or a double press, so we set waitingSecond and start a timer.
// If another release comes within DOUBLE_MS it was a double press. If the timer
// runs out it was a single press. Holding past WHEEL_MS opens the wheel instead,
// and the release then belongs to the wheel (the page picks the color).
bool buttonHeld = false, wheelOpen = false;
void updateButton() {
  static bool stable = HIGH, lastRead = HIGH;
  static uint32_t changedAt = 0, downAt = 0, releasedAt = 0;
  static bool waitingSecond = false;
  uint32_t t = millis();
  bool now = digitalRead(PIN_BUTTON);
  if (now != lastRead) { lastRead = now; changedAt = t; }

  if (t - changedAt > DEBOUNCE_MS && now != stable) {
    stable = now;
    if (stable == LOW) {                       // pressed
      downAt = t; buttonHeld = true;
    } else {                                   // released
      buttonHeld = false;
      if (wheelOpen) {
        wheelOpen = false;                     // the page decides what was picked
      } else if (waitingSecond && t - releasedAt < DOUBLE_MS) {
        waitingSecond = false;
        setColor(colorIdx + 1);                // double press
      } else {
        waitingSecond = true; releasedAt = t;  // maybe the first of two
      }
    }
  }
  if (stable == LOW && !wheelOpen && t - downAt > WHEEL_MS) {   // held down: open the wheel
    wheelOpen = true; waitingSecond = false;
    buzzer::chirp(1800, 15);                   // soft tick
    Serial.println("Button: color wheel open");
  }
  if (waitingSecond && stable == HIGH && t - releasedAt > DOUBLE_MS) {   // it was a single press
    waitingSecond = false;
    eraser = !eraser;
    buzzer::chirp(eraser ? CHIRP_HZ : CHIRP_HZ - 600, 40);
    Serial.printf("Button: eraser %s\n", eraser ? "ON" : "off");
  }
}

// Guided muscle test (send 'g' over serial): beeps tell you what to do, raw stats print at ~50 Hz.
// We used this to debug the MyoWare (see which numbers you get relaxed vs squeezing vs pads off).
//   long low beep: relax 6 s | high beep: squeeze and hold 3 s | low beep: relax 3 s (x3)
//   relax 5 s | two beeps: peel the pads off 8 s | three beeps: done
struct Step { const char* name; uint32_t ms; int hz; };
const Step GUIDE[] = {
  {"relax0", 6000, 600}, {"squeeze1", 3000, 2400}, {"relax1", 3000, 900}, {"squeeze2", 3000, 2400}, {"relax2", 3000, 900},
  {"squeeze3", 3000, 2400}, {"relax3", 5000, 900}, {"padsoff", 8000, 1500}, {"end", 0, 0},
};
int guideStep = -1; uint32_t guideAt = 0;
// Moves the guided test to the next step when the current one's time is up,
// beeps for the new step, and prints one line of EMG stats every 20 ms.
void updateGuide() {
  if (guideStep < 0) return;
  uint32_t t = millis();
  if (t - guideAt >= GUIDE[guideStep].ms) {
    guideStep++; guideAt = t;
    const Step& s = GUIDE[guideStep];
    if (!s.ms) { buzzer::chirp(2000, 80, 2600, 80); Serial.println("G done"); guideStep = -1; return; }
    if (!strcmp(s.name, "padsoff")) buzzer::chirp(1500, 100, 1500, 100); else buzzer::chirp(s.hz, s.name[0] == 'r' && guideStep == 0 ? 500 : 150);
  }
  static uint32_t lastP = 0;
  if (t - lastP >= 20) {
    lastP = t; emg::printBatch(GUIDE[guideStep].name);
  }
}

// Runs once at power up. The board has to be held still during calibrateGyro()
// (about 2 s) because that's when it measures the gyro's zero point.
void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\n=== AirDraw ===");
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  buzzer::begin();
  neopixelWrite(PIN_RGB, 30, 20, 0);   // amber = calibrating

  Serial.println(imu::begin() ? "IMU: MPU-6050 OK" : "IMU: MPU-6050 NOT FOUND");
  Serial.println("IMU: hold still...");
  imu::calibrateGyro();
  buzzer::chirp(2000, 120);   // "done, you can move"

  emg::begin();
  net::begin();
  neopixelWrite(PIN_RGB, 0, 25, 0);    // green = ready
}

// Runs over and over, thousands of times a second. Nothing in here waits around,
// so the motion sensor still gets read about 200 times a second.
void loop() {
  imu::update();
  emg::update();
  updateButton();
  int req = net::takeColorRequest();   // a swatch clicked on the page
  if (req >= 0) { colorIdx = req % PALETTE_SIZE; eraser = false; }
  int lrn = net::takeLearn();         // Set directions on the page
  if (lrn == 'x' || lrn == 'y') imu::learnStart((char)lrn);
  else if (lrn == 's') { char b[48]; snprintf(b, sizeof b, "{\"learned\":%.1f}", imu::learnStop()); net::sendText(b); }
  int hov = net::takeWheelHover();     // pointing at a new slice of the wheel: play its note
  if (hov >= 0) buzzer::chirp(COLOR_TONES[hov % PALETTE_SIZE], 60);
  int pick = net::takeWheelPick();     // released on the wheel: -2 = cancelled
  if (pick >= 0) {
    setColor(pick);
    buzzer::chirp(COLOR_TONES[colorIdx], 90, COLOR_TONES[colorIdx] * 2, 120);   // confirm: note, then an octave up
  } else if (pick == -2) buzzer::chirp(440, 80);
  buzzer::update();
  net::update();

  // Serial 'd' toggles a 20 Hz motion debug log (raw gyro, up vector, sweep rates)
  static bool debugMotion = false;
  static uint32_t lastDebug = 0;
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == 'd') debugMotion = !debugMotion;
    if (ch == 'g') { guideStep = 0; guideAt = millis(); buzzer::chirp(600, 500); Serial.println("G start"); }
  }
  updateGuide();
  if (debugMotion && millis() - lastDebug >= 50) { lastDebug = millis(); imu::debugPrint(); }

  // Send one frame to the page every BROADCAST_MS (20 ms = 50 Hz)
  static uint32_t lastSend = 0, lastLog = 0;
  if (millis() - lastSend >= BROADCAST_MS) {
    lastSend = millis();
    net::broadcast(imu::pitch(), imu::roll(), emg::squeeze(), emg::raw(), eraser, emg::ok(), colorIdx, buttonHeld, wheelOpen);
  }
  if (!debugMotion && guideStep < 0 && millis() - lastLog >= 1000) {   // 1 Hz serial status for debugging
    lastLog = millis();
    static uint32_t prevImu = 0, prevSent = 0, prevDrop = 0;
    uint32_t imuN = imu::sampleCount(), sent = net::framesSent(), drop = net::framesDropped();
    Serial.printf("pitch %+6.1f roll %+6.1f sweepLR %+6.1f UD %+6.1f total %+.1f %+.1f | emg raw %4d base %4d sq %.2f %s | eraser %d | clients %d | imu %luHz ws %lu/s dropped %lu\n",
                  imu::pitch(), imu::roll(), imu::yawRate(), imu::pitchRate(), imu::yawAngle(), imu::pitchAngle(), emg::raw(), emg::base(), emg::squeeze(), emg::ok() ? "ok" : "NO SENSOR",
                  eraser, net::clients(), (unsigned long)(imuN - prevImu), (unsigned long)(sent - prevSent), (unsigned long)(drop - prevDrop));
    prevImu = imuN; prevSent = sent; prevDrop = drop;
  }
}
