#pragma once

#include <cstdint>

// FT3168 on the Waveshare ESP32-S3-Touch-AMOLED-1.91 (I2C 0x38, SDA=40,
// SCL=39). The non-touch 1.91 twin has no chip: begin fails closed and
// every poll returns none. Coordinates are unused — the whole panel is
// one button. Loop-task only.

enum class HudGesture : std::uint8_t { none, tap, hold, triple };

void hud_touch_begin();
HudGesture hud_touch_poll();
// Drop an in-progress multi-tap so a consumed tap (mute / dismiss) cannot
// finish as a triple.
void hud_touch_reset();
