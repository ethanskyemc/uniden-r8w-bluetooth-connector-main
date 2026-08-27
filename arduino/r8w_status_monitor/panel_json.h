#pragma once

#include <cstdarg>
#include <cstddef>
#include <cstdio>

// Bounded printf-append for the one-line JSON documents the configuration
// protocol speaks; flips to failure instead of truncating so a too-small
// buffer can never ship half a document. Used by the panel-state builder
// (r8w_monitor.cpp) and available to panel_protocol.cpp as the response
// surface grows (config?/info? documents).
__attribute__((format(printf, 4, 5))) inline bool json_appendf(
    char* out, std::size_t cap, std::size_t& len, const char* fmt, ...) {
    if (len >= cap) return false;
    va_list args;
    va_start(args, fmt);
    const int wrote = vsnprintf(out + len, cap - len, fmt, args);
    va_end(args);
    if (wrote < 0 || static_cast<std::size_t>(wrote) >= cap - len) {
        return false;
    }
    len += static_cast<std::size_t>(wrote);
    return true;
}
