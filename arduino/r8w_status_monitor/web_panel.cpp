// Configuration web panel — WiFi/HTTP transport only. All panel content
// (mode, link state, screen art) comes from the monitor's public API in
// r8w_monitor.h, so this file never reaches into display internals.
//
// Shape: a WiFi access point plus a tiny synchronous web server and a
// wildcard DNS responder, so phones treat it as a captive portal and pop
// the page on join. Everything runs from web_panel_loop() on the loop
// task — the same task that renders and consumes BLE mailboxes — which
// means HTTP handlers may touch monitor state without locking, and a page
// load can stall for the ~10 s a blocking connection attempt takes.
//
// Power: WiFi + BLE share the C3's one radio and an AP must beacon
// constantly, so the portal is windowed rather than permanent. It opens at
// boot, stays alive while anyone is associated or requesting, closes
// SANDBOX_WEB_PANEL_WINDOW_MS after the last sign of life, and reopens on
// the BOOT button.

#include "web_panel.h"

// Compiled out by default: the unit currently serves nothing over WiFi, and
// configuration happens over USB (serial_panel.cpp + web/serial-panel.html).
// Set to 1 to bring the WiFi panel back; the stubs below keep the monitor's
// calls valid while it is 0, and the remaining knobs only matter at 1.
#ifndef SANDBOX_WEB_PANEL
#define SANDBOX_WEB_PANEL 1
#endif

#ifndef SANDBOX_WEB_AP_SSID
#define SANDBOX_WEB_AP_SSID "R8W Panel"
#endif

// WPA2 needs 8+ characters; anything shorter (including "") runs the AP
// open. The default is deliberately trivial — it keeps neighbors from
// popping a captive portal, nothing more.
#ifndef SANDBOX_WEB_AP_PASSWORD
#define SANDBOX_WEB_AP_PASSWORD "r8wsetup1"
#endif

// How long the AP outlives the last HTTP request or associated station, in
// milliseconds. 0 keeps it up forever — handy on the bench, ruinous on the
// battery.
#ifndef SANDBOX_WEB_PANEL_WINDOW_MS
#define SANDBOX_WEB_PANEL_WINDOW_MS 300000
#endif

// GPIO that reopens the portal after the window closes; 9 is the XIAO
// ESP32-C3's BOOT button (safe to use at runtime — it only selects download
// mode during reset). -1 disables the button.
#ifndef SANDBOX_WEB_PANEL_BUTTON_PIN
#define SANDBOX_WEB_PANEL_BUTTON_PIN 9
#endif

#if SANDBOX_WEB_PANEL

#include "r8w_monitor.h"
#include "web_panel_page.h"

#include <Arduino.h>
#include <DNSServer.h>
#include <WebServer.h>
#include <WiFi.h>

#include <cstring>

namespace {

constexpr uint32_t kPortalWindowMs = SANDBOX_WEB_PANEL_WINDOW_MS;
constexpr int kButtonPin = SANDBOX_WEB_PANEL_BUTTON_PIN;
constexpr uint32_t kStationPollMs = 1000;

WebServer server(80);
DNSServer dns;
bool portal_active = false;
bool handlers_installed = false;
uint32_t portal_deadline_ms = 0;
uint32_t last_station_poll_ms = 0;

bool wp_time_reached(uint32_t now, uint32_t target) {
    return static_cast<uint32_t>(now - target) < 0x80000000UL;
}

// Any sign of life restarts the idle window.
void touch_portal() { portal_deadline_ms = millis() + kPortalWindowMs; }

void handle_root() {
    touch_portal();
    server.send_P(200, PSTR("text/html"), kWebPanelPage);
}

void handle_panel() {
    touch_portal();
    server.sendHeader("Cache-Control", "no-store");
    // ?link=1 is the page's 4-second status poll: answer tiny on purpose.
    if (server.hasArg("link")) {
        char buf[96];
        snprintf(buf, sizeof(buf), "{\"mode\":\"%s\",\"link\":\"%s\"}",
                 monitor_display_mode_name(monitor_display_mode()),
                 monitor_link_state_label());
        server.send(200, "application/json", buf);
        return;
    }
    const char* json = nullptr;
    if (monitor_panel_state_json_snapshot(&json) == 0) {
        server.send(500, "application/json",
                    "{\"error\":\"panel state overflowed its buffer\"}");
        return;
    }
    server.send(200, "application/json", json);
}

void handle_mode() {
    touch_portal();
    server.sendHeader("Cache-Control", "no-store");
    const String mode = server.arg("mode");
    MonitorDisplayMode parsed;
    if (mode == "normal") {
        parsed = MonitorDisplayMode::normal;
    } else if (mode == "silent") {
        parsed = MonitorDisplayMode::silent;
    } else {
        server.send(400, "application/json",
                    "{\"ok\":false,\"error\":\"mode must be normal or "
                    "silent\"}");
        return;
    }
    const bool persisted = monitor_set_display_mode(parsed);
    char buf[96];
    snprintf(buf, sizeof(buf),
             "{\"ok\":true,\"mode\":\"%s\",\"persisted\":%s}",
             monitor_display_mode_name(parsed), persisted ? "true" : "false");
    server.send(200, "application/json", buf);
}

// Captive-portal probes (Android generate_204, Apple hotspot-detect,
// Windows connecttest) all land here; the redirect is the "sign-in page"
// that makes the OS pop the panel.
void handle_not_found() {
    touch_portal();
    server.sendHeader(
        "Location", String("http://") + WiFi.softAPIP().toString() + "/");
    server.send(302, "text/plain", "");
}

void open_portal(const char* why) {
    touch_portal();
    if (portal_active) return;
    WiFi.persistent(false);
    WiFi.mode(WIFI_AP);
    const bool secured = strlen(SANDBOX_WEB_AP_PASSWORD) >= 8;
    if (!WiFi.softAP(SANDBOX_WEB_AP_SSID,
                     secured ? SANDBOX_WEB_AP_PASSWORD : nullptr)) {
        Serial.println("PANEL softAP failed to start");
        WiFi.mode(WIFI_OFF);
        return;
    }
    dns.start(53, "*", WiFi.softAPIP());
    if (!handlers_installed) {
        server.on("/", HTTP_GET, handle_root);
        server.on("/api/panel", HTTP_GET, handle_panel);
        server.on("/api/mode", HTTP_POST, handle_mode);
        server.onNotFound(handle_not_found);
        handlers_installed = true;
    }
    server.begin();
    portal_active = true;
    Serial.printf("PANEL up (%s): SSID \"%s\" %s, http://%s/\n", why,
                  SANDBOX_WEB_AP_SSID,
                  secured ? "password " SANDBOX_WEB_AP_PASSWORD : "(open)",
                  WiFi.softAPIP().toString().c_str());
    if (kPortalWindowMs == 0) {
        Serial.println("PANEL window disabled; AP stays up");
    } else {
        Serial.printf("PANEL closes after %lus idle; BOOT reopens\n",
                      static_cast<unsigned long>(kPortalWindowMs / 1000));
    }
    Serial.printf("PANEL free heap: %u bytes\n",
                  static_cast<unsigned>(ESP.getFreeHeap()));
}

void close_portal() {
    if (!portal_active) return;
    server.stop();
    dns.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_OFF);
    portal_active = false;
    Serial.println("PANEL idle window elapsed; WiFi off (BOOT reopens)");
}

// A short BOOT press can land entirely inside one of the loop's blocking
// stretches — a connection attempt holds monitor_loop() for ~10 s — where
// polling alone would never see it. A falling-edge latch catches the press
// whenever it happens; poll_button() consumes it on the next loop pass.
// Contact bounce needs no debounce here: extra latches just re-open or
// re-extend a portal that the first edge already opened or extended.
volatile bool button_press_latched = false;

void ARDUINO_ISR_ATTR on_button_falling() { button_press_latched = true; }

void poll_button() {
    if (kButtonPin < 0) return;
    if (!button_press_latched) return;
    button_press_latched = false;
    open_portal("BOOT button");
}

}  // namespace

void web_panel_setup() {
    if (kButtonPin >= 0) {
        pinMode(kButtonPin, INPUT_PULLUP);
        attachInterrupt(digitalPinToInterrupt(kButtonPin), on_button_falling,
                        FALLING);
    }
    open_portal("boot");
}

void web_panel_loop() {
    const uint32_t now = millis();
    poll_button();
    if (!portal_active) return;
    dns.processNextRequest();
    server.handleClient();
    if (kPortalWindowMs == 0) return;
    // An associated phone counts as activity even when it is not clicking:
    // closing the AP mid-session reads as a crash from the couch.
    if (now - last_station_poll_ms >= kStationPollMs) {
        last_station_poll_ms = now;
        if (WiFi.softAPgetStationNum() > 0) touch_portal();
    }
    if (wp_time_reached(now, portal_deadline_ms)) {
        // The gated sample above can be up to a second stale — enough for a
        // phone to associate right at the buzzer. Take a fresh look before
        // pulling the plug under it.
        if (WiFi.softAPgetStationNum() > 0) {
            touch_portal();
        } else {
            close_portal();
        }
    }
}

#else  // !SANDBOX_WEB_PANEL

void web_panel_setup() {}
void web_panel_loop() {}

#endif
