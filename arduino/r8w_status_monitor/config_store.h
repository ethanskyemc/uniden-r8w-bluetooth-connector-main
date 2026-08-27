#pragma once

#include <cstddef>
#include <cstdint>

// Runtime configuration for everything the companion app can tune,
// persisted as one checksummed NVS blob (namespace "r8w-monitor", key
// "cfg"). Loop-task only, like every other configuration surface: the
// protocol handlers that mutate it and the render code that reads it all
// run inside monitor_loop().
//
// Defaults come from the SANDBOX_* build knobs (see config_store.cpp), so
// a unit with no saved blob behaves exactly like the pre-configurable
// firmware. A corrupt or wrong-version blob falls back to defaults and
// never faults — display cosmetics must not brick a boot.

// Index order for band_colors: matches the severity vocabulary everywhere
// else in the firmware and the protocol's JSON key order.
enum : std::uint8_t {
    kCfgBandX = 0,
    kCfgBandK = 1,
    kCfgBandKa = 2,
    kCfgBandLaser = 3,
    kCfgBandOther = 4,
};

// Index order for face_colors. connected_new is the first-5-seconds green;
// connected is the settled idle (white by default).
enum : std::uint8_t {
    kCfgFaceScanning = 0,
    kCfgFaceConnecting = 1,
    kCfgFaceConnectedNew = 2,
    kCfgFaceConnected = 3,
    kCfgFaceBackoff = 4,
};

// blip_flags bits.
constexpr std::uint8_t kCfgBlipKa = 0x01;
constexpr std::uint8_t kCfgBlipK = 0x02;
// band_enable bits. Laser has no bit on purpose: it always displays.
constexpr std::uint8_t kCfgEnableX = 0x01;
constexpr std::uint8_t kCfgEnableK = 0x02;
constexpr std::uint8_t kCfgEnableKa = 0x04;
constexpr std::uint8_t kCfgEnableOther = 0x08;

enum : std::uint8_t {
    kCfgRadarPing = 0,
    kCfgRadarArcs = 1,
    kCfgRadarFlow = 2,
};

struct MonitorConfig {
    std::uint16_t bob_ms;         // connected-face bob period; <2 disables
    std::uint16_t green_ms;       // fresh-link green window
    std::uint16_t k_confirm_ms;   // K-band unmuted hold-off; 0 disables
    std::uint16_t blip_ms;        // attention blip duration
    std::uint8_t display_mode;    // MonitorDisplayMode as u8
    std::uint8_t face_level;      // peak channel level for faces, 1-255
    std::uint8_t quiet_connect;   // send speaker-volume-0 on connect
    std::uint8_t blip_flags;      // kCfgBlip*
    std::uint8_t band_enable;     // kCfgEnable*
    std::uint8_t band_colors[5][3];  // absolute RGB, index kCfgBand*
    // Full-scale hues, rendered as hue * face_level / 255 so brightness
    // never shifts a face's color (the rule SANDBOX_FACE_LEVEL documents).
    std::uint8_t face_colors[5][3];  // index kCfgFace*
    // Whole-panel brightness percent at night (1-100; day is always 100).
    // Night is decided by the phone-relayed clock (monitor_clock_sync); an
    // unsynced clock counts as day. This byte was reserved0 in the first
    // blobs, which wrote 0 — config_store_load treats out-of-range as the
    // default so those blobs keep working.
    std::uint8_t night_pct;
    // Idle PPI phosphor. Occupies the first three bytes of what used to be
    // ConfigRecord.reserved2 (always written 0), so v1 blobs still checksum
    // and load: all-zero is treated as the default green.
    std::uint8_t radar_color[3];
    // Idle animation: 0 ping (classic PPI), 1 rainbow sweep arcs, 2 rainbow
    // flow bar. Occupies the old reserved_cfg byte (always 0 in v1 blobs),
    // so existing checksums still load as ping.
    std::uint8_t radar_style;
};
static_assert(sizeof(MonitorConfig) == 48, "packed layout is the NVS blob");

// The live configuration. Loop task only.
MonitorConfig& monitor_config();

// NVS -> RAM. Absent/corrupt/wrong-version blob = defaults; a legacy
// "disp-mode" byte (pre-blob builds) seeds display_mode once and is erased.
void config_store_load();

// RAM -> NVS. Returns false when the write failed; the running session
// keeps the values either way (same contract as monitor_set_display_mode).
bool config_store_persist();

// Apply one protocol set= key. Returns nullptr on success (persisted set
// from config_store_persist()), or a static error message on a bad key or
// out-of-bounds value, in which case nothing changes.
const char* config_store_set(const char* key, const char* value,
                             bool& persisted);

// The config? JSON document (one line, no newline). Returns the length, or
// 0 when it would not fit (never truncates).
std::size_t config_store_json(char* out, std::size_t cap);

// RRGGBB hex, exactly six digits. Shared by set= color keys and the
// screen-override commands.
bool config_store_parse_color(const char* text, std::uint8_t out[3]);

// ---------------------------------------------------------- screen store
// Per-screen art overrides, one 72-byte checksummed blob per screen
// ("scr-00".."scr-13"). The store holds validated bytes only; parsing back
// into render form (and the compiled-art fallback when a blob is missing
// or corrupt) happens in r8w_monitor.cpp.

// Protocol screen table: index order is the panel? JSON order, with the
// pairing face appended.
constexpr int kScreenCount = 14;
int screen_index_from_id(const char* id);          // -1 when unknown
const char* screen_id_from_index(int index);       // "" when out of range

constexpr std::uint8_t kScreenFlagColor = 0x01;    // blob carries a color

// grid is 60 chars, row-major 6x10 screen grammar, validated by the caller.
bool screen_store_save(int index, const char grid[60],
                       const std::uint8_t rgb[3], std::uint8_t flags);
// Returns false when absent/corrupt (callers fall back to compiled art).
bool screen_store_load(int index, char grid[60], std::uint8_t rgb[3],
                       std::uint8_t& flags);
bool screen_store_erase(int index);
