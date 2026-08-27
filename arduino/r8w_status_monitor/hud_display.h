#pragma once

#include <cstdint>

// Waveshare ESP32-S3-Touch-AMOLED-1.91 HUD (536x240 landscape).
// Drawn from the monitor's already-parsed alert/link state; this module
// owns the QSPI panel and nothing else.

enum class HudLinkState : std::uint8_t {
    scanning,
    connecting,
    connected,
    backoff,
};

enum class HudBand : std::uint8_t { x, k, ka, laser, other };

enum class HudDirection : std::uint8_t { none, front, rear, side };

enum class HudBlip : std::uint8_t { none, ka, k };

struct HudRgb {
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;
};

struct HudAlert {
    bool active = false;
    HudBand band = HudBand::other;
    HudDirection direction = HudDirection::none;
    std::uint8_t strength = 0;  // 1..8
    char band_label[8] = {0};
    char frequency[20] = {0};
};

struct HudFrame {
    HudLinkState link = HudLinkState::scanning;
    bool silent = false;
    bool pairing = false;
    bool night = false;
    std::uint8_t night_pct = 25;
    const char* detector_model = "";
    HudAlert primary{};
    HudAlert secondary[3]{};
    std::uint8_t secondary_count = 0;
    HudBlip blip = HudBlip::none;
    std::uint8_t speed_limit = 0;  // 0 = unknown; hide the plate
    bool speed_mph = true;
    const char* road_street = "";
    const char* waze_text = "";
    HudRgb band_colors[5]{};
    HudRgb face_colors[5]{};
    HudRgb radar_color{};
    std::uint8_t radar_style = 0;  // 0 ping, 1 rainbow arcs, 2 rainbow flow
    bool phone_connected = false;
};

// false = panel did not come up; the rest of the firmware still runs.
bool hud_begin();
void hud_set_brightness(std::uint8_t level);
void hud_fill(std::uint8_t r, std::uint8_t g, std::uint8_t b);
void hud_draw_splash(std::uint8_t level);
void hud_draw(const HudFrame& frame);
void hud_clear();
