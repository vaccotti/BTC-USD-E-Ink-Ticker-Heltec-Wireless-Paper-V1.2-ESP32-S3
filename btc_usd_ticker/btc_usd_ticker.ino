/*
  BTC/USD e-ink ticker — Heltec Wireless Paper V1.2 (ESP32-S3)

  The cycle lives in ticker.cpp. This file is the Arduino IDE sketch entry
  (the folder name must match this filename).

  Wi-Fi: copy secrets.example.h to secrets.h in this folder.
*/

#include <Arduino.h>
#include "ticker.h"

void setup() {
  runCycle();
}

void loop() {
  // runCycle() deep-sleeps. If sleep ever returns, keep the same 2 min cadence.
  delay(120000);
  runCycle();
}
