#pragma once

// Desktop configuration over USB serial — the wired counterpart of the WiFi
// web panel, driven by web/serial-panel.html through the browser Web Serial
// API (Chrome/Edge/Opera on desktop). Line-based protocol on the same
// Serial the log uses; every protocol line is prefixed "r8w:" so the page
// can tell responses from ordinary log chatter, and lines without the
// prefix are ignored so a human in a terminal does no harm.
//
//   host -> unit:  r8w:ping?   r8w:panel?   r8w:link?   r8w:mode=<name>
//   unit -> host:  r8w:pong={...}  r8w:panel={...}  r8w:link={...}
//                  r8w:mode-ack={...}  r8w:err={...}
//
// This file is only the USB transport; the parser and command handlers are
// shared with every configuration channel and live in panel_protocol.h/.cpp.
//
// serial_panel_loop() must run every monitor_loop() pass; it reads
// non-blocking. SANDBOX_SERIAL_PANEL=0 (web_panel.cpp-style knob at the top
// of serial_panel.cpp) compiles it out and leaves an empty stub.

void serial_panel_loop();
