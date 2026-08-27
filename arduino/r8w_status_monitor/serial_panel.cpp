// USB serial transport for the configuration protocol — just the byte pump
// and the one-call-per-line sink; parsing and dispatch live in
// panel_protocol.cpp, shared with every other configuration channel.
//
// Runs on the loop task next to web_panel_loop(), so handlers may touch
// monitor state without locking, and a command that arrives while a
// blocking BLE connection attempt holds the loop (~10 s) is simply answered
// late — the desktop page retries with generous timeouts for exactly that
// reason.
//
// Atomicity invariant: every protocol response is emitted as EXACTLY ONE
// Serial call. The port is shared with log printfs, some of which run on
// the NimBLE host task (SEEN lines fire per advertisement while scanning —
// precisely when someone configures at a desk), and the driver's tx lock
// covers one call at a time, so a multi-call response could have a log
// line spliced into its middle. The sink below is that one call —
// write(buf, len) is a single driver write; printf and println may be
// several — and the protocol layer guarantees one whole line per emit.

#include "serial_panel.h"

// Compile the serial channel out entirely (the stub below keeps the
// monitor's call valid).
#ifndef SANDBOX_SERIAL_PANEL
#define SANDBOX_SERIAL_PANEL 1
#endif

#if SANDBOX_SERIAL_PANEL

#include "panel_protocol.h"
#include "r8w_monitor.h"

#include <Arduino.h>

namespace {

void serial_emit(void* /*ctx*/, const char* line, std::size_t len) {
    Serial.write(reinterpret_cast<const uint8_t*>(line), len);
}

bool events_on = false;
constexpr PanelSink kSerialSink{serial_emit, nullptr, &events_on};

PanelLineAssembler assembler;

}  // namespace

void serial_panel_loop() {
    while (Serial.available() > 0) {
        const int raw = Serial.read();
        if (raw < 0) break;
        const char c = static_cast<char>(raw);
        panel_protocol_feed(assembler, &c, 1, kSerialSink);
    }
    // Live-event pump: coalesced to one emission per 100 ms, latest-wins —
    // the pending flag survives a burst and always flushes the final state.
    if (events_on) {
        static uint32_t last_revision = 0;
        static uint32_t last_emit_ms = 0;
        static bool pending = false;
        const uint32_t revision = monitor_status_revision();
        if (revision != last_revision) {
            last_revision = revision;
            pending = true;
        }
        const uint32_t now = millis();
        if (pending && now - last_emit_ms >= 100) {
            panel_protocol_emit_status_events(kSerialSink);
            pending = false;
            last_emit_ms = now;
        }
    }
}

#else  // !SANDBOX_SERIAL_PANEL

void serial_panel_loop() {}

#endif
