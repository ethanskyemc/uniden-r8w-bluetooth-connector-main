// QSPI AMOLED HUD for the Waveshare ESP32-S3-Touch-AMOLED-1.91.
//
// Panel: RM67162, 536x240 landscape after rotation 1. Pins are the official
// arduino-esp32 variant (QSPI CS/SCK/D0-D3 + RESET). Brightness is a
// controller register (0x51), not a backlight GPIO.
//
// AMOLED wants a black stage and large, high-contrast type: this is a dash
// instrument, not a phone UI. Fixed chrome (speed-limit sign) is dimmed at
// night and offset slightly over time so a parked unit is less likely to
// burn a ghost of the MUTCD plate into the panel.

#include "hud_display.h"

#include <Arduino.h>
#include <Arduino_GFX_Library.h>

#include <cstdio>
#include <cstring>

namespace {

// Official waveshare_esp32_s3_touch_amoled_191 pinout.
constexpr int8_t kQspiCs = 6;
constexpr int8_t kQspiSck = 47;
constexpr int8_t kQspiD0 = 18;
constexpr int8_t kQspiD1 = 7;
constexpr int8_t kQspiD2 = 48;
constexpr int8_t kQspiD3 = 5;
constexpr int8_t kReset = 17;

constexpr uint8_t kRotation = 1;  // 536 x 240 landscape
constexpr int16_t kWidth = 536;
constexpr int16_t kHeight = 240;

constexpr uint16_t kBlack = 0x0000;
constexpr uint16_t kWhite = 0xFFFF;
constexpr uint16_t kInk = 0xE71C;       // warm off-white
constexpr uint16_t kMuted = 0x7BEF;     // mid gray
constexpr uint16_t kFaint = 0x4208;     // hairline / empty bars
constexpr uint16_t kSignRed = 0xF800;
constexpr uint16_t kWazeAmber = 0xFD20;
constexpr uint16_t kPairing = 0xE81F;

Arduino_DataBus* bus = nullptr;
Arduino_RM67162* panel = nullptr;
Arduino_Canvas* canvas = nullptr;
Arduino_GFX* g = nullptr;
bool ready = false;
uint8_t last_brightness = 255;

uint16_t rgb565(uint8_t r, uint8_t g8, uint8_t b) {
    return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g8 & 0xFC) << 3) |
                                 (b >> 3));
}

uint16_t scale565(uint16_t color, uint8_t pct) {
    if (pct >= 100) return color;
    const uint8_t r = ((color >> 11) * 255 / 31) * pct / 100;
    const uint8_t g8 = (((color >> 5) & 0x3F) * 255 / 63) * pct / 100;
    const uint8_t b = ((color & 0x1F) * 255 / 31) * pct / 100;
    return rgb565(r, g8, b);
}

HudRgb default_band_color(HudBand band) {
    switch (band) {
        case HudBand::x: return {95, 217, 125};
        case HudBand::k: return {255, 176, 77};
        case HudBand::ka: return {255, 107, 107};
        case HudBand::laser: return {255, 82, 71};
        case HudBand::other: return {170, 176, 191};
    }
    return {170, 176, 191};
}

HudRgb default_face_color(HudLinkState link) {
    switch (link) {
        case HudLinkState::scanning: return {86, 168, 255};
        case HudLinkState::connecting: return {255, 176, 77};
        case HudLinkState::connected: return {95, 221, 133};
        case HudLinkState::backoff: return {255, 107, 122};
    }
    return {95, 221, 133};
}

uint16_t band_color(const HudFrame& frame, HudBand band) {
    const uint8_t index = static_cast<uint8_t>(band);
    const HudRgb configured = frame.band_colors[index];
    const HudRgb c =
        (configured.r | configured.g | configured.b) != 0
            ? configured
            : default_band_color(band);
    return rgb565(c.r, c.g, c.b);
}

uint16_t radar_phosphor(const HudFrame& frame) {
    const HudRgb c = frame.radar_color;
    if ((c.r | c.g | c.b) != 0) return rgb565(c.r, c.g, c.b);
    return rgb565(40, 220, 90);
}

uint16_t link_color(const HudFrame& frame) {
    const uint8_t index = static_cast<uint8_t>(frame.link);
    const HudRgb configured = frame.face_colors[index];
    const HudRgb c =
        (configured.r | configured.g | configured.b) != 0
            ? configured
            : default_face_color(frame.link);
    return rgb565(c.r, c.g, c.b);
}

const char* link_label(HudLinkState link, bool pairing) {
    if (pairing) return "PAIR PHONE";
    switch (link) {
        case HudLinkState::scanning: return "SCANNING";
        case HudLinkState::connecting: return "CONNECTING";
        case HudLinkState::connected: return "READY";
        case HudLinkState::backoff: return "RETRY";
    }
    return "READY";
}

void apply_brightness(uint8_t level) {
    if (panel == nullptr || level == last_brightness) return;
    last_brightness = level;
    bus->beginWrite();
    bus->writeC8D8(0x51, level);  // RM67162_BRIGHTNESS
    bus->endWrite();
}

void centered_text(int16_t cx, int16_t baseline, const char* text,
                   uint16_t color, uint8_t size) {
    g->setTextSize(size);
    g->setTextColor(color);
    const int16_t w =
        static_cast<int16_t>(strlen(text) * 6 * size);
    g->setCursor(static_cast<int16_t>(cx - w / 2),
                 static_cast<int16_t>(baseline - 7 * size));
    g->print(text);
}

void draw_chevron(int16_t x, int16_t y, int16_t w, int16_t h, bool up,
                  uint16_t color) {
    // Even-aligned triangle (CO5300/RM67162 QSPI windows like even edges).
    x &= ~1;
    y &= ~1;
    w = (w + 1) & ~1;
    h = (h + 1) & ~1;
    if (up) {
        g->fillTriangle(x + w / 2, y, x, y + h, x + w, y + h, color);
    } else {
        g->fillTriangle(x, y, x + w, y, x + w / 2, y + h, color);
    }
}

void draw_direction(int16_t x, int16_t y, HudDirection dir, uint16_t color,
                    uint16_t dim) {
    const int16_t w = 48;
    const int16_t h = 22;
    if (dir == HudDirection::none) {
        g->setTextSize(2);
        g->setTextColor(dim);
        g->setCursor(x, y + 18);
        g->print("--");
        return;
    }
    if (dir == HudDirection::front) {
        draw_chevron(x, y, w, h, true, color);
        draw_chevron(x, y + 26, w, h, true, scale565(color, 55));
        g->setTextSize(2);
        g->setTextColor(color);
        g->setCursor(x + 2, y + 56);
        g->print("FRONT");
        return;
    }
    if (dir == HudDirection::rear) {
        draw_chevron(x, y, w, h, false, scale565(color, 55));
        draw_chevron(x, y + 26, w, h, false, color);
        g->setTextSize(2);
        g->setTextColor(color);
        g->setCursor(x + 8, y + 56);
        g->print("REAR");
        return;
    }
    // Side: opposing arrows.
    g->fillTriangle(x, y + 24, x + 22, y + 8, x + 22, y + 40, color);
    g->fillTriangle(x + 48, y + 24, x + 26, y + 8, x + 26, y + 40, color);
    g->setTextSize(2);
    g->setTextColor(color);
    g->setCursor(x + 6, y + 56);
    g->print("SIDE");
}

void draw_strength(int16_t x, int16_t y, uint8_t rssi, uint16_t color) {
    constexpr int16_t bar_w = 14;
    constexpr int16_t gap = 6;
    constexpr int16_t max_h = 72;
    for (uint8_t i = 0; i < 8; ++i) {
        const int16_t h = static_cast<int16_t>(18 + i * 7);
        const int16_t bx = static_cast<int16_t>(x + i * (bar_w + gap));
        const int16_t by = static_cast<int16_t>(y + max_h - h);
        const bool lit = rssi > 0 && rssi > i;
        g->fillRect(bx, by, bar_w, h, lit ? color : kFaint);
        if (lit) {
            g->drawRect(bx, by, bar_w, h, scale565(color, 70));
        }
    }
}

void draw_speed_sign(int16_t x, int16_t y, int16_t w, int16_t h,
                     uint8_t limit, bool mph, bool night) {
    const uint16_t border = night ? scale565(kWhite, 70) : kWhite;
    g->fillRoundRect(x, y, w, h, 8, kWhite);
    g->fillRoundRect(x + 4, y + 4, w - 8, h - 8, 6, kBlack);
    g->drawRoundRect(x + 4, y + 4, w - 8, h - 8, 6, border);

    g->setTextSize(1);
    g->setTextColor(kInk);
    const char* header = "SPEED LIMIT";
    const int16_t header_w = static_cast<int16_t>(strlen(header) * 6);
    g->setCursor(static_cast<int16_t>(x + (w - header_w) / 2), y + 16);
    g->print(header);

    char num[4];
    snprintf(num, sizeof(num), "%u", static_cast<unsigned>(limit));
    const uint8_t size = limit >= 100 ? 5 : 6;
    centered_text(static_cast<int16_t>(x + w / 2),
                  static_cast<int16_t>(y + h / 2 + 18), num, kWhite, size);

    g->setTextSize(2);
    g->setTextColor(kMuted);
    const char* unit = mph ? "MPH" : "KM/H";
    const int16_t unit_w = static_cast<int16_t>(strlen(unit) * 12);
    g->setCursor(static_cast<int16_t>(x + (w - unit_w) / 2), y + h - 28);
    g->print(unit);
}

void draw_ppi(int16_t cx, int16_t cy, int16_t r_max, uint16_t phosphor) {
    cx &= ~1;
    cy &= ~1;
    r_max = (r_max + 1) & ~1;
    if (r_max < 16) r_max = 16;

    const uint16_t bezel = scale565(phosphor, 50);
    const uint16_t ring = scale565(phosphor, 26);
    const uint16_t cross = scale565(phosphor, 16);
    g->drawCircle(cx, cy, r_max, bezel);
    g->drawCircle(cx, cy, r_max * 2 / 3, ring);
    g->drawCircle(cx, cy, r_max / 3, ring);
    g->drawFastHLine(static_cast<int16_t>(cx - r_max), cy,
                     static_cast<int16_t>(r_max * 2 + 1), cross);
    g->drawFastVLine(cx, static_cast<int16_t>(cy - r_max),
                     static_cast<int16_t>(r_max * 2 + 1), cross);

    // Expanding ping: a small pip that grows into a filled disk, then
    // repeats. Fade as it reaches the bezel so the restart reads clean.
    constexpr uint32_t kPingMs = 4000;
    const uint32_t phase = millis() % kPingMs;
    const int16_t r = static_cast<int16_t>(
        4 + (static_cast<uint32_t>(r_max - 4) * phase) / kPingMs);
    const uint8_t fade =
        static_cast<uint8_t>(92 - (72 * phase) / kPingMs);
    g->fillCircle(cx, cy, r,
                  scale565(phosphor, static_cast<uint8_t>(10 + fade / 5)));
    g->drawCircle(cx, cy, r, scale565(phosphor, fade));
    if (r > 2) {
        g->drawCircle(cx, cy, static_cast<int16_t>(r - 1),
                      scale565(phosphor, fade));
    }
    g->drawCircle(cx, cy, r_max, bezel);
    g->fillCircle(cx, cy, 3, phosphor);
}

void draw_waze_strip(int16_t y, int16_t h, const char* text) {
    g->fillRect(0, y, kWidth, h, 0x2104);
    g->fillRect(0, y, 8, h, kWazeAmber);
    g->fillTriangle(18, y + 6, 8, y + h - 6, 28, y + h - 6, kWazeAmber);
    g->setTextSize(2);
    g->setTextColor(kWazeAmber);
    g->setCursor(36, y + 10);
    g->print("WAZE  ");
    g->setTextColor(kInk);
    g->print(text);
}

const char* link_subtitle(HudLinkState link, bool pairing) {
    if (pairing) return "re-pairing window";
    switch (link) {
        case HudLinkState::scanning: return "looking for detector";
        case HudLinkState::connecting: return "linking";
        case HudLinkState::backoff: return "will scan again";
        case HudLinkState::connected: break;
    }
    return "";
}

// Scanning / connecting / pairing / retry: their own screens, not the idle
// PPI. Connected idle is the scope with no READY copy.
void draw_link_status(const HudFrame& frame, int16_t content_h) {
    const uint16_t accent =
        frame.pairing ? kPairing : link_color(frame);
    const char* title = link_label(frame.link, frame.pairing);
    const char* sub = link_subtitle(frame.link, frame.pairing);
    centered_text(static_cast<int16_t>(kWidth / 2),
                  static_cast<int16_t>(content_h / 2 - 8), title, accent, 4);
    if (sub[0] != '\0') {
        centered_text(static_cast<int16_t>(kWidth / 2),
                      static_cast<int16_t>(content_h / 2 + 36), sub, kMuted, 2);
    }
}

void draw_idle(const HudFrame& frame, int16_t content_h, bool show_sign,
               int16_t sign_x) {
    const uint16_t phosphor = radar_phosphor(frame);
    const char* street =
        frame.road_street != nullptr ? frame.road_street : "";
    const bool named = street[0] != '\0';
    int16_t radar_r = show_sign ? 72 : (named ? 76 : 88);
    const int16_t street_room = named ? 24 : 0;
    if (radar_r + street_room + 16 > content_h / 2) {
        radar_r = static_cast<int16_t>(content_h / 2 - street_room - 16);
        if (radar_r < 40) radar_r = 40;
    }
    // Center the scope in the leftover rectangle left of the speed plate,
    // not packed against the left bezel.
    const int16_t radar_cx = show_sign
                                 ? static_cast<int16_t>(sign_x / 2)
                                 : static_cast<int16_t>(kWidth / 2);
    const int16_t radar_cy =
        static_cast<int16_t>(content_h / 2 - (named ? 10 : 0));
    draw_ppi(radar_cx, radar_cy, radar_r, phosphor);

    if (named) {
        centered_text(radar_cx,
                      static_cast<int16_t>(radar_cy + radar_r + 22), street,
                      kInk, 2);
    }
}

void draw_alert(const HudFrame& frame, int16_t content_h) {
    const HudAlert& a = frame.primary;
    const uint16_t color = band_color(frame, a.band);
    const bool laser = a.band == HudBand::laser;

    g->setTextSize(laser ? 5 : 7);
    g->setTextColor(color);
    g->setCursor(16, 18);
    g->print(a.band_label[0] != '\0' ? a.band_label : "?");

    g->setTextSize(3);
    g->setTextColor(kInk);
    g->setCursor(16, 82);
    if (a.frequency[0] != '\0') {
        g->print(a.frequency);
    } else if (laser) {
        g->print("LASER");
    } else {
        g->print("--.--- GHz");
    }

    draw_direction(16, 122, a.direction, color, kMuted);
    draw_strength(180, content_h - 96, a.strength, color);

    g->setTextSize(2);
    g->setTextColor(kMuted);
    g->setCursor(180, content_h - 18);
    char rssi[12];
    snprintf(rssi, sizeof(rssi), "%u / 8", static_cast<unsigned>(a.strength));
    g->print(rssi);

    if (frame.secondary_count > 0) {
        int16_t sy = 112;
        g->setTextSize(1);
        for (uint8_t i = 0; i < frame.secondary_count; ++i) {
            const HudAlert& s = frame.secondary[i];
            g->setTextColor(band_color(frame, s.band));
            g->setCursor(200, sy);
            g->print(s.band_label);
            g->setTextColor(kMuted);
            if (s.frequency[0] != '\0') {
                g->print("  ");
                g->print(s.frequency);
            }
            char bars[8];
            snprintf(bars, sizeof(bars), "  %u",
                     static_cast<unsigned>(s.strength));
            g->print(bars);
            sy = static_cast<int16_t>(sy + 12);
        }
    }
}

}  // namespace

bool hud_begin() {
    if (ready) return true;
    bus = new Arduino_ESP32QSPI(kQspiCs, kQspiSck, kQspiD0, kQspiD1, kQspiD2,
                                kQspiD3);
    panel = new Arduino_RM67162(bus, kReset, kRotation, false);
    if (!panel->begin()) {
        Serial.println("HUD: panel begin failed");
        return false;
    }
    panel->fillScreen(kBlack);
    apply_brightness(220);

    canvas = new Arduino_Canvas(kWidth, kHeight, panel);
#ifdef GFX_SKIP_OUTPUT_BEGIN
    if (canvas->begin(GFX_SKIP_OUTPUT_BEGIN)) {
#else
    if (canvas->begin()) {
#endif
        g = canvas;
        Serial.println("HUD: 536x240 canvas (PSRAM)");
    } else {
        delete canvas;
        canvas = nullptr;
        g = panel;
        Serial.println("HUD: canvas alloc failed; drawing direct");
    }
    ready = true;
    Serial.println("HUD: RM67162 QSPI 536x240 landscape");
    return true;
}

void hud_set_brightness(uint8_t level) {
    if (!ready) return;
    apply_brightness(level);
}

void hud_fill(uint8_t r, uint8_t g8, uint8_t b) {
    if (!ready) return;
    panel->fillScreen(rgb565(r, g8, b));
}

void hud_clear() {
    if (!ready) return;
    panel->fillScreen(kBlack);
}

void hud_draw_splash(uint8_t level) {
    if (!ready) return;
    apply_brightness(level);
    Arduino_GFX* dest = panel;
    dest->fillScreen(kBlack);
    dest->setTextSize(6);
    dest->setTextColor(kInk);
    dest->setCursor(140, 70);
    dest->print("R8W");
    dest->setTextSize(2);
    dest->setTextColor(kMuted);
    dest->setCursor(120, 140);
    dest->print("radar display");
}

void hud_draw(const HudFrame& frame) {
    if (!ready) return;

    uint8_t brightness = frame.silent ? 90 : 220;
    if (frame.night) {
        brightness = static_cast<uint8_t>(brightness * frame.night_pct / 100);
        if (brightness < 24) brightness = 24;
    }
    if (frame.blip != HudBlip::none) brightness = 255;
    apply_brightness(brightness);

    if (g != panel) {
        g->fillScreen(kBlack);
    } else {
        panel->fillScreen(kBlack);
    }

    if (frame.blip == HudBlip::ka) {
        g->fillScreen(rgb565(180, 0, 0));
        g->setTextSize(6);
        g->setTextColor(kWhite);
        g->setCursor(180, 90);
        g->print("Ka");
        if (canvas != nullptr) canvas->flush();
        return;
    }
    if (frame.blip == HudBlip::k) {
        g->fillRect(0, 0, kWidth, 48, rgb565(255, 144, 0));
        g->setTextSize(3);
        g->setTextColor(kBlack);
        g->setCursor(16, 12);
        g->print("K");
        if (canvas != nullptr) canvas->flush();
        return;
    }

    const bool show_sign = frame.speed_limit != 0;
    const bool waze = frame.waze_text != nullptr && frame.waze_text[0] != '\0';
    const int16_t waze_h = waze ? 36 : 0;
    const int16_t content_h = static_cast<int16_t>(kHeight - waze_h);

    // Parked-unit burn-in nudge: shift the speed plate by a couple of
    // pixels over minutes so a fixed white rectangle does not ghost.
    const int16_t drift = static_cast<int16_t>((millis() / 60000UL) % 3) * 2;
    const int16_t sign_w = 120;
    const int16_t sign_h = 168;
    const int16_t sign_x =
        static_cast<int16_t>(kWidth - sign_w - 16 - drift);
    const int16_t sign_y = static_cast<int16_t>(20 + (drift ? 2 : 0));

    const bool link_screen =
        frame.pairing || frame.link != HudLinkState::connected;

    if (frame.primary.active) {
        draw_alert(frame, content_h);
        if (show_sign) {
            draw_speed_sign(sign_x, 12, sign_w, sign_h - 20, frame.speed_limit,
                            frame.speed_mph, frame.night);
        }
    } else if (frame.silent) {
        g->fillCircle(16, 16, 4,
                      frame.pairing ? kPairing : link_color(frame));
        if (show_sign && !link_screen) {
            draw_speed_sign(sign_x, sign_y, sign_w, sign_h, frame.speed_limit,
                            frame.speed_mph, frame.night);
        }
    } else if (link_screen) {
        draw_link_status(frame, content_h);
    } else {
        draw_idle(frame, content_h, show_sign, sign_x);
        if (show_sign) {
            draw_speed_sign(sign_x, sign_y, sign_w, sign_h, frame.speed_limit,
                            frame.speed_mph, frame.night);
        }
    }

    if (frame.pairing) {
        const uint32_t phase = millis() % 1600;
        const uint32_t ramp = phase < 800 ? phase : 1600 - phase;
        const uint16_t pulse = scale565(kPairing, static_cast<uint8_t>(
                                                      40 + ramp * 60 / 800));
        g->drawRect(0, 0, kWidth, content_h, pulse);
        g->drawRect(2, 2, kWidth - 4, content_h - 4, pulse);
    }

    if (waze) draw_waze_strip(content_h, waze_h, frame.waze_text);

    if (canvas != nullptr) canvas->flush();
}
