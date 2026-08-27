#include "hud_touch.h"

#include <Arduino.h>
#include <Wire.h>

namespace {

constexpr uint8_t kFtAddr = 0x38;
constexpr int kSda = 40;
constexpr int kScl = 39;
constexpr uint32_t kHoldMs = 650;
constexpr uint32_t kTripleWindowMs = 700;

bool present = false;
bool was_down = false;
bool hold_fired = false;
uint32_t down_since_ms = 0;
uint8_t tap_count = 0;
uint32_t first_tap_ms = 0;

bool finger_down() {
    if (!present) return false;
    Wire.beginTransmission(kFtAddr);
    Wire.write(static_cast<uint8_t>(0x02));  // TD_STATUS
    if (Wire.endTransmission(false) != 0) return false;
    const uint8_t n = Wire.requestFrom(kFtAddr, static_cast<uint8_t>(1));
    if (n == 0) return false;
    const uint8_t status = Wire.read();
    return (status & 0x0F) > 0;
}

}  // namespace

void hud_touch_begin() {
    present = false;
    Wire.begin(kSda, kScl);
    Wire.setClock(400000);
    delay(20);
    Wire.beginTransmission(kFtAddr);
    if (Wire.endTransmission() != 0) {
        Serial.println("TOUCH: no FT3168 (non-touch SKU or I2C fail)");
        return;
    }
    present = true;
    Serial.println("TOUCH: FT3168 at 0x38");
}

HudGesture hud_touch_poll() {
    if (!present) return HudGesture::none;
    const uint32_t now = millis();
    const bool down = finger_down();

    if (down) {
        if (!was_down) {
            down_since_ms = now;
            hold_fired = false;
        } else if (!hold_fired &&
                   static_cast<uint32_t>(now - down_since_ms) >= kHoldMs) {
            hold_fired = true;
            tap_count = 0;
            was_down = true;
            return HudGesture::hold;
        }
        was_down = true;
        return HudGesture::none;
    }

    if (was_down) {
        was_down = false;
        if (hold_fired) return HudGesture::none;
        if (tap_count == 0 ||
            static_cast<uint32_t>(now - first_tap_ms) <= kTripleWindowMs) {
            if (tap_count == 0) first_tap_ms = now;
            ++tap_count;
            if (tap_count >= 3) {
                tap_count = 0;
                return HudGesture::triple;
            }
            if (tap_count == 1) return HudGesture::tap;
            return HudGesture::none;
        }
        tap_count = 1;
        first_tap_ms = now;
        return HudGesture::tap;
    }

    if (tap_count == 2 &&
        static_cast<uint32_t>(now - first_tap_ms) >= kTripleWindowMs) {
        tap_count = 0;
    }
    return HudGesture::none;
}

void hud_touch_reset() {
    tap_count = 0;
    hold_fired = false;
}
