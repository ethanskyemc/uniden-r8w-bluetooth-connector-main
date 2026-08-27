#pragma once

#include <cstddef>

// Transport-agnostic side of the configuration protocol: one parser and
// dispatcher shared by every configuration channel — USB serial today
// (serial_panel.cpp), the BLE panel next. The wire grammar is the one
// serial_panel.h documents: newline-framed lines prefixed "r8w:", answered
// by single-line "r8w:<key>=<json>" responses.
//
// Threading: handlers touch monitor state without locking, so they must run
// on the loop task — every transport calls in from monitor_loop() (the same
// rule serial_panel_loop() and web_panel_loop() already follow).

// A transport hands every complete response line to its sink in exactly one
// emit() call. The line is NUL-terminated, ends with the one '\n' it
// contains, and is `len` bytes long. A transport that forwards it in a
// single write keeps log chatter from splicing into the middle of a
// response (the USB serial invariant); a chunking transport may split it,
// knowing the trailing newline is the frame boundary.
struct PanelSink {
    void (*emit)(void* ctx, const char* line, std::size_t len);
    void* ctx;
    // Per-session live-event switch: the events= command toggles it and the
    // transport's event pump reads it. Null on channels without events.
    bool* events_on = nullptr;
};

// Emit the current link state and alert frame as r8w:evt= lines (one link
// line, then one alerts or clear line). Loop task only; transports call
// this from their event pumps with their event sink (the EVT
// characteristic on BLE, the ordinary port on serial).
void panel_protocol_emit_status_events(const PanelSink& sink);

// Per-transport line-assembly state. 192 bytes: the longest legal command
// today is "r8w:mode=normal", and the screen-override commands the BLE
// panel adds top out near 110 bytes — anything approaching this cap is
// garbage and gets dropped whole rather than truncated into a different,
// shorter command.
struct PanelLineAssembler {
    char buf[192];
    std::size_t len = 0;
    bool overflow = false;
};

// Feed raw transport bytes through an assembler: '\r' is ignored, '\n'
// terminates a line, over-long lines are dropped whole, and lines without
// the "r8w:" prefix are ignored on purpose (almost certainly a human with a
// serial terminal, not a configuration page). Complete commands dispatch to
// the sink before the call returns.
void panel_protocol_feed(PanelLineAssembler& assembler, const char* data,
                         std::size_t size, const PanelSink& sink);

// Dispatch one already-assembled line (NUL-terminated, no newline), prefix
// included. For transports that frame lines themselves.
void panel_protocol_handle_line(const char* line, const PanelSink& sink);
