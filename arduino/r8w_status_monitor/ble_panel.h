#pragma once

// BLE configuration channel — the phone-facing transport for the protocol
// in panel_protocol.h, serving the companion app (see web/app-mockup.html
// for the app it feeds). One vendor service, line protocol tunneled over
// three characteristics:
//
//   c0de0001-8f7a-4a2b-b1c9-2a58e1f0d8c3  R8W Panel service (advertised)
//   c0de0002-…  CMD-RX   write / write-no-response: phone -> unit line bytes
//   c0de0003-…  CMD-TX   notify: responses, chunked at MTU-3, newline-framed
//   c0de0004-…  EVT      notify: unsolicited events (live dashboard)
//
// Writes land on the NimBLE host task and are queued into a byte ring;
// parsing, dispatch, and every notify happen on the loop task
// (ble_panel_loop), preserving the monitor's loop-task-only config rule. A
// command that arrives during a blocking detector connect (~10-30 s) is
// answered late — the app retries with generous timeouts, like the desktop
// serial page.
//
// ble_panel_setup() must run after NimBLEDevice::init (it creates the GATT
// server and starts advertising); ble_panel_loop() every monitor_loop()
// pass. SANDBOX_BLE_PANEL=0 compiles the channel out, leaving stubs.

void ble_panel_setup();
void ble_panel_loop();
// True once the companion phone has paired and passed the owner check.
bool ble_panel_phone_connected();
