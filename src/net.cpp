// ============================================================================
// net.cpp - WiFi and the live connection to the web page
//
// The glove makes its own WiFi network ("AirDraw", no password, no internet).
// The web app files (data/ folder) are stored in the board's flash (LittleFS)
// and served at http://192.168.4.1. After the page loads it opens a WebSocket
// at /ws, which stays open so both sides can send small JSON messages any time.
//
// Board -> page, every 20 ms (50 Hz), one JSON frame:
//   p, r      pitch and roll in degrees (Direct mode)
//   f, raw    squeeze 0..1 and the filtered ADC value
//   e         eraser on (1) or off (0)
//   emg_ok    false if the muscle sensor looks unplugged
//   cal       1 while Calibrate squeeze is running
//   t         board time in ms
//   yr, pr    how fast the hand is turning left/right and up/down (deg/s)
//   ya, pa    running totals of those turns (deg), used by Air mouse
//   c         color index, b = button held, w = color wheel open
//
// Page -> board, {"cmd": ...}:
//   ping (latency check, echoed back right away as {"pong": id}),
//   calibrate_neutral, calibrate_flex, buzz (wall tone on/off),
//   color (swatch clicked), hover / pick (color wheel), learn (Set directions)
// ============================================================================
#include "net.h"
#include "config.h"
#include "imu.h"
#include "emg.h"
#include "buzzer.h"
#include <WiFi.h>
#include <LittleFS.h>
#include <ESPAsyncWebServer.h>
#include <ArduinoJson.h>

namespace {
AsyncWebServer server(80);
AsyncWebSocket ws("/ws");

// Commands from the web app arrive here (runs on the network task, so keep it short)
volatile bool wantNeutral = false, wantFlexCal = false;
volatile int wantColor = -1, wantHover = -1, wantPick = -1, wantLearn = 0;
uint32_t sent = 0, dropped = 0;   // frame counters for the serial log

// Handles one message from the page. This runs on the WiFi task, not in loop(),
// so it only sets flags and main.cpp acts on them (keeps the timing safe).
void onMessage(AsyncWebSocketClient* c, const char* data, size_t len) {
  JsonDocument doc;
  if (deserializeJson(doc, data, len)) return;
  const char* cmd = doc["cmd"] | "";
  if (!strcmp(cmd, "ping")) {   // latency check: echo straight back, the page measures the round trip
    char buf[40]; snprintf(buf, sizeof buf, "{\"pong\":%ld}", (long)(doc["id"] | 0));
    c->text(buf);
    return;
  }
  if (!strcmp(cmd, "calibrate_neutral")) wantNeutral = true;
  else if (!strcmp(cmd, "calibrate_flex")) wantFlexCal = true;
  else if (!strcmp(cmd, "color")) wantColor = doc["i"] | 0;
  else if (!strcmp(cmd, "hover")) wantHover = doc["i"] | 0;
  else if (!strcmp(cmd, "learn")) { const char* a = doc["axis"] | ""; wantLearn = a[0] == 'x' ? 'x' : a[0] == 'y' ? 'y' : 's'; }
  else if (!strcmp(cmd, "pick")) { int i = doc["i"] | -2; wantPick = i < 0 ? -2 : i; }
  else if (!strcmp(cmd, "buzz")) buzzer::setContinuous(doc["on"].as<int>() == 1);
}

// Connection events: a page connected, left, or sent data
void onEvent(AsyncWebSocket*, AsyncWebSocketClient* c, AwsEventType type, void* arg, uint8_t* data, size_t len) {
  if (type == WS_EVT_CONNECT) {
    c->client()->setNoDelay(true);   // turn off Nagle: send each small frame right away
    c->setCloseClientOnQueueFull(false);
    Serial.printf("WS: client %u connected\n", c->id());
  }
  else if (type == WS_EVT_DISCONNECT) Serial.printf("WS: client %u left\n", c->id());
  else if (type == WS_EVT_DATA) {
    auto* info = (AwsFrameInfo*)arg;
    if (info->final && info->index == 0 && info->len == len && info->opcode == WS_TEXT) onMessage(c, (const char*)data, len);
  }
}
}  // namespace

namespace net {
// Start the WiFi access point, the file server and the WebSocket
void begin() {
  if (!LittleFS.begin(true)) Serial.println("LittleFS: mount FAILED (did you run uploadfs?)");
  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID);
  WiFi.setSleep(false);   // lower latency
  Serial.printf("WiFi AP \"%s\" up, open http://%s\n", AP_SSID, WiFi.softAPIP().toString().c_str());

  ws.onEvent(onEvent);
  server.addHandler(&ws);
  server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html");
  server.onNotFound([](AsyncWebServerRequest* r) { r->send(404, "text/plain", "Not found"); });
  server.begin();
}

// Send one frame of sensor data to every open page. If the WiFi is backed up
// we skip the frame instead of queueing it, so the page never sees old data (that was a big lag fix).
void broadcast(float p, float r, float f, int raw, bool e, bool emgOk, int color, bool button, bool wheel) {
  if (!ws.count()) return;
  // Never let frames pile up: if any client's queue is busy, drop this frame (the next one is newer anyway)
  if (!ws.availableForWriteAll()) { dropped++; return; }
  char buf[300];
  snprintf(buf, sizeof buf, "{\"p\":%.1f,\"r\":%.1f,\"f\":%.3f,\"raw\":%d,\"e\":%d,\"emg_ok\":%s,\"cal\":%d,\"t\":%lu,\"yr\":%.1f,\"pr\":%.1f,\"ya\":%.2f,\"pa\":%.2f,\"c\":%d,\"b\":%d,\"w\":%d}",
           p, r, f, raw, e ? 1 : 0, emgOk ? "true" : "false", emg::calibrating() ? 1 : 0, (unsigned long)millis(),
           imu::yawRate(), imu::pitchRate(), imu::yawAngle(), imu::pitchAngle(), color, button ? 1 : 0, wheel ? 1 : 0);
  sent++;
  ws.textAll(buf);
}

// The take...() functions hand a request from the page to main.cpp once, then clear it
int clients() { return ws.count(); }
int takeColorRequest() { int c = wantColor; wantColor = -1; return c; }
int takeWheelHover() { int c = wantHover; wantHover = -1; return c; }
int takeLearn() { int c = wantLearn; wantLearn = 0; return c; }
void sendText(const char* s) { if (ws.count()) ws.textAll(s); }
int takeWheelPick() { int c = wantPick; wantPick = -1; return c; }
uint32_t framesSent() { return sent; }
uint32_t framesDropped() { return dropped; }

// Housekeeping every loop: clean up dead connections and run calibrations asked for by the page
void update() {
  static uint32_t lastClean = 0;
  if (millis() - lastClean > 1000) { ws.cleanupClients(); lastClean = millis(); }
  if (wantNeutral) { wantNeutral = false; buzzer::chirp(1500, 60); imu::setNeutral(); buzzer::chirp(2000, 60); Serial.println("Neutral set"); }
  if (wantFlexCal) { wantFlexCal = false; emg::startCalibration(); Serial.println("EMG calibration started"); }
  if (!ws.count()) buzzer::setContinuous(false);   // never leave the buzzer stuck on
}
}  // namespace net
