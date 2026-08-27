#pragma once

// Configuration web panel over WiFi — COMPILED OUT BY DEFAULT: the unit
// currently serves nothing over WiFi (configuration is USB-only, see
// serial_panel.h), and these are empty stubs unless the firmware is built
// with SANDBOX_WEB_PANEL=1. When enabled, the unit raises its own access
// point and serves one page (web_panel_page.h) for picking the display
// mode, with live previews built from the firmware's actual compiled
// screen art. Knobs at the top of web_panel.cpp.
//
// web_panel_setup() opens the portal at boot; web_panel_loop() must run
// every monitor_loop() pass — it services HTTP and DNS, closes the AP after
// the idle window to save the battery, and watches the BOOT button for
// reopen requests.

void web_panel_setup();
void web_panel_loop();
