// net.h: WiFi access point, static files from LittleFS, WebSocket at /ws
#pragma once
#include <Arduino.h>

namespace net {
void begin();
void broadcast(float pitch, float roll, float squeeze, int raw, bool eraser, bool emgOk, int color, bool button, bool wheel);
int  takeColorRequest();   // palette index the page asked for, or -1
int  takeWheelHover();     // wheel slice the pointer just moved onto, or -1
int  takeWheelPick();      // wheel result: index, -2 = cancelled, -1 = nothing
int  takeLearn();          // 'x'/'y' = start learning that axis, 's' = stop, 0 = nothing
void sendText(const char* s);
int  clients();
uint32_t framesSent();
uint32_t framesDropped();
void update();   // housekeeping
}
