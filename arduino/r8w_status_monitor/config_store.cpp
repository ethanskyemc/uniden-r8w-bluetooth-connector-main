// Runtime configuration store — see config_store.h. Pure C++ over the NVS
// C API on purpose: the host e2e harness (tools/host-e2e) compiles this
// file against an in-memory NVS fake, so every bound and the whole
// persist/load/migrate path is testable off-device.

#include "config_store.h"

#include "panel_json.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "nvs.h"

// Build-knob defaults, dual-toolchain pattern: PlatformIO may set these in
// platformio.ini; Arduino IDE builds use the fallbacks. They are the
// DEFAULTS for a unit with no saved configuration, not gates — the app can
// change every one of them at runtime.

// Peak channel level shared by every link-state face (0-255). Hues derive
// from it so brightness never shifts a face's color.
#ifndef SANDBOX_FACE_LEVEL
#define SANDBOX_FACE_LEVEL 12
#endif

// Connected-face bob cycle; the happy idle face breathes one row down and
// back over this period.
#ifndef SANDBOX_FACE_BOB_PERIOD_MS
#define SANDBOX_FACE_BOB_PERIOD_MS 1432
#endif

// A new K-band identity must stay unmuted this long before it displays or
// blips, letting the detector's mute-memory decision land first. 0
// disables the hold-off.
#ifndef SANDBOX_K_CONFIRM_MS
#define SANDBOX_K_CONFIRM_MS 500
#endif

// Silence the detector's speaker on every connect (BTreqSETC:101=0).
#ifndef SANDBOX_QUIET_DETECTOR_ON_CONNECT
#define SANDBOX_QUIET_DETECTOR_ON_CONNECT 1
#endif

// Whole-panel brightness percent between sunset and sunrise (day is always
// 100). Only takes effect once the phone has relayed the clock.
#ifndef SANDBOX_NIGHT_PCT
#define SANDBOX_NIGHT_PCT 25
#endif

namespace {

constexpr const char* kNamespace = "r8w-monitor";
constexpr const char* kConfigKey = "cfg";
constexpr const char* kLegacyDisplayModeKey = "disp-mode";
constexpr uint32_t kConfigMagic = 0x52385743UL;  // "R8WC"
constexpr uint8_t kConfigVersion = 1;

constexpr MonitorConfig kDefaults = {
    /*bob_ms=*/SANDBOX_FACE_BOB_PERIOD_MS,
    /*green_ms=*/5000,
    /*k_confirm_ms=*/SANDBOX_K_CONFIRM_MS,
    /*blip_ms=*/80,
    /*display_mode=*/0,
    /*face_level=*/SANDBOX_FACE_LEVEL,
    /*quiet_connect=*/SANDBOX_QUIET_DETECTOR_ON_CONNECT ? 1 : 0,
    /*blip_flags=*/kCfgBlipKa | kCfgBlipK,
    /*band_enable=*/kCfgEnableX | kCfgEnableK | kCfgEnableKa | kCfgEnableOther,
    // The colors band_color() shipped with: X green, K amber, Ka red,
    // laser full red, other gray.
    /*band_colors=*/
    {{0, 56, 0}, {64, 36, 0}, {72, 0, 0}, {255, 0, 0}, {40, 40, 40}},
    // Full-scale versions of the link_face_color() hues: scanning blue,
    // connecting amber (2/3 green channel), fresh-connect green, settled
    // white, backoff red.
    /*face_colors=*/
    {{0, 0, 255}, {255, 170, 0}, {0, 255, 0}, {255, 255, 255}, {255, 0, 0}},
    /*night_pct=*/SANDBOX_NIGHT_PCT,
    /*radar_color=*/{40, 220, 90},  // 28DC5A phosphor
    /*radar_style=*/kCfgRadarPing,
};
static_assert(SANDBOX_FACE_LEVEL >= 1 && SANDBOX_FACE_LEVEL <= 255,
              "SANDBOX_FACE_LEVEL is a 1-255 channel level");
static_assert(SANDBOX_NIGHT_PCT >= 1 && SANDBOX_NIGHT_PCT <= 100,
              "SANDBOX_NIGHT_PCT is a 1-100 percent");

struct ConfigRecord {
    uint32_t magic;
    uint8_t version;
    uint8_t reserved[3];
    MonitorConfig config;
    uint8_t reserved2[4];
    uint32_t checksum;
};
static_assert(sizeof(ConfigRecord) == 64, "record layout is persisted");

MonitorConfig g_config = kDefaults;

uint32_t fnv1a(const void* data, size_t size) {
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    uint32_t hash = 2166136261UL;
    for (size_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= 16777619UL;
    }
    return hash;
}

bool record_valid(const ConfigRecord& record) {
    return record.magic == kConfigMagic && record.version == kConfigVersion &&
           record.checksum ==
               fnv1a(&record, sizeof(ConfigRecord) - sizeof(uint32_t));
}

// ------------------------------------------------------------ value parsing

bool parse_number(const char* text, unsigned long min, unsigned long max,
                  unsigned long& out) {
    if (text[0] == '\0') return false;
    char* end = nullptr;
    const unsigned long value = strtoul(text, &end, 10);
    if (end == nullptr || *end != '\0') return false;
    if (value < min || value > max) return false;
    out = value;
    return true;
}

bool parse_bool(const char* text, uint8_t& out) {
    if (strcmp(text, "on") == 0) {
        out = 1;
        return true;
    }
    if (strcmp(text, "off") == 0) {
        out = 0;
        return true;
    }
    return false;
}

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parse_color(const char* text, uint8_t out[3]) {
    if (strlen(text) != 6) return false;
    for (int channel = 0; channel < 3; ++channel) {
        const int hi = hex_nibble(text[channel * 2]);
        const int lo = hex_nibble(text[channel * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[channel] = static_cast<uint8_t>(hi * 16 + lo);
    }
    return true;
}

const char* set_flag(uint8_t& flags, uint8_t bit, const char* value) {
    uint8_t on = 0;
    if (!parse_bool(value, on)) return "value must be on or off";
    if (on) {
        flags |= bit;
    } else {
        flags &= static_cast<uint8_t>(~bit);
    }
    return nullptr;
}

// One entry per set= key. Kept as plain dispatch (not a table of member
// pointers) so each key's bounds read next to its name.
const char* apply_key(const char* key, const char* value) {
    unsigned long number = 0;
    if (strcmp(key, "face_level") == 0) {
        if (!parse_number(value, 1, 255, number)) return "face_level must be 1-255";
        g_config.face_level = static_cast<uint8_t>(number);
        return nullptr;
    }
    if (strcmp(key, "bob_ms") == 0) {
        if (!parse_number(value, 0, 60000, number)) return "bob_ms must be 0-60000";
        g_config.bob_ms = static_cast<uint16_t>(number);
        return nullptr;
    }
    if (strcmp(key, "green_ms") == 0) {
        if (!parse_number(value, 0, 60000, number)) return "green_ms must be 0-60000";
        g_config.green_ms = static_cast<uint16_t>(number);
        return nullptr;
    }
    if (strcmp(key, "k_confirm_ms") == 0) {
        if (!parse_number(value, 0, 10000, number)) return "k_confirm_ms must be 0-10000";
        g_config.k_confirm_ms = static_cast<uint16_t>(number);
        return nullptr;
    }
    if (strcmp(key, "blip_ms") == 0) {
        if (!parse_number(value, 10, 2000, number)) return "blip_ms must be 10-2000";
        g_config.blip_ms = static_cast<uint16_t>(number);
        return nullptr;
    }
    if (strcmp(key, "quiet_connect") == 0) {
        uint8_t on = 0;
        if (!parse_bool(value, on)) return "value must be on or off";
        g_config.quiet_connect = on;
        return nullptr;
    }
    if (strcmp(key, "night_pct") == 0) {
        if (!parse_number(value, 1, 100, number)) return "night_pct must be 1-100";
        g_config.night_pct = static_cast<uint8_t>(number);
        return nullptr;
    }
    if (strcmp(key, "color_radar") == 0) {
        uint8_t rgb[3];
        if (!parse_color(value, rgb)) return "color must be RRGGBB hex";
        memcpy(g_config.radar_color, rgb, 3);
        return nullptr;
    }
    if (strcmp(key, "radar_style") == 0) {
        if (strcmp(value, "ping") == 0) {
            g_config.radar_style = kCfgRadarPing;
            return nullptr;
        }
        if (strcmp(value, "arcs") == 0) {
            g_config.radar_style = kCfgRadarArcs;
            return nullptr;
        }
        if (strcmp(value, "flow") == 0) {
            g_config.radar_style = kCfgRadarFlow;
            return nullptr;
        }
        return "radar_style must be ping, arcs, or flow";
    }
    if (strcmp(key, "blip_ka") == 0) return set_flag(g_config.blip_flags, kCfgBlipKa, value);
    if (strcmp(key, "blip_k") == 0) return set_flag(g_config.blip_flags, kCfgBlipK, value);
    if (strcmp(key, "band_x") == 0) return set_flag(g_config.band_enable, kCfgEnableX, value);
    if (strcmp(key, "band_k") == 0) return set_flag(g_config.band_enable, kCfgEnableK, value);
    if (strcmp(key, "band_ka") == 0) return set_flag(g_config.band_enable, kCfgEnableKa, value);
    if (strcmp(key, "band_other") == 0) return set_flag(g_config.band_enable, kCfgEnableOther, value);

    static const struct {
        const char* key;
        uint8_t index;
        bool face;
    } kColorKeys[] = {
        {"color_x", kCfgBandX, false},
        {"color_k", kCfgBandK, false},
        {"color_ka", kCfgBandKa, false},
        {"color_laser", kCfgBandLaser, false},
        {"color_other", kCfgBandOther, false},
        {"face_scanning", kCfgFaceScanning, true},
        {"face_connecting", kCfgFaceConnecting, true},
        {"face_connected_new", kCfgFaceConnectedNew, true},
        {"face_connected", kCfgFaceConnected, true},
        {"face_backoff", kCfgFaceBackoff, true},
    };
    for (const auto& entry : kColorKeys) {
        if (strcmp(key, entry.key) != 0) continue;
        uint8_t rgb[3];
        if (!parse_color(value, rgb)) return "color must be RRGGBB hex";
        uint8_t* target = entry.face ? g_config.face_colors[entry.index]
                                     : g_config.band_colors[entry.index];
        memcpy(target, rgb, 3);
        return nullptr;
    }
    return "unknown key";
}

}  // namespace

MonitorConfig& monitor_config() { return g_config; }

void config_store_load() {
    g_config = kDefaults;
    bool have_blob = false;

    nvs_handle_t handle = 0;
    if (nvs_open(kNamespace, NVS_READONLY, &handle) == ESP_OK) {
        ConfigRecord record = {};
        size_t size = sizeof(record);
        if (nvs_get_blob(handle, kConfigKey, &record, &size) == ESP_OK &&
            size == sizeof(record) && record_valid(record)) {
            g_config = record.config;
            have_blob = true;
            // night_pct arrived after the first blobs shipped; their
            // reserved byte reads 0. Out-of-range means "never set".
            if (g_config.night_pct < 1 || g_config.night_pct > 100) {
                g_config.night_pct = SANDBOX_NIGHT_PCT;
            }
            // v1 blobs stored 0 in these bytes (old reserved2). Black is
            // not a distinguishable saved color — it always means unset.
            if (g_config.radar_color[0] == 0 && g_config.radar_color[1] == 0 &&
                g_config.radar_color[2] == 0) {
                memcpy(g_config.radar_color, kDefaults.radar_color, 3);
            }
            if (g_config.radar_style > kCfgRadarFlow) {
                g_config.radar_style = kCfgRadarPing;
            }
        }
        nvs_close(handle);
    }

    // Migrate the pre-blob display-mode byte: seed the blob once when no
    // blob exists yet, then erase the legacy key either way.
    handle = 0;
    if (nvs_open(kNamespace, NVS_READWRITE, &handle) == ESP_OK) {
        uint8_t legacy = 0;
        if (nvs_get_u8(handle, kLegacyDisplayModeKey, &legacy) == ESP_OK) {
            if (!have_blob && legacy == 1) g_config.display_mode = 1;
            nvs_erase_key(handle, kLegacyDisplayModeKey);
            nvs_commit(handle);
            nvs_close(handle);
            if (!have_blob) config_store_persist();
            return;
        }
        nvs_close(handle);
    }
}

bool config_store_persist() {
    ConfigRecord record = {};
    record.magic = kConfigMagic;
    record.version = kConfigVersion;
    record.config = g_config;
    record.checksum = fnv1a(&record, sizeof(ConfigRecord) - sizeof(uint32_t));

    nvs_handle_t handle = 0;
    if (nvs_open(kNamespace, NVS_READWRITE, &handle) != ESP_OK) return false;
    esp_err_t rc = nvs_set_blob(handle, kConfigKey, &record, sizeof(record));
    if (rc == ESP_OK) rc = nvs_commit(handle);
    nvs_close(handle);
    return rc == ESP_OK;
}

bool config_store_parse_color(const char* text, std::uint8_t out[3]) {
    return parse_color(text, out);
}

const char* config_store_set(const char* key, const char* value,
                             bool& persisted) {
    persisted = false;
    const char* error = apply_key(key, value);
    if (error != nullptr) return error;
    persisted = config_store_persist();
    return nullptr;
}

std::size_t config_store_json(char* out, std::size_t cap) {
    const MonitorConfig& c = g_config;
    const auto flag = [](bool on) { return on ? "true" : "false"; };
    std::size_t len = 0;
    bool ok = json_appendf(
        out, cap, len,
        "{\"mode\":\"%s\",\"face_level\":%u,\"night_pct\":%u,\"bob_ms\":%u,"
        "\"green_ms\":%u,"
        "\"k_confirm_ms\":%u,\"quiet_connect\":%s,"
        "\"blip\":{\"ka\":%s,\"k\":%s,\"ms\":%u},"
        "\"bands\":{\"x\":%s,\"k\":%s,\"ka\":%s,\"other\":%s}",
        c.display_mode == 1 ? "silent" : "normal", c.face_level, c.night_pct,
        c.bob_ms,
        c.green_ms, c.k_confirm_ms, flag(c.quiet_connect != 0),
        flag(c.blip_flags & kCfgBlipKa), flag(c.blip_flags & kCfgBlipK),
        c.blip_ms, flag(c.band_enable & kCfgEnableX),
        flag(c.band_enable & kCfgEnableK), flag(c.band_enable & kCfgEnableKa),
        flag(c.band_enable & kCfgEnableOther));
    static const char* const kBandNames[] = {"x", "k", "ka", "laser", "other"};
    ok = ok && json_appendf(out, cap, len, ",\"colors\":{");
    for (int band = 0; band < 5; ++band) {
        ok = ok && json_appendf(out, cap, len, "%s\"%s\":\"%02X%02X%02X\"",
                                band == 0 ? "" : ",", kBandNames[band],
                                c.band_colors[band][0], c.band_colors[band][1],
                                c.band_colors[band][2]);
    }
    static const char* const kFaceNames[] = {
        "scanning", "connecting", "connected_new", "connected", "backoff"};
    ok = ok && json_appendf(out, cap, len, "},\"faces\":{");
    for (int face = 0; face < 5; ++face) {
        ok = ok && json_appendf(out, cap, len, "%s\"%s\":\"%02X%02X%02X\"",
                                face == 0 ? "" : ",", kFaceNames[face],
                                c.face_colors[face][0], c.face_colors[face][1],
                                c.face_colors[face][2]);
    }
    const char* style = "ping";
    if (c.radar_style == kCfgRadarArcs) style = "arcs";
    else if (c.radar_style == kCfgRadarFlow) style = "flow";
    ok = ok && json_appendf(out, cap, len,
                            "},\"radar\":\"%02X%02X%02X\",\"radar_style\":\"%s\"}",
                            c.radar_color[0], c.radar_color[1],
                            c.radar_color[2], style);
    return ok ? len : 0;
}

// ------------------------------------------------------------ screen store

namespace {

constexpr const char* kScreenIds[kScreenCount] = {
    "greeting",        "face_scanning",  "face_connecting",
    "face_connected",  "face_backoff",   "alert_k",
    "alert_ka",        "alert_x",        "alert_other",
    "alert_laser",     "direction_front", "direction_rear",
    "direction_side",  "face_pairing",
};

struct ScreenRecord {
    uint8_t version;
    uint8_t flags;
    uint8_t rgb[3];
    char grid[60];
    uint8_t reserved[3];  // pads checksum to natural alignment
    uint32_t checksum;
};
static_assert(sizeof(ScreenRecord) == 72, "record layout is persisted");
constexpr uint8_t kScreenRecordVersion = 1;

void screen_key(int index, char out[8]) {
    snprintf(out, 8, "scr-%02d", index);
}

}  // namespace

int screen_index_from_id(const char* id) {
    for (int index = 0; index < kScreenCount; ++index) {
        if (strcmp(id, kScreenIds[index]) == 0) return index;
    }
    return -1;
}

const char* screen_id_from_index(int index) {
    if (index < 0 || index >= kScreenCount) return "";
    return kScreenIds[index];
}

bool screen_store_save(int index, const char grid[60],
                       const std::uint8_t rgb[3], std::uint8_t flags) {
    if (index < 0 || index >= kScreenCount) return false;
    ScreenRecord record = {};
    record.version = kScreenRecordVersion;
    record.flags = flags;
    if (rgb != nullptr) memcpy(record.rgb, rgb, 3);
    memcpy(record.grid, grid, sizeof(record.grid));
    record.checksum =
        fnv1a(&record, sizeof(ScreenRecord) - sizeof(uint32_t));

    char key[8];
    screen_key(index, key);
    nvs_handle_t handle = 0;
    if (nvs_open(kNamespace, NVS_READWRITE, &handle) != ESP_OK) return false;
    esp_err_t rc = nvs_set_blob(handle, key, &record, sizeof(record));
    if (rc == ESP_OK) rc = nvs_commit(handle);
    nvs_close(handle);
    return rc == ESP_OK;
}

bool screen_store_load(int index, char grid[60], std::uint8_t rgb[3],
                       std::uint8_t& flags) {
    if (index < 0 || index >= kScreenCount) return false;
    char key[8];
    screen_key(index, key);
    nvs_handle_t handle = 0;
    if (nvs_open(kNamespace, NVS_READONLY, &handle) != ESP_OK) return false;
    ScreenRecord record = {};
    size_t size = sizeof(record);
    const bool ok =
        nvs_get_blob(handle, key, &record, &size) == ESP_OK &&
        size == sizeof(record) && record.version == kScreenRecordVersion &&
        record.checksum ==
            fnv1a(&record, sizeof(ScreenRecord) - sizeof(uint32_t));
    nvs_close(handle);
    if (!ok) return false;
    memcpy(grid, record.grid, 60);
    memcpy(rgb, record.rgb, 3);
    flags = record.flags;
    return true;
}

bool screen_store_erase(int index) {
    if (index < 0 || index >= kScreenCount) return false;
    char key[8];
    screen_key(index, key);
    nvs_handle_t handle = 0;
    if (nvs_open(kNamespace, NVS_READWRITE, &handle) != ESP_OK) return false;
    esp_err_t rc = nvs_erase_key(handle, key);
    if (rc == ESP_ERR_NVS_NOT_FOUND) rc = ESP_OK;  // absent = cleared
    if (rc == ESP_OK) rc = nvs_commit(handle);
    nvs_close(handle);
    return rc == ESP_OK;
}
