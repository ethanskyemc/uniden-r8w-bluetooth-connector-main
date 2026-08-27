#pragma once

#include <cstddef>
#include <cstdint>

// Multi-detector status monitor for the ESP32 dev-board sandbox.
// Called from the sketch's setup()/loop(); vendor runtimes feed the shared
// display through the compact external-frame contract below.

// How the panel behaves between alerts. Alert screens, attention blips, and
// the laser panel are identical in both modes — the mode only decides what
// an idle panel shows. normal: a link-state face (plus the boot greeting).
// silent: while not connected, one dim corner pixel in the state hue; once
// connected with nothing displayable, zero pixels lit. Chosen over USB
// serial (serial_panel.cpp; WiFi panel builds also expose it) and
// persisted in NVS.
enum class MonitorDisplayMode : std::uint8_t {
    normal = 0,
    silent = 1,
};

enum class MonitorLinkState : std::uint8_t {
    scanning,
    connecting,
    connected,
    backoff,
};

enum class MonitorBand : std::uint8_t {
    x,
    k,
    ka,
    laser,
    other,
};

enum class MonitorDirection : std::uint8_t {
    none,
    front,
    rear,
    side,
};

enum class MonitorMuteState : std::uint8_t {
    none,
    muted,
    lockout,
};

struct MonitorAlert {
    MonitorBand band = MonitorBand::other;
    MonitorDirection direction = MonitorDirection::none;
    MonitorMuteState mute = MonitorMuteState::none;
    std::uint32_t identity = 0;
    std::uint8_t strength = 0;
    char frequency[16] = {0};
};

struct MonitorAlertFrame {
    MonitorAlert alerts[4]{};
    std::uint8_t count = 0;
};

void monitor_setup();
void monitor_loop();

void monitor_external_set_link_state(MonitorLinkState state);
void monitor_external_apply_alerts(const MonitorAlertFrame& frame,
                                   std::uint32_t expiry_ms);
void monitor_external_clear_alerts();

// --- configuration hooks (panel_protocol.cpp; web_panel.cpp when built) ---

MonitorDisplayMode monitor_display_mode();
// Called by the protocol layer after a config value changes so the panel
// repaints with the new colors/brightness on the next loop pass.
void monitor_config_applied();
// Screen-override hooks for the protocol layer. index is config_store.h's
// screen-table index; grid is 60 chars of row-major screen grammar
// (re-validated here); rgb may be null to keep the computed color. Each
// returns nullptr on success or a static error message. clear with
// index -1 reverts every screen. The preview variant is volatile: the
// frame owns the panel for ~10 s per send and never persists.
const char* monitor_screen_set(int index, const char* grid,
                               const std::uint8_t* rgb, bool& persisted);
const char* monitor_screen_clear(int index, bool& persisted);
const char* monitor_screen_preview(int index, const char* grid,
                                   const std::uint8_t* rgb);
void monitor_screen_preview_clear();
// Applies immediately and persists to NVS. Returns false when the write
// failed — the mode still governs the running session either way.
bool monitor_set_display_mode(MonitorDisplayMode mode);
const char* monitor_display_mode_name(MonitorDisplayMode mode);
const char* monitor_link_state_label();
// Runtime facts for the protocol's info? response. Loop-task only, like
// every other configuration hook.
struct MonitorRuntimeInfo {
    const char* link_label = "";
    bool detector_enrolled = false;
    char detector_addr[18] = {0};  // "aa:bb:cc:dd:ee:ff" or empty
    const char* detector_model = "";  // "R8" etc., "?" until confirmed
    char detector_fw[33] = {0};       // DIS firmware revision, this link
    char detector_sw[33] = {0};       // DIS software revision, this link
    bool owner_enrolled = false;
    bool phone_window_open = false;
    std::uint32_t phone_window_remaining_s = 0;
    std::uint32_t free_heap = 0;
    std::uint32_t uptime_s = 0;
};
void monitor_runtime_info(MonitorRuntimeInfo& out);

// --- phone ownership (first-phone lock; see ble_panel.h) ---
// A never-claimed unit accepts its first phone bond only in the first
// SANDBOX_PHONE_CLAIM_WINDOW_MS after power-on or while the explicit
// re-pairing window is open; an owned unit only re-pairs through that
// window (which forgets the current owner). All loop-task only.
enum class MonitorPhoneVerdict : std::uint8_t {
    authorized,  // the enrolled owner reconnected
    adopted,     // window was open; this phone is the owner now
    rejected,    // drop the link (bond, if any, already cleaned up)
};
bool monitor_owner_enrolled();
bool monitor_phone_bonding_window_open();
std::uint32_t monitor_phone_window_remaining_s();
// Opens the re-pairing window (forgetting any current owner); returns the
// window length in seconds.
std::uint32_t monitor_open_phone_window();
// Verdict for the identity that just completed authentication on the BLE
// panel; addr must be the IRK-resolved identity address.
MonitorPhoneVerdict monitor_validate_phone(const std::uint8_t addr_val[6],
                                           std::uint8_t addr_type,
                                           bool bonded);

// Forget the paired detector and reopen enrollment scanning: the app-era
// replacement for erasing flash (or the SANDBOX_ALLOW_REPAIRING bench
// flag). Returns nullptr on success or a static error message; on error
// nothing changed (fail closed, the lock stays).
const char* monitor_unpair_detector();

// --- day/night clock (phone-relayed; the clock= command) ------------------
// The unit has no RTC, so the companion app relays wall-clock time and the
// day's sunrise/sunset whenever it sees the unit advertise after a
// power-on; the monitor free-runs on millis() from the sync point. All
// values are minutes since local midnight. Day is sunrise <= now < sunset,
// so sunrise=0/sunset=1440 encodes polar day and sunrise==sunset polar
// night. An unsynced clock counts as day: full brightness is the safe
// default in sunlight and matches the pre-clock firmware. Loop task only.
struct MonitorClockState {
    bool synced = false;
    std::uint16_t minute = 0;  // current minute, 0 until synced
    std::uint16_t sunrise = 0;
    std::uint16_t sunset = 0;
    bool night = false;
};
void monitor_clock_sync(std::uint16_t now_min, std::uint16_t sunrise_min,
                        std::uint16_t sunset_min);
void monitor_clock_state(MonitorClockState& out);

// Phone-relayed road context. The board has no GNSS of its own; the
// companion app (or a later GNSS module) pushes the posted limit for the
// current road. 0 = unknown. Not persisted — it is only meaningful live.
struct MonitorRoadState {
    std::uint8_t speed_limit = 0;
    bool mph = true;
    char street[32] = {0};
};
void monitor_road_set(std::uint8_t speed_limit, bool mph,
                      const char* street = nullptr);
void monitor_road_clear();
void monitor_road_state(MonitorRoadState& out);

// Phone-relayed Waze / crowd-sourced hazard strip. Empty text hides the
// strip. Not persisted. A new text arms a 90 s expiry from first display;
// an identical refresh does not extend it, so a parked cop cannot own the
// HUD forever. A dropped phone also cannot leave a stale report.
struct MonitorWazeAlert {
    char text[48] = {0};
};
void monitor_waze_clear();
void monitor_waze_state(MonitorWazeAlert& out);
// Returns nullptr on success or a static error. Empty/clear is
// monitor_waze_clear(); printable ASCII only, no quotes or backslash.
const char* monitor_waze_set(const char* text);

// --- live status for the event stream (loop task only) ---
// The revision bumps whenever the link state or the alert frame changes;
// transports poll it and emit coalesced events. The snapshot's mute field
// carries the panel's own display verdict: alerts the matrix hides (muted
// or K still in its hold-off) report as muted.
std::uint32_t monitor_status_revision();
void monitor_status_snapshot(MonitorLinkState& link,
                             MonitorAlertFrame& alerts);
// JSON snapshot for the configuration panels: current mode, link state,
// and every screen the firmware compiled from screen_art.h (id, preview
// color, and the 6x10 character grid), so the pages preview the art that
// actually shipped. Points *out at one shared internal buffer — safe
// because every caller runs on the loop task and consumes it before
// returning — and returns its length, or 0 (with *out null) when the
// document outgrew the buffer. The JSON never contains a newline.
std::size_t monitor_panel_state_json_snapshot(const char** out);
