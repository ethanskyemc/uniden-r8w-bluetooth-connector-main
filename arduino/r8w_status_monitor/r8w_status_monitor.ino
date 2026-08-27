// Waveshare ESP32-S3-Touch-AMOLED-1.91 Uniden radar HUD.
//
// On power-up the radio starts scanning immediately — with a saved detector
// the reconnect is usually underway before the splash ends — while a short
// splash plays on its own task. With no saved detector, scan over NimBLE
// and pair the first R3/R3W, R4/R4W, or R8/R8W that advertises. Later
// reconnects accept only the saved identity (but see SANDBOX_ALLOW_REPAIRING).
// Direction arrows remain R8-only. The AMOLED shows band, frequency,
// direction, strength, posted speed limit, and a reserved Waze strip.
// Implementation lives in the .cpp files so the Arduino preprocessor leaves
// it alone.
//
// Configuration comes from the companion phone app over BLE (ble_panel.h)
// or USB via web/serial-panel.html (Web Serial; same protocol). Everything
// persists in NVS. Nothing is served over WiFi by default.
//
// Phone pairing: a never-claimed unit accepts its first phone only during
// the 60 s after power-on, then stops advertising. Hold BOOT ~3 s to open
// a 5-minute re-pairing window (this forgets the current phone).
//
// Arduino IDE setup (copy the whole sketch folder):
//   - Boards Manager: "esp32 by Espressif Systems" 3.x
//   - Board: "ESP32S3 Dev Module"
//   - Flash Size: 16MB, PSRAM: OPI, USB CDC On Boot: Enabled
//   - Library Manager: "NimBLE-Arduino" 2.5.0 (h2zero),
//     "GFX Library for Arduino" (moononournation)
//
// First detector pairing: make only the intended detector discoverable.
// Replacing the detector: app "Unpair detector" (r8w:unpair-detector!).

#include "r8w_monitor.h"

void setup() {
    monitor_setup();
}

void loop() {
    monitor_loop();
}
