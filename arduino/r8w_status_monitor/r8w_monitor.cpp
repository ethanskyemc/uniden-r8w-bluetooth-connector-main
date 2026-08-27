// Standalone Uniden R3/R4/R8 bluetooth status monitor — implementation.
//
// Matrix legend (Seeed 6x10 for XIAO: 10 columns x 6 rows)
//   Pixel-art screens in screen_art.h still exist for the companion app's
//   editor and the configuration protocol. The physical panel is now a
//   536x240 AMOLED HUD (hud_display.cpp): band, frequency, direction,
//   strength, posted speed limit, and a phone-fed Waze hazard strip.
//   Display modes (set over USB serial, serial_panel.cpp — or the WiFi
//     panel, web_panel.cpp, when built in — and persisted in NVS): normal
//     is everything described below. silent replaces the
//     idle vocabulary with almost nothing — while not connected, one dim
//     corner pixel in the state hue; connected with nothing displayable,
//     zero pixels lit; boot greeting and the ordinary selftest sweep are
//     skipped. Alert screens, attention blips, and laser are identical in
//     both modes.
//   Link state (whenever the panel is quiet): a face in the state hue —
//     blue wide-eyed = scanning, amber >< = connecting, ^^ smile =
//     connected (green for the first 5 s of a link, then white, bobbing
//     gently one row down and back), red sad = backoff or a permanent
//     enrollment fault. All faces share one brightness knob; only the
//     connected face bobs.
//   Active alerts: the highest-severity displayed alert owns the whole
//     panel (laser > Ka > K > X > other, then stronger, then earlier
//     slot). Its band screen's '#' art renders in the band color (Ka red,
//     K amber, X green, MRCD/MRCT/RT3/RT4 gray) and digit cells light
//     while the alert strength reaches them. Alerts the detector reports
//     muted are never displayed — every band but laser, no dimmed row, no
//     marker — and a new K identity must additionally stay unmuted for
//     SANDBOX_K_CONFIRM_MS before it is shown or blipped, so a first frame
//     that arrives ahead of the detector's mute classification cannot
//     flash the panel. With nothing displayable the panel stays on the
//     connected face.
//   Single displayed R8/R8W alert with a reported direction: the
//     front/rear/side screen from screen_art.h replaces the band screen,
//     in the band color, strength cells and all — the default art keeps
//     the face and adds the arrow on the right. R3/R3W and R4/R4W never
//     show direction, and the band screen stays when the R8 reports no
//     direction or 2+ alerts are displayed.
//   New radar signal, once per tracked identity — a single blip, never a
//     repeating flash: a new unmuted Ka lights the top half of the panel
//     (rows 0-2) full-brightness red for 80 ms; a new K identity that
//     survives its unmuted hold-off lights only row 0 amber for 80 ms.
//     Muted signals and continuing identity updates never blip.
//   Laser: the laser screen at full-brightness red while active — all '#'
//     by default, which is the whole panel. Laser ignores mute states and
//     never trades its screen for a direction hint.
//
// Protocol facts (UUIDs, alert grammar, connection procedure) come from this
// repo's recovered R/TACH 1.0.9 contract; see docs/protocol.md. Real-R8W
// behavior is hardware-unverified — serial-log anything surprising.

#include "r8w_monitor.h"
#include "ble_panel.h"
#include "config_store.h"
#include "hud_display.h"
#include "hud_touch.h"
#include "panel_json.h"
#include "r8w_monitor_contract.hpp"
#include "screen_art.h"
#include "serial_panel.h"
#include "web_panel.h"

#include <Arduino.h>
#include <NimBLEDevice.h>

#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

extern "C" {
#include "esp_attr.h"
#include "esp_system.h"
#include "nimble/nimble/host/include/host/ble_hs.h"
#include "nimble/nimble/host/include/host/ble_store.h"
#include "nvs.h"
}

// ---------------------------------------------------------------- hardware

// Screen-art protocol still speaks a 10-wide grid to the companion app.
// The AMOLED HUD does not render that grid.
constexpr uint16_t kMatrixWidth = 10;
static_assert(kMatrixWidth == r8w_monitor_contract::screen_columns,
              "screen art no longer matches the panel protocol");

constexpr uint32_t kStartupSmileyMs = 1600;
constexpr uint8_t kStartupSmileyPeak = 200;

// Bench escape hatch. When 1, every boot forgets the locked detector and
// deletes all bonds, so a different detector pairs without a flash erase.
// This deliberately defeats the fail-closed, pair-once enrollment guarantee
// that most of this file exists to enforce: with it on, any supported
// detector advertising at boot can take the link. Set it back to 0 before
// this leaves the bench.
#ifndef SANDBOX_ALLOW_REPAIRING
#define SANDBOX_ALLOW_REPAIRING 0
#endif

// Bring-up aid. Drives every pixel through solid red/green/blue at boot before
// the greeting. The greeting alone is a poor liveness signal: 8 pixels at 19%
// of a warm amber, sheared across a panel wider than the art, and it never
// touches pixels past index 31.
//   0 = off
//   1 = one red/green/blue pass, then boot normally
//   2 = hold: cycle red/green/blue/off forever and never finish booting, so
//       the panel sits in a steady known state long enough to probe with a
//       meter. No BLE, no enrollment, no detector — probe mode only.
#ifndef SANDBOX_PANEL_SELFTEST
#define SANDBOX_PANEL_SELFTEST 1
#endif

// Periodic liveness line. Native USB does not reset the chip when a monitor
// connects, and the boot banner prints once, so a monitor opened even a second
// late sees nothing and keeps seeing nothing — the idle loop is otherwise
// silent. Without this, "connected late" is indistinguishable from "dead".
#ifndef SANDBOX_BRINGUP_HEARTBEAT
#define SANDBOX_BRINGUP_HEARTBEAT 1
#endif

// Face brightness, bob period, K-band hold-off, and quiet-on-connect moved
// to config_store.cpp: they are runtime settings now (the companion app
// changes them over BLE), and the SANDBOX_* macros there are only their
// defaults for a unit with no saved configuration.

// Display brightness should drop to minimum on connect too, but the
// recovered contract confirms no SETC index for the dimmer — only volume
// (101) and dashboard mode (1) are known, and writing a guessed index would
// change some arbitrary setting on the detector. Capture the app changing
// the dimmer (tools/rtach_capture) and put the observed index here; -1
// leaves the detector's display untouched.
#ifndef SANDBOX_DIMMER_SETC_INDEX
#define SANDBOX_DIMMER_SETC_INDEX -1
#endif
#ifndef SANDBOX_DIMMER_SETC_VALUE
#define SANDBOX_DIMMER_SETC_VALUE 0
#endif

// A unit that has never been claimed by a phone accepts its first phone
// bond only during this window after power-on, then goes quiet (the BLE
// panel stops advertising — it does not keep looking). Power-cycle for a
// fresh window, or hold BOOT for the re-pairing window below. An owned
// unit advertises for its owner indefinitely.
#ifndef SANDBOX_PHONE_CLAIM_WINDOW_MS
#define SANDBOX_PHONE_CLAIM_WINDOW_MS 60000
#endif

// How long the explicit re-pairing window (BOOT held ~3 s, or the owner's
// phone-window! command) accepts a replacement phone. Opening it forgets
// the current owner.
#ifndef SANDBOX_PHONE_REPAIR_WINDOW_MS
#define SANDBOX_PHONE_REPAIR_WINDOW_MS 300000
#endif

namespace {

using r8w_monitor_contract::AttentionBand;
using r8w_monitor_contract::AttentionIdentityTracker;
using r8w_monitor_contract::AttentionSignal;
using r8w_monitor_contract::DetectorModel;
using r8w_monitor_contract::Screen;
using r8w_monitor_contract::attention_identity_length;
using r8w_monitor_contract::attention_window_active;
using r8w_monitor_contract::classify_advertised_detector_model;
using r8w_monitor_contract::classify_software_revision_model;
using r8w_monitor_contract::detector_model_name;
using r8w_monitor_contract::parse_screen;
using r8w_monitor_contract::screen_rows;
using r8w_monitor_contract::screen_valid;
using r8w_monitor_contract::should_render_direction;
using r8w_monitor_contract::strict_decimal_code;
using r8w_monitor_contract::supported_detector;

// ------------------------------------------------------------ BLE contract

constexpr const char* kAlertUuid = "6eb675ab-8bd1-1b9a-7444-621e52ec6823";
constexpr const char* kStatusUuid = "6c290d2e-1c03-aca1-ab48-a9b908bae79e";
constexpr const char* kSettings1Uuid = "2d86686a-53dc-25b3-0c4a-f0e10c8dee20";
constexpr const char* kSettings2Uuid = "5a87b4ef-3bfa-76a8-e642-92933c31434f";
constexpr const char* kSettings3Uuid = "15005991-b131-3396-014c-664c9867b917";
// Command channel (recovered R/TACH contract): exact UTF-8, no framing or
// terminator, write without response. Responses are UTF-8 RDrespACK /
// RDrespNAK:<code> and report lines.
constexpr const char* kCommandWriteUuid = "2c86686a-53dc-25b3-0c4a-f0e10c8dee20";
constexpr const char* kCommandResponseUuid =
    "5987b4ef-3bfa-76a8-e642-92933c31434f";
constexpr const char* kFirmwareRevUuid = "00002a26-0000-1000-8000-00805f9b34fb";
constexpr const char* kSoftwareRevUuid = "00002a28-0000-1000-8000-00805f9b34fb";

constexpr uint32_t kScanDurationMs = 10000;
constexpr uint16_t kScanIntervalMs = 100;
constexpr uint16_t kScanWindowMs = 100;
constexpr uint16_t kRequestedMtu = 512;
constexpr uint32_t kConnectTimeoutMs = 10000;
constexpr uint32_t kDisconnectTimeoutMs = 5000;
constexpr uint32_t kSecurityRestoreTimeoutMs = 5000;
constexpr uint32_t kPostConnectDelayMs = 500;
constexpr uint32_t kMtuExchangeTimeoutMs = 5000;
constexpr uint32_t kPostMtuDelayMs = 500;
constexpr uint32_t kBackoffMs = 3000;
constexpr uint8_t kScanStartRestartLimit = 10;

// ---------------------------------------------------------- peer enrollment

// NimBLE stores bond keys in NVS, but its normal secureConnection() helper can
// delete a stale bond and retry pairing. Keep an independent, versioned target
// latch so losing a bond can never silently reopen enrollment.
constexpr const char* kEnrollmentNamespace = "r8w-monitor";
constexpr const char* kEnrollmentKey = "peer-lock";
constexpr uint32_t kEnrollmentMagic = 0x5238574cUL;  // "R8WL"
constexpr uint8_t kEnrollmentVersion = 1;
constexpr uint8_t kPairingPendingAddressType = 0xff;

struct EnrollmentRecord {
    uint32_t magic = kEnrollmentMagic;
    uint8_t version = kEnrollmentVersion;
    uint8_t address_type = 0;
    char address[18] = {0};
    uint32_t checksum = 0;
};

static_assert(offsetof(EnrollmentRecord, checksum) == 24,
              "EnrollmentRecord layout changed");
static_assert(sizeof(EnrollmentRecord) == 28,
              "EnrollmentRecord size changed");

enum class EnrollmentState : uint8_t { open, locked, fault };

std::atomic<EnrollmentState> enrollment_state{EnrollmentState::fault};
NimBLEAddress enrolled_address;
std::atomic<bool> enrollment_latched{false};
std::atomic<bool> locked_security_failed{false};
ble_store_write_fn* original_store_write = nullptr;
ble_store_delete_fn* original_store_delete = nullptr;

// ------------------------------------------------------- phone ownership
// The companion app's first-phone lock, mirroring the detector enrollment
// pattern: one owner identity in NVS, adopted from the first phone to bond
// inside a window. Unlike the detector, the phone is a convenience — a
// lost phone bond degrades to "unclaimed", never to a fault.
constexpr const char* kPhoneLockKey = "phone-lock";
NimBLEAddress owner_phone_address;      // loop task; valid iff owner_enrolled
std::atomic<bool> owner_enrolled{false};

// Raw identity bytes for the bond-store guard, which runs on the NimBLE
// host task and cannot touch the NimBLEAddress objects the loop task
// mutates. Each is written before its published flag flips true.
uint8_t owner_addr_val[6] = {0};
uint8_t owner_addr_type = 0;
uint8_t detector_addr_val[6] = {0};
uint8_t detector_addr_type = 0;

// Guard session state (host task reads, loop task writes).
std::atomic<bool> guard_allow_phone{false};         // claim/repair window
std::atomic<bool> detector_pairing_session{false};  // masks phone bonding
// One-shot allowance for a specific sanctioned bond delete (owner swap,
// detector unpair, rejected-candidate cleanup) while the guard is latched.
uint8_t guard_delete_val[6] = {0};
uint8_t guard_delete_type = 0;
std::atomic<bool> guard_delete_armed{false};

// Re-pairing window (loop task only; the guard sees it through
// guard_allow_phone, recomputed every loop pass).
bool repair_window_open = false;
uint32_t repair_window_until_ms = 0;
// Latched once the power-on claim window has lapsed. Without this, the
// "millis() below the window" test would say yes again every time millis()
// wraps (~49.7 days of uptime), silently reopening an unclaimed unit.
bool claim_window_expired = false;

// ------------------------------------------------------------ link states

enum class LinkState : uint8_t { scanning, connecting, connected, backoff };

const char* link_state_name(LinkState state) {
    switch (state) {
        case LinkState::scanning: return "scanning";
        case LinkState::connecting: return "connecting";
        case LinkState::connected: return "connected";
        case LinkState::backoff: return "backoff";
    }
    return "?";
}

// ------------------------------------------------------------ display mode

// The mode now lives in the runtime config blob (config_store.h); only the
// loop task reads or writes it, like every other configuration surface.
const char* display_mode_name(MonitorDisplayMode mode) {
    return mode == MonitorDisplayMode::silent ? "silent" : "normal";
}

MonitorDisplayMode current_display_mode() {
    return static_cast<MonitorDisplayMode>(monitor_config().display_mode);
}

// ------------------------------------------------------- alert frame model

constexpr size_t kAlertSlots = 4;
constexpr size_t kAlertFields = 9;
constexpr uint32_t kAlertExpiryMs = 4000;

struct AlertSlot {
    bool active = false;
    char band[8] = {0};
    char id[12] = {0};      // alert_id, used for attention identity tracking
    char raw[16] = {0};     // raw_value, primary identity anchor
    char info[16] = {0};    // radar frequency / laser identifier
    uint8_t rssi = 0;       // 1..8, 0 = invalid (renders no bar)
    uint8_t mute_type = 0;  // 1..6, 0 = unknown
    char direction = '0';
};

struct AlertFrame {
    AlertSlot slots[kAlertSlots];
    uint8_t active_count = 0;
};

enum class Band : uint8_t { x, k, ka, laser, other };

Band classify_band(const char* band) {
    char upper[8] = {0};
    for (size_t i = 0; band[i] != '\0' && i < sizeof(upper) - 1; ++i) {
        upper[i] = static_cast<char>(toupper(static_cast<unsigned char>(band[i])));
    }
    if (strncmp(upper, "KA", 2) == 0) return Band::ka;
    if (upper[0] == 'K' && (upper[1] == '\0' || upper[1] == ' ')) return Band::k;
    if (strcmp(upper, "X") == 0) return Band::x;
    if (strcmp(upper, "LASER") == 0) return Band::laser;
    return Band::other;
}

bool is_muted(uint8_t mute_type) { return mute_type >= 2 && mute_type <= 6; }

// ------------------------------------------------- notification mailboxes

// Notify callbacks run on the NimBLE host task; loop() consumes the latest
// payload under a spinlock. Newer payloads overwrite unread ones by design —
// the display only ever wants the most recent frame.
struct PayloadMailbox {
    portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    uint8_t data[512];
    size_t len = 0;
    uint32_t seq = 0;
    uint32_t consumed_seq = 0;

    void post(const uint8_t* payload, size_t payload_len) {
        if (payload_len > sizeof(data)) payload_len = sizeof(data);
        portENTER_CRITICAL(&mux);
        memcpy(data, payload, payload_len);
        len = payload_len;
        ++seq;
        portEXIT_CRITICAL(&mux);
    }

    // Returns false when nothing new arrived since the last take().
    bool take(uint8_t* out, size_t out_size, size_t& out_len) {
        bool fresh = false;
        portENTER_CRITICAL(&mux);
        if (seq != consumed_seq) {
            out_len = len < out_size ? len : out_size;
            memcpy(out, data, out_len);
            consumed_seq = seq;
            fresh = true;
        }
        portEXIT_CRITICAL(&mux);
        return fresh;
    }

    void reset() {
        portENTER_CRITICAL(&mux);
        consumed_seq = seq;
        len = 0;
        portEXIT_CRITICAL(&mux);
    }
};

PayloadMailbox alert_mailbox;
PayloadMailbox status_mailbox;
PayloadMailbox command_response_mailbox;

// ----------------------------------------------------------- shared state

std::atomic<bool> peer_found{false};
std::atomic<bool> peer_disconnected{false};
std::atomic<bool> mtu_exchanged{false};
// True only when no scan is running AND the host task has finished its
// scan-end handling; onResult-initiated stop() emits no onScanEnd, so the
// flag is re-armed manually in drop_connection().
std::atomic<bool> scan_idle{true};

// The visual boot sequence plays on its own task so the link state machine
// starts scanning — and usually connecting — at power-on instead of after
// the greeting. While _active holds, only that task touches the strip;
// monitor_loop() repaints on the falling edge. _abort cuts the sequence
// short: a displayable alert must not wait out a greeting.
std::atomic<bool> boot_animation_active{false};
std::atomic<bool> boot_animation_abort{false};

NimBLEAddress peer_address;
char peer_name[64] = {0};
DetectorModel advertised_detector_model = DetectorModel::unknown;
// Direction capability is granted only after Software Revision confirms R8.
DetectorModel peer_detector_model = DetectorModel::unknown;
// Captured at connect for the protocol's info? response; cleared with the
// link so a stale revision can never describe a different detector.
char detector_fw_rev[33] = {0};
char detector_sw_rev[33] = {0};

NimBLEClient* client = nullptr;
NimBLERemoteCharacteristic* alert_char = nullptr;
NimBLERemoteCharacteristic* status_char = nullptr;
NimBLERemoteCharacteristic* command_response_char = nullptr;

LinkState link_state = LinkState::scanning;
uint32_t backoff_until_ms = 0;
uint32_t connected_since_ms = 0;
uint8_t scan_start_failures = 0;
bool ble_runtime_ready = false;

AlertFrame current_alerts;
uint32_t last_alert_frame_ms = 0;
uint32_t current_alert_expiry_ms = kAlertExpiryMs;
bool external_direction_enabled = false;
bool display_dirty = true;

uint8_t road_speed_limit = 0;
bool road_speed_mph = true;
char road_street[32] = {0};
char waze_text[48] = {0};
uint32_t waze_until_ms = 0;
constexpr uint32_t kWazeExpiryMs = 90000;
char waze_dismissed[48] = {0};

// HUD-local mute/lockout (the recovered Uniden write for these is not
// in this tree). Mute lasts for this encounter; lockout lasts the session.
constexpr uint8_t kLocalMuteMax = 4;
constexpr uint8_t kLocalLockoutMax = 16;
char local_muted[kLocalMuteMax][attention_identity_length] = {};
uint8_t local_muted_count = 0;
char local_lockout[kLocalLockoutMax][attention_identity_length] = {};
uint8_t local_lockout_count = 0;

bool touch_mock_active = false;
uint8_t touch_mock_step = 0;
uint32_t touch_mock_step_ms = 0;
constexpr uint32_t kTouchMockStepMs = 400;

bool time_reached(uint32_t now, uint32_t target) {
    return static_cast<uint32_t>(now - target) < 0x80000000UL;
}

uint8_t stable_address_type(uint8_t observed_type) {
    // NimBLE may report resolved public/random identity types as 2/3. Its bond
    // store uses the corresponding stable 0/1 type.
    return observed_type <= 3 ? (observed_type & 1U) : observed_type;
}

bool same_identity(const NimBLEAddress& left, const NimBLEAddress& right) {
    return stable_address_type(left.getType()) ==
               stable_address_type(right.getType()) &&
           memcmp(left.getVal(), right.getVal(), 6) == 0;
}

NimBLEAddress stable_identity(const NimBLEAddress& address) {
    return NimBLEAddress(address.toString(),
                         stable_address_type(address.getType()));
}

uint32_t enrollment_checksum(const EnrollmentRecord& record) {
    uint32_t hash = 2166136261UL;
    const auto* bytes = reinterpret_cast<const uint8_t*>(&record);
    for (size_t i = 0; i < offsetof(EnrollmentRecord, checksum); ++i) {
        hash ^= bytes[i];
        hash *= 16777619UL;
    }
    return hash;
}

bool valid_address_text(const char* address) {
    for (size_t i = 0; i < 17; ++i) {
        const char c = address[i];
        if (i == 2 || i == 5 || i == 8 || i == 11 || i == 14) {
            if (c != ':') return false;
        } else {
            const bool digit = c >= '0' && c <= '9';
            const bool lower = c >= 'a' && c <= 'f';
            const bool upper = c >= 'A' && c <= 'F';
            if (!digit && !lower && !upper) return false;
        }
    }
    return address[17] == '\0';
}

bool valid_enrollment_record(const EnrollmentRecord& record) {
    if (record.magic != kEnrollmentMagic ||
        record.version != kEnrollmentVersion ||
        record.checksum != enrollment_checksum(record)) {
        return false;
    }
    if (record.address_type == kPairingPendingAddressType) {
        for (char value : record.address) {
            if (value != '\0') return false;
        }
        return true;
    }
    return record.address_type <= 1 && valid_address_text(record.address);
}

bool pairing_pending_record(const EnrollmentRecord& record) {
    return record.address_type == kPairingPendingAddressType;
}

// The detector lock and the phone lock share one record format and these
// key-parameterized helpers.
bool read_identity_record(const char* key, EnrollmentRecord& record,
                          bool& present) {
    nvs_handle_t handle = 0;
    esp_err_t rc = nvs_open(kEnrollmentNamespace, NVS_READONLY, &handle);
    if (rc == ESP_ERR_NVS_NOT_FOUND) {
        present = false;
        return true;
    }
    if (rc != ESP_OK) return false;

    size_t stored_size = 0;
    rc = nvs_get_blob(handle, key, nullptr, &stored_size);
    if (rc == ESP_ERR_NVS_NOT_FOUND) {
        present = false;
        nvs_close(handle);
        return true;
    }
    if (rc != ESP_OK) {
        nvs_close(handle);
        return false;
    }

    present = true;
    const bool size_ok = stored_size == sizeof(record);
    if (size_ok) {
        rc = nvs_get_blob(handle, key, &record, &stored_size);
    }
    const bool ok = size_ok && rc == ESP_OK && stored_size == sizeof(record);
    nvs_close(handle);
    return ok;
}

bool write_identity_record(const char* key, const EnrollmentRecord& record) {
    nvs_handle_t handle = 0;
    esp_err_t rc = nvs_open(kEnrollmentNamespace, NVS_READWRITE, &handle);
    if (rc != ESP_OK) return false;
    rc = nvs_set_blob(handle, key, &record, sizeof(record));
    if (rc == ESP_OK) rc = nvs_commit(handle);
    nvs_close(handle);
    return rc == ESP_OK;
}

bool erase_identity_record(const char* key) {
    nvs_handle_t handle = 0;
    esp_err_t rc = nvs_open(kEnrollmentNamespace, NVS_READWRITE, &handle);
    if (rc != ESP_OK) return false;
    rc = nvs_erase_key(handle, key);
    if (rc == ESP_ERR_NVS_NOT_FOUND) rc = ESP_OK;
    if (rc == ESP_OK) rc = nvs_commit(handle);
    nvs_close(handle);
    return rc == ESP_OK;
}

bool read_enrollment_record(EnrollmentRecord& record, bool& present) {
    return read_identity_record(kEnrollmentKey, record, present);
}

bool write_enrollment_record(const EnrollmentRecord& record) {
    return write_identity_record(kEnrollmentKey, record);
}

bool write_pairing_pending_record() {
    EnrollmentRecord record{};
    record.address_type = kPairingPendingAddressType;
    record.checksum = enrollment_checksum(record);
    return write_enrollment_record(record);
}

bool clear_pairing_pending_record() {
    nvs_handle_t handle = 0;
    esp_err_t rc = nvs_open(kEnrollmentNamespace, NVS_READWRITE, &handle);
    if (rc != ESP_OK) return false;
    rc = nvs_erase_key(handle, kEnrollmentKey);
    // "Absent" is the state this function exists to produce, so a missing key
    // is success, not failure. It is absent on a factory-fresh board, and on
    // every boot after SANDBOX_ALLOW_REPAIRING has already cleared it — both
    // of which would otherwise latch a permanent enrollment fault and stop
    // the scanner looking at any advertisement at all.
    if (rc == ESP_ERR_NVS_NOT_FOUND) rc = ESP_OK;
    if (rc == ESP_OK) rc = nvs_commit(handle);
    nvs_close(handle);
    return rc == ESP_OK;
}

struct SecurityInventory {
    ble_addr_t our_addresses[CONFIG_BT_NIMBLE_MAX_BONDS]{};
    int our_count = 0;
    int peer_count = 0;
};

bool read_security_inventory(SecurityInventory& inventory) {
    inventory.our_count = 0;
    inventory.peer_count = 0;
    int rc = ble_store_util_bonded_peers(
        inventory.our_addresses, &inventory.our_count,
        CONFIG_BT_NIMBLE_MAX_BONDS);
    if (rc != 0) return false;
    rc = ble_store_util_count(BLE_STORE_OBJ_TYPE_PEER_SEC,
                              &inventory.peer_count);
    return rc == 0 && inventory.our_count >= 0 &&
           inventory.our_count <= CONFIG_BT_NIMBLE_MAX_BONDS &&
           inventory.peer_count >= 0 &&
           inventory.peer_count <= CONFIG_BT_NIMBLE_MAX_BONDS;
}

// Since the owner phone joined the bond table, "the detector's bond is the
// only one" became "every bond is the detector or the owner, no partial
// pairs, at most two." Anything else is either a fault (detector safety
// invariant) or a foreign remnant the boot pass sweeps.
bool inventory_accounted(const SecurityInventory& inventory,
                         const NimBLEAddress& detector,
                         bool& detector_found) {
    detector_found = false;
    if (inventory.our_count != inventory.peer_count) return false;
    if (inventory.our_count > 2) return false;
    for (int i = 0; i < inventory.our_count; ++i) {
        const NimBLEAddress address(inventory.our_addresses[i]);
        if (same_identity(address, detector)) {
            detector_found = true;
            continue;
        }
        if (owner_enrolled.load() &&
            same_identity(address, owner_phone_address)) {
            continue;
        }
        return false;
    }
    return true;
}

bool peer_ltk_present(const NimBLEAddress& identity) {
    const NimBLEAddress stable = stable_identity(identity);
    ble_store_key_sec key{};
    key.peer_addr = *stable.getBase();
    ble_store_value_sec value{};
    return ble_store_read_peer_sec(&key, &value) == 0 && value.ltk_present;
}

bool enrollment_bond_is_usable(const NimBLEAddress& identity) {
    SecurityInventory inventory;
    bool detector_found = false;
    return read_security_inventory(inventory) &&
           inventory_accounted(inventory, identity, detector_found) &&
           detector_found && peer_ltk_present(identity);
}

// --------------------------------------------------------- owner lifecycle

void set_owner(const NimBLEAddress& identity) {
    owner_phone_address = stable_identity(identity);
    memcpy(owner_addr_val, owner_phone_address.getVal(), 6);
    owner_addr_type = stable_address_type(owner_phone_address.getType());
    owner_enrolled.store(true);
}

void clear_owner() {
    owner_enrolled.store(false);
    owner_phone_address = NimBLEAddress();
}

bool persist_owner_lock(const NimBLEAddress& identity) {
    EnrollmentRecord record{};
    const NimBLEAddress stable = stable_identity(identity);
    record.address_type = stable.getType();
    snprintf(record.address, sizeof(record.address), "%s",
             stable.toString().c_str());
    record.checksum = enrollment_checksum(record);
    if (!write_identity_record(kPhoneLockKey, record)) return false;
    set_owner(identity);
    return true;
}

// One-shot sanctioned delete of a specific bond while the guard is latched.
bool guarded_delete_bond(const NimBLEAddress& identity) {
    const NimBLEAddress stable = stable_identity(identity);
    memcpy(guard_delete_val, stable.getVal(), 6);
    guard_delete_type = stable.getType();
    guard_delete_armed.store(true);
    const bool ok = NimBLEDevice::deleteBond(identity);
    guard_delete_armed.store(false);
    return ok;
}

void initialize_owner() {
    clear_owner();
    EnrollmentRecord record{};
    bool present = false;
    if (!read_identity_record(kPhoneLockKey, record, present) || !present) {
        return;
    }
    if (!valid_enrollment_record(record) || pairing_pending_record(record)) {
        erase_identity_record(kPhoneLockKey);
        Serial.println("OWNER phone record invalid; cleared");
        return;
    }
    const NimBLEAddress address(std::string(record.address),
                                record.address_type);
    // The owner's bond must still exist. A lost phone bond degrades to
    // "unclaimed" (the claim window reopens next power-on) — the phone is
    // a convenience, only the detector lock is fail-closed.
    if (!peer_ltk_present(address)) {
        erase_identity_record(kPhoneLockKey);
        Serial.println("OWNER phone bond missing; unit is unclaimed again");
        return;
    }
    set_owner(address);
    Serial.printf("OWNER phone: %s\n",
                  owner_phone_address.toString().c_str());
}

// Delete any bond that is neither the enrolled detector nor the owner
// phone — the remnant of an interrupted phone pairing. Runs before the
// guard is installed, so the deletes pass.
void sweep_foreign_bonds() {
    SecurityInventory inventory;
    if (!read_security_inventory(inventory)) return;
    for (int i = 0; i < inventory.our_count; ++i) {
        const NimBLEAddress address(inventory.our_addresses[i]);
        if (enrollment_latched.load() &&
            same_identity(address, enrolled_address)) {
            continue;
        }
        if (owner_enrolled.load() &&
            same_identity(address, owner_phone_address)) {
            continue;
        }
        Serial.printf("BOND foreign %s deleted (interrupted pairing?)\n",
                      address.toString().c_str());
        NimBLEDevice::deleteBond(address);
    }
}

void mark_enrollment_fault(const char* why) {
    enrollment_state.store(EnrollmentState::fault);
    link_state = LinkState::backoff;
    display_dirty = true;
    Serial.printf("ENROLLMENT FAULT: %s; erase flash to pair again\n", why);
}

bool persist_enrollment_lock(const NimBLEAddress& identity) {
    // Latch RAM before any fallible persistence work. Once pairing succeeds,
    // this boot must never regain permission to pair a second detector.
    enrolled_address = stable_identity(identity);
    memcpy(detector_addr_val, enrolled_address.getVal(), 6);
    detector_addr_type = stable_address_type(enrolled_address.getType());
    enrollment_latched.store(true);
    enrollment_state.store(EnrollmentState::locked);

    // Persist the independent lock before validating NimBLE's indexed identity
    // and peer LTK. If its key-store write was partial, the next boot must fault
    // rather than mistake the missing bond for a factory-fresh board.
    EnrollmentRecord record{};
    record.address_type = enrolled_address.getType();
    snprintf(record.address, sizeof(record.address), "%s",
             enrolled_address.toString().c_str());
    record.checksum = enrollment_checksum(record);
    if (!write_enrollment_record(record)) {
        mark_enrollment_fault("could not persist detector lock");
        return false;
    }

    if (!enrollment_bond_is_usable(enrolled_address)) {
        mark_enrollment_fault("new bond is incomplete or not unique");
        return false;
    }
    Serial.printf("ENROLLMENT LOCKED to %s; erase flash to pair another\n",
                  enrolled_address.toString().c_str());
    return true;
}

// Pairing keys are written before NimBLE reports security completion. Capture
// a new sole bond on every exit path so a disconnect at that boundary cannot
// reopen name-based enrollment and pair a second detector. The owner phone's
// bond is excluded from the count: it is never a detector candidate, and it
// may legitimately exist before the first detector pairs (a phone claimed
// during the power-on window).
//
// `expected` is the detector we are pairing with, when known: only that
// identity may be latched. Without it, a phone whose keys landed in this
// same window but whose ownership verdict has not been processed yet (the
// verdict crosses tasks through a mailbox) would look like an unclaimed
// bond and could be locked in as "the detector".
bool latch_new_bond_if_present(const NimBLEAddress* expected) {
    SecurityInventory inventory;
    if (!read_security_inventory(inventory)) {
        mark_enrollment_fault("could not read security store after pairing");
        return true;
    }
    NimBLEAddress candidate;
    int candidate_count = 0;
    int foreign_count = 0;
    for (int i = 0; i < inventory.our_count; ++i) {
        const NimBLEAddress address(inventory.our_addresses[i]);
        if (owner_enrolled.load() &&
            same_identity(address, owner_phone_address)) {
            continue;
        }
        if (expected != nullptr && !same_identity(address, *expected)) {
            // Not the detector we are talking to: almost certainly a phone
            // mid-claim. Leave it alone (the boot sweep tidies strays) and
            // do not let it stand in for the detector.
            ++foreign_count;
            continue;
        }
        candidate = address;
        ++candidate_count;
    }
    if (candidate_count == 0) return foreign_count > 0;
    if (candidate_count == 1 &&
        inventory.our_count == inventory.peer_count) {
        persist_enrollment_lock(candidate);
    } else {
        mark_enrollment_fault(
            "partial or multiple bonds appeared during first pairing");
    }
    return true;
}

void initialize_enrollment() {
#if SANDBOX_ALLOW_REPAIRING
    // Runs before anything latches and before install_bond_store_guard(), so
    // the delete is still permitted: guarded_store_delete() rejects security
    // deletes once enrollment_latched is set. The lock is still written after
    // a successful pairing, which keeps the link stable for the rest of the
    // session; only a reboot reopens enrollment. The bench wipe takes the
    // owner phone with it: deleteAllBonds() removes its bond too, so the
    // stale phone-lock must not survive to fake an owner.
    Serial.println(
        "ENROLLMENT UNLOCKED (SANDBOX_ALLOW_REPAIRING=1): clearing detector "
        "lock, phone owner, and all bonds; will pair whatever advertises");
    if (!clear_pairing_pending_record()) {
        mark_enrollment_fault("could not clear detector lock for repairing");
        return;
    }
    erase_identity_record(kPhoneLockKey);
    clear_owner();
    NimBLEDevice::deleteAllBonds();
    enrollment_state.store(EnrollmentState::open);
    return;
#endif

    EnrollmentRecord record{};
    bool present = false;
    if (!read_enrollment_record(record, present)) {
        mark_enrollment_fault("could not read detector lock");
        return;
    }

    if (present) {
        if (!valid_enrollment_record(record)) {
            mark_enrollment_fault("detector lock is corrupt or unsupported");
            return;
        }
        if (pairing_pending_record(record)) {
            enrollment_latched.store(true);
            mark_enrollment_fault("first pairing was interrupted");
            return;
        }
        enrolled_address = NimBLEAddress(std::string(record.address),
                                         record.address_type);
        memcpy(detector_addr_val, enrolled_address.getVal(), 6);
        detector_addr_type =
            stable_address_type(enrolled_address.getType());
        enrollment_latched.store(true);
        // Interrupted phone pairings can leave a stray bond; sweep it
        // (pre-guard, so the delete passes) instead of faulting the
        // detector for a phone-side remnant.
        sweep_foreign_bonds();
        if (!enrollment_bond_is_usable(enrolled_address)) {
            mark_enrollment_fault("locked detector bond is missing or ambiguous");
            return;
        }
        enrollment_state.store(EnrollmentState::locked);
        Serial.printf("ENROLLMENT LOCKED to %s\n",
                      enrolled_address.toString().c_str());
        return;
    }

    SecurityInventory inventory;
    if (!read_security_inventory(inventory)) {
        mark_enrollment_fault("could not read existing security store");
        return;
    }
    // The owner phone's bond is not a detector: adoption counts only the
    // bonds that are not the owner.
    NimBLEAddress adoptable;
    int adoptable_count = 0;
    for (int i = 0; i < inventory.our_count; ++i) {
        const NimBLEAddress address(inventory.our_addresses[i]);
        if (owner_enrolled.load() &&
            same_identity(address, owner_phone_address)) {
            continue;
        }
        adoptable = address;
        ++adoptable_count;
    }
    if (adoptable_count == 0) {
        enrollment_state.store(EnrollmentState::open);
        Serial.println(
            "ENROLLMENT OPEN: pair one R3/R3W/R4/R4W/R8/R8W detector");
        return;
    }
    if (adoptable_count == 1 && inventory.our_count == inventory.peer_count) {
        Serial.println("ENROLLMENT adopting existing NimBLE bond");
        persist_enrollment_lock(adoptable);
        return;
    }
    mark_enrollment_fault("partial or multiple existing detector bonds");
}

bool security_store_object(int object_type) {
    return object_type == BLE_STORE_OBJ_TYPE_OUR_SEC ||
           object_type == BLE_STORE_OBJ_TYPE_PEER_SEC;
}

// Host-task identity compares against the loop task's published raw bytes.
bool raw_matches(const ble_addr_t& address, const uint8_t value[6],
                 uint8_t type) {
    return stable_address_type(address.type) == type &&
           memcmp(address.val, value, 6) == 0;
}

bool raw_is_detector(const ble_addr_t& address) {
    return enrollment_latched.load() &&
           raw_matches(address, detector_addr_val, detector_addr_type);
}

bool raw_is_owner(const ble_addr_t& address) {
    return owner_enrolled.load() &&
           raw_matches(address, owner_addr_val, owner_addr_type);
}

// The identity-aware bond-store guard. Before the detector latches, open
// enrollment passes everything (first pairing, bench repairing). Once
// latched:
//   - the owner phone's own key refreshes pass (RPA phones re-derive keys);
//   - a new phone's keys pass only while the claim/repair window is open
//     and never for the detector's identity (and a concurrent first
//     detector pairing masks the window, so two new bonds can't appear in
//     one inventory pass);
//   - a rejected write faults the detector link ONLY when it targeted the
//     detector's identity — a stranger's doomed pairing attempt against
//     the GATT server must not take the detector down with it.
int guarded_store_write(int object_type, const union ble_store_value* value) {
    if (security_store_object(object_type) && enrollment_latched.load()) {
        const ble_addr_t& peer = value->sec.peer_addr;
        const bool allowed =
            raw_is_owner(peer) ||
            (guard_allow_phone.load() && !raw_is_detector(peer));
        if (!allowed) {
            if (raw_is_detector(peer)) {
                locked_security_failed.store(true);
            } else {
                Serial.println("GUARD rejected foreign bond write");
            }
            return BLE_HS_EREJECT;
        }
    }
    return original_store_write != nullptr
               ? original_store_write(object_type, value)
               : BLE_HS_ENOTSUP;
}

int guarded_store_delete(int object_type, const union ble_store_key* key) {
    if (security_store_object(object_type) && enrollment_latched.load()) {
        const ble_addr_t& peer = key->sec.peer_addr;
        const bool allowed =
            (guard_delete_armed.load() &&
             raw_matches(peer, guard_delete_val, guard_delete_type)) ||
            (guard_allow_phone.load() && !raw_is_detector(peer));
        if (!allowed) {
            if (raw_is_detector(peer)) {
                locked_security_failed.store(true);
            } else {
                Serial.println("GUARD rejected foreign bond delete");
            }
            return BLE_HS_EREJECT;
        }
    }
    return original_store_delete != nullptr
               ? original_store_delete(object_type, key)
               : BLE_HS_ENOTSUP;
}

bool install_bond_store_guard() {
    original_store_write = ble_hs_cfg.store_write_cb;
    original_store_delete = ble_hs_cfg.store_delete_cb;
    if (original_store_write == nullptr || original_store_delete == nullptr) {
        return false;
    }
    ble_hs_cfg.store_write_cb = guarded_store_write;
    ble_hs_cfg.store_delete_cb = guarded_store_delete;
    return true;
}

// ------------------------------------------------ radar attention tracking

AttentionIdentityTracker attention_tracker;
AttentionBand attention_band = AttentionBand::none;
uint32_t attention_started_ms = 0;

// Identity = band + alert id + frequency, compared case-insensitively: rssi,
// direction, mute changes, and slot reorders must not retrigger the flash
// (production rule; a second frequency of the same id is a new signal, and
// so is Ka POP confirming into KA). The raw value anchors the frequency —
// alert ids are not globally unique — with info as the fallback.
void attention_identity_key(const AlertSlot& slot, char* out,
                            size_t out_size) {
    snprintf(out, out_size, "%s|%s|%s", slot.band, slot.id,
             slot.raw[0] != '\0' ? slot.raw : slot.info);
    for (size_t i = 0; out[i] != '\0'; ++i) {
        out[i] = static_cast<char>(toupper(static_cast<unsigned char>(out[i])));
    }
}

bool identity_in_list(const char list[][attention_identity_length],
                      uint8_t count, const char* key) {
    for (uint8_t i = 0; i < count; ++i) {
        if (strcmp(list[i], key) == 0) return true;
    }
    return false;
}

void remember_identity(char list[][attention_identity_length], uint8_t& count,
                       uint8_t cap, const char* key) {
    if (key[0] == '\0') return;
    if (identity_in_list(list, count, key)) return;
    if (count >= cap) return;
    snprintf(list[count], attention_identity_length, "%s", key);
    ++count;
}

bool local_hidden(const AlertSlot& slot) {
    char key[attention_identity_length] = {0};
    attention_identity_key(slot, key, sizeof(key));
    return identity_in_list(local_lockout, local_lockout_count, key) ||
           identity_in_list(local_muted, local_muted_count, key);
}

void prune_local_mutes(const AlertFrame& frame) {
    char kept[kLocalMuteMax][attention_identity_length] = {};
    uint8_t n = 0;
    for (uint8_t i = 0; i < local_muted_count; ++i) {
        bool still = false;
        for (const AlertSlot& slot : frame.slots) {
            if (!slot.active) continue;
            char key[attention_identity_length] = {0};
            attention_identity_key(slot, key, sizeof(key));
            if (strcmp(key, local_muted[i]) == 0) {
                still = true;
                break;
            }
        }
        if (still) {
            snprintf(kept[n], attention_identity_length, "%s", local_muted[i]);
            ++n;
        }
    }
    memcpy(local_muted, kept, sizeof(kept));
    local_muted_count = n;
}

bool band_display_enabled(Band band);  // defined with band_color below

void update_attention(const AlertFrame& frame, uint32_t now) {
    char keys[kAlertSlots][attention_identity_length] = {};
    AttentionSignal signals[kAlertSlots] = {};
    size_t count = 0;
    for (const AlertSlot& slot : frame.slots) {
        if (!slot.active) continue;
        const Band band = classify_band(slot.band);
        if (band != Band::k && band != Band::ka) continue;
        attention_identity_key(slot, keys[count], sizeof(keys[count]));
        signals[count].band = band == Band::ka ? AttentionBand::ka
                                                : AttentionBand::k;
        // Fail closed: only the detector's explicit unmuted state is eligible.
        signals[count].unmuted = slot.mute_type == 1;
        signals[count].identity = keys[count];
        ++count;
    }
    const AttentionBand introduced =
        attention_tracker.update(signals, count, now,
                                 monitor_config().k_confirm_ms);
    const bool active_ka_attention =
        attention_band == AttentionBand::ka &&
        attention_window_active(attention_band, attention_started_ms, now,
                                monitor_config().blip_ms);
    // The tracker above is always fed in full — the K hold-off bookkeeping
    // must not depend on cosmetic toggles — but the flash itself honors the
    // per-band blip switches and never fires for a band the user has hidden.
    const uint8_t blips = monitor_config().blip_flags;
    const bool flash_allowed =
        introduced == AttentionBand::ka
            ? (blips & kCfgBlipKa) != 0 && band_display_enabled(Band::ka)
            : (blips & kCfgBlipK) != 0 && band_display_enabled(Band::k);
    if (introduced != AttentionBand::none && flash_allowed &&
        !(introduced == AttentionBand::k && active_ka_attention)) {
        attention_band = introduced;
        attention_started_ms = now;
        display_dirty = true;
        Serial.printf("%s attention flash\n",
                      introduced == AttentionBand::ka ? "KA" : "K");
    }
}

bool attention_active(uint32_t now) {
    return attention_window_active(attention_band, attention_started_ms, now,
                                   monitor_config().blip_ms);
}

// The one display-eligibility rule: alerts the detector reports muted are
// never shown, and a K-band identity is only shown once it has survived its
// unmuted hold-off (see SANDBOX_K_CONFIRM_MS). Laser is the exception in
// the loud direction — it is the one band where a missed alert is worst,
// so it displays regardless of any reported mute state. Unknown mute codes
// fail visible so a grammar surprise from real hardware cannot blank a
// real alert — the serial log records the raw mute value either way.
bool alert_displayable(const AlertSlot& slot, uint32_t now) {
    if (local_hidden(slot)) return false;
    const Band band = classify_band(slot.band);
    if (band == Band::laser) return true;
    if (!band_display_enabled(band)) return false;
    if (is_muted(slot.mute_type)) return false;
    if (band != Band::k) return true;
    char key[attention_identity_length] = {0};
    attention_identity_key(slot, key, sizeof(key));
    return attention_tracker.k_identity_settled(key, now,
                                                monitor_config().k_confirm_ms);
}

// ------------------------------------------------------------- BLE events

class ScanHandler : public NimBLEScanCallbacks {
    void onResult(const NimBLEAdvertisedDevice* device) override {
        const std::string name = device->getName();
        const DetectorModel advertised_model =
            classify_advertised_detector_model(name.data(), name.size());
        Serial.printf("SEEN name=\"%s\" addr=%s rssi=%d connectable=%d\n",
                      name.c_str(),
                      device->getAddress().toString().c_str(),
                      device->getRSSI(), device->isConnectable() ? 1 : 0);
        if (peer_found.load()) return;
        if (!device->isConnectable()) return;
        const EnrollmentState state = enrollment_state.load();
        if (state == EnrollmentState::fault) return;
        if (state == EnrollmentState::locked) {
            // A saved identity is authoritative; do not fall back to a name
            // match even if another supported detector is advertising.
            if (!same_identity(device->getAddress(), enrolled_address)) return;
        } else {
            if (!supported_detector(advertised_model)) return;
        }
        peer_address = device->getAddress();
        advertised_detector_model = advertised_model;
        peer_detector_model = DetectorModel::unknown;
        snprintf(peer_name, sizeof(peer_name), "%s", name.c_str());
        Serial.printf("SELECT advertised_model=%s\n",
                      detector_model_name(advertised_detector_model));
        // NimBLE-Arduino 2.5.0 frees callback-only results after onResult
        // returns, and stop() with maxResults==0 would free the device this
        // callback still holds; retain one result until the next scan cycle
        // (same workaround as lib/rtach ble_client).
        NimBLEScan* scan = NimBLEDevice::getScan();
        scan->setMaxResults(1);
        scan->stop();
        peer_found.store(true);
    }

    void onScanEnd(const NimBLEScanResults&, int reason) override {
        Serial.printf("SCAN cycle ended (reason=%d)\n", reason);
        scan_idle.store(true);
    }
};

class ClientHandler : public NimBLEClientCallbacks {
    void onConnectFail(NimBLEClient*, int reason) override {
        Serial.printf("CONNECT failed (reason=%d)\n", reason);
        peer_disconnected.store(true);
    }

    void onDisconnect(NimBLEClient*, int reason) override {
        Serial.printf("DISCONNECT (reason=%d)\n", reason);
        peer_disconnected.store(true);
    }

    void onMTUChange(NimBLEClient*, uint16_t mtu) override {
        Serial.printf("MTU negotiated: %u\n", mtu);
        mtu_exchanged.store(true);
    }
};

ScanHandler scan_handler;
ClientHandler client_handler;

void on_notify(NimBLERemoteCharacteristic* characteristic, uint8_t* data,
               size_t len, bool) {
    if (characteristic == alert_char) {
        alert_mailbox.post(data, len);
    } else if (characteristic == status_char) {
        status_mailbox.post(data, len);
    } else if (characteristic == command_response_char) {
        command_response_mailbox.post(data, len);
    }
}

// ------------------------------------------------------------ alert parser

// Grammar (recovered R/TACH 1.0.9): payload = record *("&" record); record =
// "0" (inactive) or 9 comma-separated fields: detected_flag, alert_id,
// alert_type, rssi, raw_value, info, direction, mute_type, rcv_mode_status
// (last field may be absent). All-clear frame: "0&0&0&0".
bool parse_alert_payload(const uint8_t* payload, size_t len, AlertFrame& out) {
    char text[512];
    if (len >= sizeof(text)) len = sizeof(text) - 1;
    memcpy(text, payload, len);
    text[len] = '\0';
    // Trim trailing transport padding.
    size_t end = strlen(text);
    while (end > 0 && (text[end - 1] == '\r' || text[end - 1] == '\n')) {
        text[--end] = '\0';
    }
    if (end == 0) return false;

    out = AlertFrame{};
    char* cursor = text;
    for (size_t slot_index = 0; slot_index < kAlertSlots && cursor != nullptr;
         ++slot_index) {
        char* record = cursor;
        char* next = strchr(cursor, '&');
        if (next != nullptr) {
            *next = '\0';
            cursor = next + 1;
        } else {
            cursor = nullptr;
        }

        if (strcmp(record, "0") == 0 || record[0] == '\0') continue;

        // Split the record into at most 9 fields.
        const char* fields[kAlertFields] = {nullptr};
        size_t field_count = 0;
        char* field_cursor = record;
        while (field_cursor != nullptr && field_count < kAlertFields) {
            fields[field_count++] = field_cursor;
            char* comma = strchr(field_cursor, ',');
            if (comma != nullptr) {
                *comma = '\0';
                field_cursor = comma + 1;
            } else {
                field_cursor = nullptr;
            }
        }
        // 8 fields = missing trailing rcv_mode_status; still valid. A shorter
        // active record means truncated data: reject the whole frame so a
        // live alert is never cleared by a mangled payload (production rule).
        if (field_count < kAlertFields - 1) return false;
        if (fields[0][0] == '\0' || strcmp(fields[0], "0") == 0) continue;

        AlertSlot& slot = out.slots[slot_index];
        slot.active = true;
        snprintf(slot.band, sizeof(slot.band), "%s", fields[2]);
        snprintf(slot.id, sizeof(slot.id), "%s", fields[1]);
        snprintf(slot.raw, sizeof(slot.raw), "%s", fields[4]);
        snprintf(slot.info, sizeof(slot.info), "%s", fields[5]);
        // Invalid numeric fields fail closed. An unknown mute value cannot
        // impersonate the exact unmuted code used by K attention.
        slot.rssi = strict_decimal_code(fields[3], 1, 8);
        slot.mute_type = strict_decimal_code(fields[7], 1, 6);
        slot.direction = fields[6][0] != '\0' ? fields[6][0] : '0';
        ++out.active_count;
    }
    return true;
}

// -------------------------------------------------------------- rendering

struct Rgb {
    uint8_t r, g, b;
};

// Defaults match the production viewer (lib/rtach rgb_matrix_model); the
// app can repaint any band at runtime (config_store). Laser's configured
// color is drawn uncapped, whatever it is.
Rgb band_color(Band band) {
    uint8_t index = kCfgBandOther;
    switch (band) {
        case Band::x: index = kCfgBandX; break;
        case Band::k: index = kCfgBandK; break;
        case Band::ka: index = kCfgBandKa; break;
        case Band::laser: index = kCfgBandLaser; break;
        case Band::other: index = kCfgBandOther; break;
    }
    const uint8_t* rgb = monitor_config().band_colors[index];
    return {rgb[0], rgb[1], rgb[2]};
}

// Bands the user has hidden are treated like muted alerts: parsed, logged,
// fed to the attention tracker, never drawn. Laser has no enable bit on
// purpose — the one band where a missed alert is worst always displays.
bool band_display_enabled(Band band) {
    const uint8_t enables = monitor_config().band_enable;
    switch (band) {
        case Band::x: return (enables & kCfgEnableX) != 0;
        case Band::k: return (enables & kCfgEnableK) != 0;
        case Band::ka: return (enables & kCfgEnableKa) != 0;
        case Band::laser: return true;
        case Band::other: return (enables & kCfgEnableOther) != 0;
    }
    return true;
}

// Every screen the panel shows is drawn in screen_art.h and parsed here at
// compile time; a malformed drawing stops the build with a message naming
// the screen.
#define SANDBOX_SCREEN(constant, name)                                   \
    static_assert(screen_valid(screen_art::name),                        \
                  "screen_art.h: '" #name                                \
                  "' must be 6 rows of exactly 10 characters from"       \
                  " . # 1-8");                                           \
    constexpr Screen constant = parse_screen(screen_art::name)

SANDBOX_SCREEN(kGreetingScreen, greeting);
SANDBOX_SCREEN(kFaceScanning, face_scanning);
SANDBOX_SCREEN(kFaceConnecting, face_connecting);
SANDBOX_SCREEN(kFaceConnected, face_connected);
SANDBOX_SCREEN(kFaceBackoff, face_backoff);
SANDBOX_SCREEN(kAlertK, alert_k);
SANDBOX_SCREEN(kAlertKa, alert_ka);
SANDBOX_SCREEN(kAlertX, alert_x);
SANDBOX_SCREEN(kAlertLaser, alert_laser);
SANDBOX_SCREEN(kAlertOther, alert_other);
SANDBOX_SCREEN(kDirectionFront, direction_front);
SANDBOX_SCREEN(kDirectionRear, direction_rear);
SANDBOX_SCREEN(kDirectionSide, direction_side);
SANDBOX_SCREEN(kFacePairing, face_pairing);
#undef SANDBOX_SCREEN

// ---------------------------------------------------- runtime screen table
// Every consumer of screen art reads this table instead of the compiled
// constants, so the app can repaint any screen at runtime (screen-set,
// persisted per screen in NVS). A missing or invalid override falls back
// to the compiled art; colors override only when explicitly pinned, so
// band/direction screens keep their band-color semantics otherwise.
struct RuntimeScreen {
    Screen art;
    Rgb color;             // meaningful only when color_overridden
    bool art_overridden;
    bool color_overridden;
};
RuntimeScreen g_screens[kScreenCount] = {};

// Table order matches config_store's screen id list (the panel? order).
const Screen* compiled_screen_for_index(int index) {
    switch (index) {
        case 0: return &kGreetingScreen;
        case 1: return &kFaceScanning;
        case 2: return &kFaceConnecting;
        case 3: return &kFaceConnected;
        case 4: return &kFaceBackoff;
        case 5: return &kAlertK;
        case 6: return &kAlertKa;
        case 7: return &kAlertX;
        case 8: return &kAlertOther;
        case 9: return &kAlertLaser;
        case 10: return &kDirectionFront;
        case 11: return &kDirectionRear;
        case 12: return &kDirectionSide;
        case 13: return &kFacePairing;
    }
    return nullptr;
}

// Parse a stored 60-char grid through the same validator the compiled art
// passes at build time. Returns false (fall back to compiled) on any
// grammar surprise — a corrupt blob must never draw garbage.
bool parse_stored_grid(const char grid[60], Screen& out) {
    char rows[screen_rows][r8w_monitor_contract::screen_columns + 1];
    for (uint16_t row = 0; row < screen_rows; ++row) {
        memcpy(rows[row], grid + row * r8w_monitor_contract::screen_columns,
               r8w_monitor_contract::screen_columns);
        rows[row][r8w_monitor_contract::screen_columns] = '\0';
    }
    static_assert(screen_rows == 6, "row list below is written out");
    const char* const row_pointers[screen_rows] = {rows[0], rows[1], rows[2],
                                                   rows[3], rows[4], rows[5]};
    if (!screen_valid(row_pointers)) return false;
    out = parse_screen(row_pointers);
    return true;
}

void init_runtime_screens() {
    for (int index = 0; index < kScreenCount; ++index) {
        RuntimeScreen& entry = g_screens[index];
        entry.art = *compiled_screen_for_index(index);
        entry.art_overridden = false;
        entry.color_overridden = false;
        char grid[60];
        uint8_t rgb[3];
        uint8_t flags = 0;
        if (!screen_store_load(index, grid, rgb, flags)) continue;
        Screen parsed;
        if (!parse_stored_grid(grid, parsed)) {
            Serial.printf("SCREEN override %s invalid; using compiled art\n",
                          screen_id_from_index(index));
            continue;
        }
        entry.art = parsed;
        entry.art_overridden = true;
        if ((flags & kScreenFlagColor) != 0) {
            entry.color = {rgb[0], rgb[1], rgb[2]};
            entry.color_overridden = true;
        }
    }
}

Rgb screen_effective_color(int index, Rgb computed) {
    const RuntimeScreen& entry = g_screens[index];
    return entry.color_overridden ? entry.color : computed;
}


// A fresh link greets in the legend's connected green just long enough to
// read the transition, then the happy face settles into white for the long
// idle. time_reached keeps the handoff wrap-safe.
Rgb scale_face_hue(const uint8_t hue[3]) {
    const uint8_t level = monitor_config().face_level;
    return {static_cast<uint8_t>(hue[0] * level / 255),
            static_cast<uint8_t>(hue[1] * level / 255),
            static_cast<uint8_t>(hue[2] * level / 255)};
}

Rgb link_face_color(LinkState state, bool connected_settled) {
    const MonitorConfig& config = monitor_config();
    switch (state) {
        case LinkState::scanning:
            return scale_face_hue(config.face_colors[kCfgFaceScanning]);
        case LinkState::connecting:
            return scale_face_hue(config.face_colors[kCfgFaceConnecting]);
        case LinkState::connected:
            return scale_face_hue(
                config.face_colors[connected_settled ? kCfgFaceConnected
                                                     : kCfgFaceConnectedNew]);
        case LinkState::backoff:
            return scale_face_hue(config.face_colors[kCfgFaceBackoff]);
    }
    return scale_face_hue(config.face_colors[kCfgFaceConnected]);
}

// Silent mode's idle vocabulary used to be one corner pixel; the HUD now
// shows a single status dot plus the speed-limit plate when a limit is
// known. The web panel still reads this position from the panel-state JSON.
constexpr uint16_t kSilentPixelRow = 0;
constexpr uint16_t kSilentPixelCol = kMatrixWidth - 1;

// Full-screen alert view: one alert owns the HUD. Severity is
// laser > Ka > K > X > other, then stronger, then earlier slot; alerts
// hidden by the mute rules never compete.
uint8_t band_rank(Band band) {
    switch (band) {
        case Band::laser: return 4;
        case Band::ka: return 3;
        case Band::k: return 2;
        case Band::x: return 1;
        case Band::other: break;
    }
    return 0;
}

const AlertSlot* pick_displayed_alert(const AlertFrame& frame, uint32_t now,
                                      size_t& visible_count) {
    const AlertSlot* best = nullptr;
    uint8_t best_rank = 0;
    visible_count = 0;
    for (const AlertSlot& slot : frame.slots) {
        if (!slot.active || !alert_displayable(slot, now)) continue;
        ++visible_count;
        const uint8_t rank = band_rank(classify_band(slot.band));
        if (best == nullptr || rank > best_rank ||
            (rank == best_rank && slot.rssi > best->rssi)) {
            best = &slot;
            best_rank = rank;
        }
    }
    return best;
}

// ---------------------------------------------------------- day/night clock
// Phone-relayed wall clock (see monitor_clock_sync in r8w_monitor.h). The
// monitor free-runs on millis() from the sync point; minute arithmetic
// wraps at midnight. millis() overflow would skew this after ~49 days of
// continuous power — a car unit power-cycles (and re-syncs) daily.
bool clock_synced = false;
uint32_t clock_base_minute = 0;  // minutes since local midnight at sync
uint32_t clock_base_ms = 0;      // millis() at sync
uint16_t sunrise_minute = 0;
uint16_t sunset_minute = 0;

uint16_t clock_minute_now() {
    const uint32_t elapsed_min = (millis() - clock_base_ms) / 60000UL;
    return static_cast<uint16_t>((clock_base_minute + elapsed_min) % 1440UL);
}

// Unsynced counts as day — full brightness is the safe default in sunlight
// and matches the firmware before the clock existed.
bool night_now() {
    if (!clock_synced) return false;
    const uint16_t minute = clock_minute_now();
    return !(minute >= sunrise_minute && minute < sunset_minute);
}

// True when at least one active alert is actually displayable — muted and
// unconfirmed-K alerts are hidden, so a frame of nothing but those leaves
// the panel idle.
bool frame_has_visible_alerts(const AlertFrame& frame, uint32_t now) {
    for (const AlertSlot& slot : frame.slots) {
        if (slot.active && alert_displayable(slot, now)) return true;
    }
    return false;
}

Screen screen_preview_art = {};
Rgb screen_preview_color = {};
bool screen_preview_active = false;
uint32_t screen_preview_until_ms = 0;
constexpr uint32_t kScreenPreviewMs = 10000;

HudBand hud_band(Band band) {
    switch (band) {
        case Band::x: return HudBand::x;
        case Band::k: return HudBand::k;
        case Band::ka: return HudBand::ka;
        case Band::laser: return HudBand::laser;
        case Band::other: break;
    }
    return HudBand::other;
}

HudDirection hud_direction(char direction, size_t visible_count,
                           Band kind) {
    if (kind == Band::laser) return HudDirection::none;
    const bool uniden =
        should_render_direction(peer_detector_model, visible_count);
    const bool external = external_direction_enabled && visible_count == 1;
    if (!uniden && !external) return HudDirection::none;
    switch (direction) {
        case 'F': return HudDirection::front;
        case 'R': return HudDirection::rear;
        case 'S': return HudDirection::side;
        default: break;
    }
    return HudDirection::none;
}

void format_frequency(const AlertSlot& slot, char* out, size_t n) {
    const Band kind = classify_band(slot.band);
    const char* src = slot.info[0] != '\0' ? slot.info : slot.raw;
    if (kind == Band::laser) {
        if (src[0] != '\0') {
            snprintf(out, n, "%s", src);
        } else {
            snprintf(out, n, "LASER");
        }
        return;
    }
    if (src[0] == '\0') {
        out[0] = '\0';
        return;
    }
    bool has_hz = false;
    for (size_t i = 0; src[i] != '\0' && src[i + 1] != '\0'; ++i) {
        const char a = static_cast<char>(toupper(static_cast<unsigned char>(src[i])));
        const char b =
            static_cast<char>(toupper(static_cast<unsigned char>(src[i + 1])));
        if (a == 'H' && b == 'Z') {
            has_hz = true;
            break;
        }
    }
    if (has_hz) {
        snprintf(out, n, "%s", src);
    } else {
        snprintf(out, n, "%s GHz", src);
    }
}

void fill_hud_alert(HudAlert& dest, const AlertSlot& slot,
                    size_t visible_count) {
    dest.active = true;
    const Band kind = classify_band(slot.band);
    dest.band = hud_band(kind);
    dest.direction = hud_direction(slot.direction, visible_count, kind);
    dest.strength = slot.rssi;
    switch (kind) {
        case Band::x: snprintf(dest.band_label, sizeof(dest.band_label), "X"); break;
        case Band::k: snprintf(dest.band_label, sizeof(dest.band_label), "K"); break;
        case Band::ka: snprintf(dest.band_label, sizeof(dest.band_label), "Ka"); break;
        case Band::laser:
            snprintf(dest.band_label, sizeof(dest.band_label), "LASER");
            break;
        case Band::other:
            snprintf(dest.band_label, sizeof(dest.band_label), "%s", slot.band);
            break;
    }
    format_frequency(slot, dest.frequency, sizeof(dest.frequency));
}

HudLinkState hud_link_state() {
    switch (link_state) {
        case LinkState::scanning: return HudLinkState::scanning;
        case LinkState::connecting: return HudLinkState::connecting;
        case LinkState::connected: return HudLinkState::connected;
        case LinkState::backoff: return HudLinkState::backoff;
    }
    return HudLinkState::scanning;
}

void render() {
    HudFrame frame;
    frame.link = hud_link_state();
    frame.silent = current_display_mode() == MonitorDisplayMode::silent;
    frame.pairing = repair_window_open;
    frame.night = night_now();
    frame.night_pct = monitor_config().night_pct;
    frame.detector_model = detector_model_name(peer_detector_model);
    frame.speed_limit = road_speed_limit;
    frame.speed_mph = road_speed_mph;
    frame.road_street = road_street;
    frame.waze_text = waze_text;
    const MonitorConfig& config = monitor_config();
    for (uint8_t i = 0; i < 5; ++i) {
        frame.band_colors[i] = {config.band_colors[i][0],
                                config.band_colors[i][1],
                                config.band_colors[i][2]};
        frame.face_colors[i] = {config.face_colors[i][0],
                                config.face_colors[i][1],
                                config.face_colors[i][2]};
    }
    frame.radar_color = {config.radar_color[0], config.radar_color[1],
                         config.radar_color[2]};
    frame.radar_style = config.radar_style;
    frame.phone_connected = ble_panel_phone_connected();

    if (screen_preview_active) {
        hud_fill(screen_preview_color.r, screen_preview_color.g,
                 screen_preview_color.b);
        display_dirty = false;
        return;
    }

    const uint32_t now = millis();
    const AlertSlot* displayed = nullptr;
    size_t visible_count = 0;
    if (current_alerts.active_count > 0 &&
        (touch_mock_active || link_state == LinkState::connected)) {
        displayed = pick_displayed_alert(current_alerts, now, visible_count);
    }
    if (displayed != nullptr) {
        fill_hud_alert(frame.primary, *displayed, visible_count);
        for (const AlertSlot& slot : current_alerts.slots) {
            if (!slot.active || &slot == displayed) continue;
            if (!alert_displayable(slot, now)) continue;
            if (frame.secondary_count >= 3) break;
            fill_hud_alert(frame.secondary[frame.secondary_count], slot,
                           visible_count);
            ++frame.secondary_count;
        }
    }
    if (link_state == LinkState::connected && attention_active(now) &&
        (displayed == nullptr ||
         classify_band(displayed->band) != Band::laser)) {
        frame.blip = attention_band == AttentionBand::ka ? HudBlip::ka
                                                         : HudBlip::k;
    }
    hud_draw(frame);
    display_dirty = false;
}

// Expire the one-shot attention blip. Each tracked identity blips exactly
// once; a continuing signal never re-flashes.
void update_alert_effects(uint32_t now) {
    if (attention_band != AttentionBand::none &&
        !attention_active(now)) {
        attention_band = AttentionBand::none;
        attention_started_ms = 0;
        display_dirty = true;
    }
}

// --------------------------------------------------------- state machine

// Monotonic revision of the (link state, alert frame) pair, polled by the
// transports' event pumps: a change means "something the live dashboard
// shows moved". Loop task only.
uint32_t status_revision = 1;

void enter_state(LinkState next) {
    if (link_state == next) return;
    link_state = next;
    // Every fresh link restarts the connected face's green greeting window.
    if (next == LinkState::connected) connected_since_ms = millis();
    display_dirty = true;
    ++status_revision;
    Serial.printf("STATE %s\n", link_state_name(next));
}

void clear_alerts() {
    if (current_alerts.active_count > 0) {
        display_dirty = true;
        ++status_revision;
    }
    current_alerts = AlertFrame{};
    current_alert_expiry_ms = kAlertExpiryMs;
    external_direction_enabled = false;
    attention_tracker.reset();
    if (attention_band != AttentionBand::none) {
        attention_band = AttentionBand::none;
        attention_started_ms = 0;
        display_dirty = true;
    }
}

void start_scan_cycle() {
    NimBLEScan* scan = NimBLEDevice::getScan();
    // Gate on onScanEnd, not isScanning(): restarting while the host task is
    // still inside its scan-complete handler frees devices it is using.
    if (!scan_idle.load()) return;
    scan->setMaxResults(0);  // drop the result retained by the last match
    if (scan->start(kScanDurationMs, false, true)) {
        scan_idle.store(false);
        scan_start_failures = 0;
        return;
    }
    Serial.println("SCAN failed to start");
    if (++scan_start_failures >= kScanStartRestartLimit) {
        Serial.println("SCAN repeatedly failing; restarting");
        delay(50);
        ESP.restart();
    }
    delay(100);
}

void drop_connection(const char* why) {
    Serial.printf("LINK drop: %s\n", why);
    if (client != nullptr) {
        alert_char = nullptr;
        status_char = nullptr;
        command_response_char = nullptr;
        if (client->isConnected()) client->disconnect();
    }
    clear_alerts();
    alert_mailbox.reset();
    status_mailbox.reset();
    command_response_mailbox.reset();
    peer_found.store(false);
    advertised_detector_model = DetectorModel::unknown;
    peer_detector_model = DetectorModel::unknown;
    detector_fw_rev[0] = '\0';
    detector_sw_rev[0] = '\0';
    scan_idle.store(true);
    backoff_until_ms = millis() + kBackoffMs;
    enter_state(LinkState::backoff);
}

NimBLERemoteCharacteristic* find_characteristic(const char* uuid) {
    const NimBLEUUID target(uuid);
    for (NimBLERemoteService* service : client->getServices(false)) {
        for (NimBLERemoteCharacteristic* characteristic :
             service->getCharacteristics()) {
            if (characteristic->getUUID() == target) return characteristic;
        }
    }
    return nullptr;
}

void log_revision(const char* label, const char* uuid,
                  bool identifies_detector = false) {
    NimBLERemoteCharacteristic* characteristic = find_characteristic(uuid);
    if (characteristic == nullptr || !characteristic->canRead()) return;
    NimBLEAttValue value = characteristic->readValue();
    if (value.size() > 0) {
        Serial.printf("%s: %.*s\n", label, static_cast<int>(value.size()),
                      reinterpret_cast<const char*>(value.data()));
        char* capture =
            identifies_detector ? detector_sw_rev : detector_fw_rev;
        snprintf(capture, sizeof(detector_fw_rev), "%.*s",
                 static_cast<int>(value.size()),
                 reinterpret_cast<const char*>(value.data()));
        if (identifies_detector) {
            const DetectorModel reported_model =
                classify_software_revision_model(
                    reinterpret_cast<const char*>(value.data()), value.size());
            if (reported_model == DetectorModel::unknown) {
                peer_detector_model = DetectorModel::unknown;
                Serial.println(
                    "MODEL unresolved from software revision; arrows disabled");
            } else {
                if (advertised_detector_model != DetectorModel::unknown &&
                    advertised_detector_model != reported_model) {
                    Serial.printf(
                        "MODEL changed from advertisement %s to revision %s\n",
                        detector_model_name(advertised_detector_model),
                        detector_model_name(reported_model));
                }
                peer_detector_model = reported_model;
                Serial.printf("MODEL confirmed=%s\n",
                              detector_model_name(peer_detector_model));
            }
        }
    }
}

bool subscribe_optional(const char* uuid, const char* label) {
    NimBLERemoteCharacteristic* characteristic = find_characteristic(uuid);
    if (characteristic == nullptr || !characteristic->canNotify()) return false;
    const bool ok = characteristic->subscribe(true, on_notify, true);
    Serial.printf("SUBSCRIBE %s: %s\n", label, ok ? "ok" : "failed");
    return ok;
}

bool write_detector_command(const char* command) {
    NimBLERemoteCharacteristic* characteristic =
        find_characteristic(kCommandWriteUuid);
    if (characteristic == nullptr ||
        (!characteristic->canWriteNoResponse() &&
         !characteristic->canWrite())) {
        Serial.println("QUIET command characteristic missing");
        return false;
    }
    // Recovered contract: exact UTF-8 bytes, no terminator, write without
    // response.
    const bool ok = characteristic->writeValue(
        reinterpret_cast<const uint8_t*>(command), strlen(command), false);
    Serial.printf("QUIET sent %s: %s\n", command, ok ? "ok" : "write failed");
    return ok;
}

// Silence the detector so this panel is the only alert surface: speaker
// volume to 0 through the one setting index the recovered contract
// confirms. The value range is hardware-unverified — watch the CMD response
// log line for RDrespACK/RDrespNAK on first contact. Only a
// revision-confirmed R4/R8 gets writes; anything else keeps its settings.
void quiet_detector_on_connect() {
    if (peer_detector_model != DetectorModel::r4 &&
        peer_detector_model != DetectorModel::r8) {
        Serial.printf(
            "QUIET skipped: model %s has no verified setting grammar\n",
            detector_model_name(peer_detector_model));
        return;
    }
    write_detector_command("BTreqSETC:101=0");  // speaker volume to 0
#if SANDBOX_DIMMER_SETC_INDEX >= 0
    char command[32];
    snprintf(command, sizeof(command), "BTreqSETC:%d=%d",
             static_cast<int>(SANDBOX_DIMMER_SETC_INDEX),
             static_cast<int>(SANDBOX_DIMMER_SETC_VALUE));
    write_detector_command(command);
#else
    Serial.println(
        "QUIET dimmer untouched: no captured SETC index; see "
        "SANDBOX_DIMMER_SETC_INDEX");
#endif
}

bool restore_locked_security() {
    if (locked_security_failed.load()) {
        mark_enrollment_fault("stored-key security was rejected");
        return false;
    }
    if (!enrollment_bond_is_usable(enrolled_address)) {
        mark_enrollment_fault("locked detector bond is no longer usable");
        return false;
    }

    NimBLEConnInfo info = client->getConnInfo();
    if (!same_identity(info.getIdAddress(), enrolled_address)) {
        mark_enrollment_fault("connected identity differs from detector lock");
        return false;
    }
    if (info.isEncrypted() && info.isBonded()) return true;

    int start_error = 0;
    Serial.println("RESTORING encryption from saved bond");
    if (!NimBLEDevice::startSecurity(client->getConnHandle(), &start_error)) {
        Serial.printf("BOND restore failed to start (reason=%d)\n", start_error);
        return false;
    }

    const uint32_t deadline = millis() + kSecurityRestoreTimeoutMs;
    while (!time_reached(millis(), deadline)) {
        if (locked_security_failed.load()) {
            mark_enrollment_fault("stored-key security failed; pairing blocked");
            return false;
        }
        if (!client->isConnected() || peer_disconnected.load()) return false;
        if (!enrollment_bond_is_usable(enrolled_address)) {
            mark_enrollment_fault("locked detector bond changed during restore");
            return false;
        }
        info = client->getConnInfo();
        if (info.isEncrypted() && info.isBonded()) return true;
        delay(5);
    }
    Serial.println("BOND restore timed out");
    return false;
}

void resolve_failed_first_pairing() {
    // Stop the link before declaring the attempt clean. This prevents a
    // peer-initiated security procedure from writing keys between the final
    // inventory check and removal of the durable PENDING marker.
    uint32_t deadline = 0;
    if (client != nullptr) {
        const uint16_t connection_handle = client->getConnHandle();
        int connection_rc = ble_gap_conn_find(connection_handle, nullptr);
        if (connection_rc == 0 && !client->disconnect()) {
            mark_enrollment_fault("could not request first-pairing disconnect");
            return;
        }
        deadline = millis() + kDisconnectTimeoutMs;
        while (connection_rc == 0 && !time_reached(millis(), deadline)) {
            delay(5);
            connection_rc = ble_gap_conn_find(connection_handle, nullptr);
        }
        if (connection_rc != BLE_HS_ENOTCONN) {
            mark_enrollment_fault("could not confirm first-pairing disconnect");
            return;
        }
    }
    deadline = millis() + kDisconnectTimeoutMs;
    while (ble_gap_conn_active() && !time_reached(millis(), deadline)) {
        delay(5);
    }
    if (ble_gap_conn_active()) {
        mark_enrollment_fault("could not quiesce first-pairing connection");
        return;
    }

    const NimBLEAddress expected = stable_identity(peer_address);
    const bool security_material_seen =
        latch_new_bond_if_present(&expected);
    if (enrollment_state.load() == EnrollmentState::fault ||
        security_material_seen) {
        return;
    }
    if (!clear_pairing_pending_record()) {
        mark_enrollment_fault("could not clear failed first-pairing guard");
        return;
    }
}

// Mirrors the recovered procedure: connect, then secure (bonding required),
// then MTU exchange, then discovery, subscriptions, and initial reads.
bool establish_connection() {
    const EnrollmentState state = enrollment_state.load();
    if (state == EnrollmentState::fault) {
        Serial.println("CONNECT refused: enrollment is fault-locked");
        return false;
    }
    if (state == EnrollmentState::locked) {
        if (!same_identity(peer_address, enrolled_address) ||
            !enrollment_bond_is_usable(enrolled_address)) {
            mark_enrollment_fault("selected peer or bond differs from detector lock");
            return false;
        }
        if (locked_security_failed.load()) {
            mark_enrollment_fault("a locked bond-key change was rejected");
            return false;
        }
    }

    client = NimBLEDevice::getClientByPeerAddress(peer_address);
    if (client == nullptr) client = NimBLEDevice::getDisconnectedClient();
    if (client == nullptr) client = NimBLEDevice::createClient();
    if (client == nullptr) return false;
    client->setClientCallbacks(&client_handler, false);
    client->setConnectRetries(2);
    client->setConnectTimeout(kConnectTimeoutMs);

    peer_disconnected.store(false);
    mtu_exchanged.store(false);

    // Persist this before creating a link: a peripheral can initiate security
    // while NimBLE's blocking connect() is still in progress. Clean failures
    // remove it only after the link is down and both security stores are empty.
    if (state == EnrollmentState::open) {
        // Mask phone bonding while the detector's first pairing is in
        // flight, so two new bonds cannot appear in one inventory pass and
        // confuse the latch. monitor_loop clears the mask when this
        // attempt returns.
        detector_pairing_session.store(true);
        guard_allow_phone.store(false);
        if (!write_pairing_pending_record()) {
            mark_enrollment_fault("could not persist first-pairing guard");
            return false;
        }
    }

    Serial.printf("CONNECTING to \"%s\" %s\n", peer_name,
                  peer_address.toString().c_str());
    // deleteAttributes=true for fresh discovery; defer the MTU exchange until
    // after the link is secured.
    if (!client->connect(peer_address, true, false, false)) {
        if (state == EnrollmentState::open) resolve_failed_first_pairing();
        return false;
    }

    NimBLEConnInfo info = client->getConnInfo();
    if (state == EnrollmentState::locked) {
        if (!restore_locked_security()) return false;
        info = client->getConnInfo();
    } else {
        bool security_ok = info.isEncrypted() && info.isBonded();
        if (!info.isEncrypted() || !info.isBonded()) {
            Serial.println(
                "PAIRING first detector (put the R3/R3W/R4/R4W/R8/R8W in pairing mode)");
            security_ok = client->secureConnection(false);
            if (!security_ok) Serial.println("PAIRING failed");
        }

        if (!security_ok) {
            resolve_failed_first_pairing();
            return false;
        }

        const NimBLEAddress expected = stable_identity(peer_address);
        const bool bond_seen = latch_new_bond_if_present(&expected);
        if (enrollment_state.load() == EnrollmentState::fault) return false;
        if (!client->isConnected() || peer_disconnected.load()) {
            if (!bond_seen) {
                mark_enrollment_fault(
                    "pairing completed without a recoverable detector bond");
            }
            return false;
        }

        info = client->getConnInfo();
        if (!info.isEncrypted() || !info.isBonded()) {
            Serial.println("PAIRING incomplete (not encrypted+bonded)");
            if (!bond_seen) {
                mark_enrollment_fault(
                    "pairing reported success without a durable bond");
            }
            return false;
        }

        if (!bond_seen) {
            // Security says the link bonded even though NimBLE's bond index did
            // not expose it. Persist the target latch first, then fail closed
            // when persist_enrollment_lock validates the incomplete store.
            if (!persist_enrollment_lock(info.getIdAddress())) return false;
        } else if (!same_identity(info.getIdAddress(), enrolled_address)) {
            mark_enrollment_fault("paired identity differs from saved bond");
            return false;
        }
    }
    delay(kPostConnectDelayMs);
    if (!client->isConnected() || peer_disconnected.load()) return false;

    if (!mtu_exchanged.load()) {
        if (!client->exchangeMTU()) {
            Serial.println("MTU exchange failed to start");
            return false;
        }
        const uint32_t deadline = millis() + kMtuExchangeTimeoutMs;
        while (!mtu_exchanged.load() && !time_reached(millis(), deadline)) {
            if (!client->isConnected()) return false;
            delay(5);
        }
        // At the default MTU of 23 alert payloads would be truncated.
        if (!mtu_exchanged.load()) {
            Serial.println("MTU exchange timed out");
            return false;
        }
    }
    Serial.printf("CONNECTED peer=%s mtu=%u\n",
                  peer_address.toString().c_str(), client->getMTU());
    delay(kPostMtuDelayMs);
    if (!client->isConnected() || peer_disconnected.load()) return false;

    if (!client->discoverAttributes()) {
        Serial.println("GATT discovery failed");
        return false;
    }

    alert_char = find_characteristic(kAlertUuid);
    status_char = find_characteristic(kStatusUuid);
    if (alert_char == nullptr || !alert_char->canNotify() ||
        !alert_char->canRead() || status_char == nullptr ||
        !status_char->canNotify() || !status_char->canRead()) {
        Serial.println("Required alert/status characteristics missing");
        return false;
    }

    // Discard any payloads stranded from a previous session so a stale
    // pre-disconnect alert cannot be replayed as live after reconnect.
    alert_mailbox.reset();
    status_mailbox.reset();

    // Subscriptions in contract order; alert and status are required, the
    // settings channels are best-effort traffic-pattern fidelity.
    if (!alert_char->subscribe(true, on_notify, true)) {
        Serial.println("SUBSCRIBE alert failed");
        return false;
    }
    if (!status_char->subscribe(true, on_notify, true)) {
        Serial.println("SUBSCRIBE status failed");
        return false;
    }
    Serial.println("SUBSCRIBE alert+status: ok");
    subscribe_optional(kSettings1Uuid, "settings_1");
    subscribe_optional(kSettings2Uuid, "settings_2");
    subscribe_optional(kSettings3Uuid, "settings_3");
    // Command acks (RDrespACK/RDrespNAK) route to the serial log so the
    // quiet-on-connect writes are verifiable from the bench.
    if (subscribe_optional(kCommandResponseUuid, "command_response")) {
        command_response_char = find_characteristic(kCommandResponseUuid);
    }

    // Initial reads seed current state before the first notification.
    NimBLEAttValue initial_alert = alert_char->readValue();
    if (initial_alert.size() > 0) {
        alert_mailbox.post(initial_alert.data(), initial_alert.size());
    }
    NimBLEAttValue initial_status = status_char->readValue();
    if (initial_status.size() > 0) {
        status_mailbox.post(initial_status.data(), initial_status.size());
    }
    log_revision("FIRMWARE", kFirmwareRevUuid);
    log_revision("SOFTWARE", kSoftwareRevUuid, true);
    if (monitor_config().quiet_connect != 0) quiet_detector_on_connect();
    return client->isConnected() && !peer_disconnected.load();
}

void log_alert_frame(const AlertFrame& frame) {
    if (frame.active_count == 0) {
        Serial.println("ALERT clear");
        return;
    }
    Serial.print("ALERT");
    for (const AlertSlot& slot : frame.slots) {
        if (!slot.active) continue;
        Serial.printf(" [%s rssi=%u dir=%c mute=%u info=%s]", slot.band,
                      slot.rssi, slot.direction, slot.mute_type, slot.info);
    }
    Serial.println();
}

void consume_mailboxes() {
    uint8_t payload[512];
    size_t len = 0;
    if (alert_mailbox.take(payload, sizeof(payload), len)) {
        AlertFrame frame;
        if (parse_alert_payload(payload, len, frame)) {
            const bool real_active = frame.active_count > 0;
            const bool skip_for_mock = touch_mock_active && !real_active;
            if (touch_mock_active && real_active) {
                Serial.println("TOUCH mock cancelled (real alert)");
                touch_mock_active = false;
            }
            if (!skip_for_mock) {
                current_alerts = frame;
                last_alert_frame_ms = millis();
                current_alert_expiry_ms = kAlertExpiryMs;
                external_direction_enabled = false;
                prune_local_mutes(frame);
                update_attention(frame, last_alert_frame_ms);
                display_dirty = true;
                ++status_revision;
                log_alert_frame(frame);
            }
        } else {
            Serial.println("ALERT payload unparseable");
        }
    }
    if (status_mailbox.take(payload, sizeof(payload), len)) {
        char text[64] = {0};
        const size_t n = len < sizeof(text) - 1 ? len : sizeof(text) - 1;
        memcpy(text, payload, n);
        char* amp = strchr(text, '&');
        if (amp != nullptr) *amp = '\0';
        Serial.printf("STATUS voltage=%s\n", text);
    }
    if (command_response_mailbox.take(payload, sizeof(payload), len)) {
        char text[64] = {0};
        const size_t n = len < sizeof(text) - 1 ? len : sizeof(text) - 1;
        memcpy(text, payload, n);
        Serial.printf("CMD response: %s\n", text);
    }
}

#if SANDBOX_PANEL_SELFTEST
void panel_selftest() {
    struct Step {
        const char* name;
        Rgb color;
    };
    static const Step steps[] = {
        {"red", Rgb{180, 0, 0}},
        {"green", Rgb{0, 180, 0}},
        {"blue", Rgb{0, 0, 180}},
    };
    const auto fill = [](Rgb color) { hud_fill(color.r, color.g, color.b); };

    for (const Step& step : steps) {
        if (boot_animation_abort.load()) break;
        Serial.printf("selftest: HUD %s\n", step.name);
        fill(step.color);
        for (uint32_t waited = 0;
             waited < 600 && !boot_animation_abort.load(); waited += 20) {
            delay(20);
        }
    }

#if SANDBOX_PANEL_SELFTEST >= 2
    Serial.println(
        "selftest: HOLD mode, boot suspended here. Cycling forever so the "
        "panel is steady enough to probe; set SANDBOX_PANEL_SELFTEST to 1 to "
        "boot normally.");
    for (;;) {
        for (const Step& step : steps) {
            Serial.printf("selftest: holding %s\n", step.name);
            fill(step.color);
            delay(3000);
        }
        Serial.println("selftest: holding off");
        fill(Rgb{0, 0, 0});
        delay(3000);
    }
#endif

    hud_clear();
    Serial.println("selftest: done");
}
#endif

void preview_startup_smiley() {
    constexpr uint32_t kHalfMs = kStartupSmileyMs / 2;
    const uint32_t started_ms = millis();
    uint32_t now_ms = started_ms;
    while (!time_reached(now_ms, started_ms + kStartupSmileyMs)) {
        if (boot_animation_abort.load()) break;
        const uint32_t elapsed = now_ms - started_ms;
        const uint32_t ramp =
            elapsed < kHalfMs ? elapsed : kStartupSmileyMs - elapsed;
        const uint32_t level = (kStartupSmileyPeak * ramp) / kHalfMs;
        hud_draw_splash(static_cast<uint8_t>(level == 0 ? 1 : level));
        delay(20);
        now_ms = millis();
    }

    hud_clear();
    display_dirty = true;
    Serial.println("sandbox: startup splash complete");
}

void boot_animation_task(void*) {
#if SANDBOX_PANEL_SELFTEST
    panel_selftest();
#endif
    if (!boot_animation_abort.load()) preview_startup_smiley();
    hud_clear();
    boot_animation_active.store(false);
    vTaskDelete(nullptr);
}

}  // namespace

void monitor_external_set_link_state(MonitorLinkState state) {
    switch (state) {
        case MonitorLinkState::scanning:
            enter_state(LinkState::scanning);
            break;
        case MonitorLinkState::connecting:
            enter_state(LinkState::connecting);
            break;
        case MonitorLinkState::connected:
            enter_state(LinkState::connected);
            break;
        case MonitorLinkState::backoff:
            enter_state(LinkState::backoff);
            break;
    }
}

void monitor_external_apply_alerts(const MonitorAlertFrame& frame,
                                   uint32_t expiry_ms) {
    AlertFrame converted;
    external_direction_enabled = false;
    const size_t count =
        frame.count < kAlertSlots ? frame.count : kAlertSlots;
    for (size_t index = 0; index < count; ++index) {
        const MonitorAlert& source = frame.alerts[index];
        AlertSlot& target = converted.slots[index];
        target.active = true;
        switch (source.band) {
            case MonitorBand::x:
                snprintf(target.band, sizeof(target.band), "X");
                break;
            case MonitorBand::k:
                snprintf(target.band, sizeof(target.band), "K");
                break;
            case MonitorBand::ka:
                snprintf(target.band, sizeof(target.band), "KA");
                break;
            case MonitorBand::laser:
                snprintf(target.band, sizeof(target.band), "LASER");
                break;
            case MonitorBand::other:
                snprintf(target.band, sizeof(target.band), "OTHER");
                break;
        }
        snprintf(target.id, sizeof(target.id), "%08lx",
                 static_cast<unsigned long>(source.identity));
        snprintf(target.raw, sizeof(target.raw), "%lu",
                 static_cast<unsigned long>(source.identity));
        if (source.frequency[0] != '\0') {
            snprintf(target.info, sizeof(target.info), "%s", source.frequency);
        } else {
            snprintf(target.info, sizeof(target.info), "%lu",
                     static_cast<unsigned long>(source.identity));
        }
        target.rssi = source.strength > 8 ? 8 : source.strength;
        switch (source.mute) {
            case MonitorMuteState::none:
                target.mute_type = 1;
                break;
            case MonitorMuteState::muted:
                target.mute_type = 2;
                break;
            case MonitorMuteState::lockout:
                target.mute_type = 3;
                break;
        }
        switch (source.direction) {
            case MonitorDirection::none:
                target.direction = '0';
                break;
            case MonitorDirection::front:
                target.direction = 'F';
                break;
            case MonitorDirection::rear:
                target.direction = 'R';
                break;
            case MonitorDirection::side:
                target.direction = 'S';
                break;
        }
        if (source.direction != MonitorDirection::none) {
            external_direction_enabled = true;
        }
        ++converted.active_count;
    }

    if (converted.active_count == 0) {
        clear_alerts();
        Serial.println("ALERT clear");
        return;
    }

    current_alerts = converted;
    last_alert_frame_ms = millis();
    current_alert_expiry_ms = expiry_ms == 0 ? 1 : expiry_ms;
    ++status_revision;
    // The peer model is left alone on purpose: the app's preview frames
    // ride alongside a live detector link, and a preview must not disable
    // a real R8's direction arrows until the next reconnect. Direction on
    // preview frames comes from external_direction_enabled instead.
    update_attention(converted, last_alert_frame_ms);
    display_dirty = true;
    log_alert_frame(converted);
}

void monitor_external_clear_alerts() {
    clear_alerts();
}

MonitorDisplayMode monitor_display_mode() { return current_display_mode(); }

void monitor_config_applied() { display_dirty = true; }

void monitor_clock_sync(uint16_t now_min, uint16_t sunrise_min,
                        uint16_t sunset_min) {
    clock_synced = true;
    clock_base_minute = now_min;
    clock_base_ms = millis();
    sunrise_minute = sunrise_min;
    sunset_minute = sunset_min;
    // The sync itself can flip day/night; repaint now rather than waiting
    // for the loop's edge detector.
    display_dirty = true;
    Serial.printf("CLOCK synced: %02u:%02u, sun %02u:%02u-%02u:%02u -> %s\n",
                  static_cast<unsigned>(now_min / 60),
                  static_cast<unsigned>(now_min % 60),
                  static_cast<unsigned>(sunrise_min / 60),
                  static_cast<unsigned>(sunrise_min % 60),
                  static_cast<unsigned>(sunset_min / 60),
                  static_cast<unsigned>(sunset_min % 60),
                  night_now() ? "night" : "day");
}

void monitor_clock_state(MonitorClockState& out) {
    out.synced = clock_synced;
    out.minute = clock_synced ? clock_minute_now() : 0;
    out.sunrise = sunrise_minute;
    out.sunset = sunset_minute;
    out.night = night_now();
}

void monitor_road_set(uint8_t speed_limit, bool mph, const char* street) {
    road_speed_limit = speed_limit;
    road_speed_mph = mph;
    size_t n = 0;
    if (street != nullptr) {
        for (const char* p = street; *p != '\0' && n + 1 < sizeof(road_street);
             ++p) {
            const unsigned char c = static_cast<unsigned char>(*p);
            const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                            (c >= 'a' && c <= 'z') || c == ' ' || c == '-' ||
                            c == '.' || c == '/' || c == '&' || c == '\'';
            if (ok) road_street[n++] = static_cast<char>(c);
        }
    }
    road_street[n] = '\0';
    display_dirty = true;
    Serial.printf("ROAD limit=%u %s %s\n", static_cast<unsigned>(speed_limit),
                  mph ? "mph" : "kph",
                  road_street[0] != '\0' ? road_street : "-");
}

void monitor_road_clear() {
    road_speed_limit = 0;
    road_street[0] = '\0';
    display_dirty = true;
    Serial.println("ROAD clear");
}

void monitor_road_state(MonitorRoadState& out) {
    out.speed_limit = road_speed_limit;
    out.mph = road_speed_mph;
    snprintf(out.street, sizeof(out.street), "%s", road_street);
}

void touch_mock_stop() {
    if (!touch_mock_active && current_alerts.active_count == 0) return;
    touch_mock_active = false;
    clear_alerts();
    Serial.println("TOUCH mock dismissed");
}

void touch_mock_apply_step() {
    static const struct {
        uint8_t rssi;
        char dir;
    } kSteps[] = {
        {1, 'F'}, {2, 'F'}, {3, 'F'}, {4, 'F'},
        {5, 'F'}, {6, 'F'}, {7, 'F'}, {8, 'F'},
        {8, 'S'},
        {8, 'R'}, {7, 'R'}, {6, 'R'}, {5, 'R'},
        {4, 'R'}, {3, 'R'}, {2, 'R'}, {1, 'R'},
    };
    constexpr uint8_t kCount =
        static_cast<uint8_t>(sizeof(kSteps) / sizeof(kSteps[0]));
    if (touch_mock_step >= kCount) {
        touch_mock_stop();
        return;
    }
    MonitorAlertFrame frame;
    frame.count = 1;
    MonitorAlert& alert = frame.alerts[0];
    alert.band = MonitorBand::ka;
    alert.identity = 0x4D4F434B;  // "MOCK"
    alert.strength = kSteps[touch_mock_step].rssi;
    alert.mute = MonitorMuteState::none;
    snprintf(alert.frequency, sizeof(alert.frequency), "34.7");
    switch (kSteps[touch_mock_step].dir) {
        case 'F':
            alert.direction = MonitorDirection::front;
            break;
        case 'S':
            alert.direction = MonitorDirection::side;
            break;
        default:
            alert.direction = MonitorDirection::rear;
            break;
    }
    monitor_external_apply_alerts(frame, 2500);
}

void touch_mock_start() {
    touch_mock_active = true;
    touch_mock_step = 0;
    touch_mock_step_ms = millis();
    Serial.println("TOUCH mock Ka ahead");
    touch_mock_apply_step();
}

void touch_mock_tick(uint32_t now) {
    if (!touch_mock_active) return;
    if (static_cast<uint32_t>(now - touch_mock_step_ms) < kTouchMockStepMs) {
        return;
    }
    touch_mock_step_ms = now;
    ++touch_mock_step;
    touch_mock_apply_step();
}

void hud_mute_or_lockout_displayed(bool lockout) {
    size_t visible_count = 0;
    const AlertSlot* displayed =
        pick_displayed_alert(current_alerts, millis(), visible_count);
    if (displayed == nullptr) return;
    char key[attention_identity_length] = {0};
    attention_identity_key(*displayed, key, sizeof(key));
    if (lockout) {
        remember_identity(local_lockout, local_lockout_count, kLocalLockoutMax,
                          key);
        Serial.printf("TOUCH lockout %s\n", key);
    } else {
        remember_identity(local_muted, local_muted_count, kLocalMuteMax, key);
        Serial.printf("TOUCH mute %s\n", key);
    }
    display_dirty = true;
}

void dismiss_waze_from_touch() {
    if (waze_text[0] == '\0') return;
    snprintf(waze_dismissed, sizeof(waze_dismissed), "%s", waze_text);
    monitor_waze_clear();
    Serial.println("TOUCH waze dismissed");
}

void handle_hud_gestures() {
    const HudGesture gesture = hud_touch_poll();
    if (gesture == HudGesture::none) return;
    const uint32_t now = millis();
    const bool radar = frame_has_visible_alerts(current_alerts, now);

    if (gesture == HudGesture::tap) {
        if (touch_mock_active) {
            touch_mock_stop();
            hud_touch_reset();
            return;
        }
        if (radar) {
            hud_mute_or_lockout_displayed(false);
            hud_touch_reset();
            return;
        }
        if (waze_text[0] != '\0') {
            dismiss_waze_from_touch();
            hud_touch_reset();
        }
        return;
    }
    if (gesture == HudGesture::hold) {
        if (touch_mock_active) {
            touch_mock_stop();
            hud_touch_reset();
            return;
        }
        if (radar) {
            hud_mute_or_lockout_displayed(true);
            hud_touch_reset();
        }
        return;
    }
    if (gesture == HudGesture::triple) {
        if (radar && !touch_mock_active) return;
        touch_mock_start();
    }
}

const char* monitor_waze_set(const char* text) {
    if (text == nullptr) return "waze text missing";
    char cleaned[sizeof(waze_text)];
    size_t n = 0;
    for (const char* p = text; *p != '\0' && n + 1 < sizeof(cleaned); ++p) {
        const unsigned char c = static_cast<unsigned char>(*p);
        if (c < 32 || c > 126) return "waze text must be printable ASCII";
        if (c == '"' || c == '\\') return "waze text cannot contain quotes";
        cleaned[n++] = static_cast<char>(c);
    }
    if (*text != '\0' && n == 0) return "waze text empty";
    cleaned[n] = '\0';
    // Same report must not re-arm the 90 s clock. The phone polls ~20 s
    // and used to refresh the string (or a slightly different distance)
    // forever; expiry is from the first time this text was shown.
    if (strcmp(waze_text, cleaned) == 0 && waze_until_ms != 0) {
        return nullptr;
    }
    if (waze_dismissed[0] != '\0' && strcmp(waze_dismissed, cleaned) == 0) {
        return nullptr;
    }
    waze_dismissed[0] = '\0';
    memcpy(waze_text, cleaned, n + 1);
    waze_until_ms = millis() + kWazeExpiryMs;
    display_dirty = true;
    Serial.printf("WAZE %s\n", waze_text);
    return nullptr;
}

void monitor_waze_clear() {
    waze_text[0] = '\0';
    waze_until_ms = 0;
    display_dirty = true;
    Serial.println("WAZE clear");
}

void monitor_waze_state(MonitorWazeAlert& out) {
    snprintf(out.text, sizeof(out.text), "%s", waze_text);
}

// ------------------------------------------------- phone ownership hooks
// All loop-task only, called from ble_panel_loop and the protocol layer.

bool monitor_owner_enrolled() { return owner_enrolled.load(); }

bool monitor_phone_bonding_window_open() {
    if (owner_enrolled.load()) return false;
    if (repair_window_open) return true;
    return !claim_window_expired &&
           millis() < static_cast<uint32_t>(SANDBOX_PHONE_CLAIM_WINDOW_MS);
}

std::uint32_t monitor_phone_window_remaining_s() {
    const uint32_t now = millis();
    if (owner_enrolled.load()) return 0;
    if (repair_window_open && !time_reached(now, repair_window_until_ms)) {
        return (repair_window_until_ms - now) / 1000;
    }
    if (!claim_window_expired &&
        now < static_cast<uint32_t>(SANDBOX_PHONE_CLAIM_WINDOW_MS)) {
        return (static_cast<uint32_t>(SANDBOX_PHONE_CLAIM_WINDOW_MS) - now) /
               1000;
    }
    return 0;
}

std::uint32_t monitor_open_phone_window() {
    if (owner_enrolled.load()) {
        Serial.printf("OWNER %s forgotten for re-pairing\n",
                      owner_phone_address.toString().c_str());
        guarded_delete_bond(owner_phone_address);
        erase_identity_record(kPhoneLockKey);
        clear_owner();
    }
    repair_window_open = true;
    repair_window_until_ms = millis() + SANDBOX_PHONE_REPAIR_WINDOW_MS;
    display_dirty = true;
    Serial.println("PHONE window open: first phone to bond becomes owner");
    return SANDBOX_PHONE_REPAIR_WINDOW_MS / 1000;
}

std::uint32_t monitor_status_revision() { return status_revision; }

void monitor_status_snapshot(MonitorLinkState& link,
                             MonitorAlertFrame& alerts) {
    switch (link_state) {
        case LinkState::scanning: link = MonitorLinkState::scanning; break;
        case LinkState::connecting:
            link = MonitorLinkState::connecting;
            break;
        case LinkState::connected: link = MonitorLinkState::connected; break;
        case LinkState::backoff: link = MonitorLinkState::backoff; break;
    }
    alerts = MonitorAlertFrame{};
    const uint32_t now = millis();
    for (const AlertSlot& slot : current_alerts.slots) {
        if (!slot.active) continue;
        MonitorAlert& out = alerts.alerts[alerts.count];
        switch (classify_band(slot.band)) {
            case Band::x: out.band = MonitorBand::x; break;
            case Band::k: out.band = MonitorBand::k; break;
            case Band::ka: out.band = MonitorBand::ka; break;
            case Band::laser: out.band = MonitorBand::laser; break;
            case Band::other: out.band = MonitorBand::other; break;
        }
        switch (slot.direction) {
            case 'F': out.direction = MonitorDirection::front; break;
            case 'R': out.direction = MonitorDirection::rear; break;
            case 'S': out.direction = MonitorDirection::side; break;
            default: out.direction = MonitorDirection::none; break;
        }
        // The dashboard mirrors the panel's own eligibility verdict: a
        // muted (or still-held K) alert reports as muted so the app hides
        // it exactly like the matrix does.
        out.mute = alert_displayable(slot, now) ? MonitorMuteState::none
                                                : MonitorMuteState::muted;
        out.strength = slot.rssi;
        out.identity = alerts.count + 1;
        snprintf(out.frequency, sizeof(out.frequency), "%s", slot.info);
        ++alerts.count;
    }
}

const char* monitor_unpair_detector() {
    // Drop the link first so NimBLE is not mid-exchange with keys we are
    // about to delete.
    if (link_state == LinkState::connecting ||
        link_state == LinkState::connected) {
        drop_connection("unpair-detector command");
    }
    // Delete every non-owner bond: normally exactly the detector's, and
    // after an interrupted first pairing possibly a partial remnant. Fail
    // closed — if a delete fails, the lock stays and nothing reopens.
    SecurityInventory inventory;
    if (!read_security_inventory(inventory)) {
        return "could not read the security store";
    }
    for (int i = 0; i < inventory.our_count; ++i) {
        const NimBLEAddress address(inventory.our_addresses[i]);
        if (owner_enrolled.load() &&
            same_identity(address, owner_phone_address)) {
            continue;
        }
        if (!guarded_delete_bond(address)) {
            return "could not delete the detector bond";
        }
    }
    if (!clear_pairing_pending_record()) {
        return "could not erase the detector lock";
    }
    enrolled_address = NimBLEAddress();
    memset(detector_addr_val, 0, sizeof(detector_addr_val));
    detector_addr_type = 0;
    enrollment_latched.store(false);
    locked_security_failed.store(false);
    // Drop any scan match captured under the old lock; the next cycle
    // re-selects from scratch.
    peer_found.store(false);
    advertised_detector_model = DetectorModel::unknown;
    enrollment_state.store(EnrollmentState::open);
    if (link_state != LinkState::backoff) enter_state(LinkState::backoff);
    backoff_until_ms = millis();  // rescan immediately
    display_dirty = true;
    Serial.println(
        "ENROLLMENT reopened by unpair-detector: will pair the first "
        "R3/R3W/R4/R4W/R8/R8W that advertises");
    return nullptr;
}

MonitorPhoneVerdict monitor_validate_phone(const std::uint8_t addr_val[6],
                                           std::uint8_t addr_type,
                                           bool bonded) {
    ble_addr_t raw{};
    raw.type = addr_type;
    memcpy(raw.val, addr_val, 6);
    const NimBLEAddress address(raw);
    if (bonded && owner_enrolled.load() &&
        same_identity(address, owner_phone_address)) {
        return MonitorPhoneVerdict::authorized;
    }
    const bool detector_identity =
        enrollment_latched.load() && same_identity(address, enrolled_address);
    if (bonded && !detector_identity && monitor_phone_bonding_window_open()) {
        if (persist_owner_lock(address)) {
            repair_window_open = false;
            display_dirty = true;
            Serial.printf("OWNER phone enrolled: %s\n",
                          owner_phone_address.toString().c_str());
            return MonitorPhoneVerdict::adopted;
        }
        Serial.println("OWNER enroll failed: could not persist phone lock");
    }
    // Encrypted-but-unwelcome (no bond, wrong identity, or no window):
    // clean up whatever the exchange left behind and drop the link.
    if (bonded && !detector_identity) guarded_delete_bond(address);
    Serial.printf(
        "PHONE %s rejected (%s)\n", address.toString().c_str(),
        !bonded ? "pairing did not bond"
                : owner_enrolled.load() ? "unit already owned"
                                        : "window closed");
    return MonitorPhoneVerdict::rejected;
}

namespace {
// Defined with the panel-state JSON builder below.
Rgb computed_screen_color(int index);
}  // namespace

const char* monitor_screen_set(int index, const char* grid,
                               const std::uint8_t* rgb, bool& persisted) {
    persisted = false;
    if (index < 0 || index >= kScreenCount) return "unknown screen";
    Screen parsed;
    if (!parse_stored_grid(grid, parsed)) {
        return "rows must be 6 rows of 10 characters from . # 1-8";
    }
    RuntimeScreen& entry = g_screens[index];
    entry.art = parsed;
    entry.art_overridden = true;
    uint8_t flags = 0;
    if (rgb != nullptr) {
        entry.color = {rgb[0], rgb[1], rgb[2]};
        entry.color_overridden = true;
        flags |= kScreenFlagColor;
    } else {
        entry.color_overridden = false;
    }
    display_dirty = true;
    persisted = screen_store_save(index, grid, rgb, flags);
    Serial.printf("SCREEN %s overridden (persisted=%d)\n",
                  screen_id_from_index(index), persisted ? 1 : 0);
    return nullptr;
}

const char* monitor_screen_clear(int index, bool& persisted) {
    persisted = false;
    if (index == -1) {
        bool all_ok = true;
        for (int i = 0; i < kScreenCount; ++i) {
            RuntimeScreen& entry = g_screens[i];
            entry.art = *compiled_screen_for_index(i);
            entry.art_overridden = false;
            entry.color_overridden = false;
            all_ok = screen_store_erase(i) && all_ok;
        }
        display_dirty = true;
        persisted = all_ok;
        Serial.println("SCREEN overrides cleared (all)");
        return nullptr;
    }
    if (index < 0 || index >= kScreenCount) return "unknown screen";
    RuntimeScreen& entry = g_screens[index];
    entry.art = *compiled_screen_for_index(index);
    entry.art_overridden = false;
    entry.color_overridden = false;
    display_dirty = true;
    persisted = screen_store_erase(index);
    Serial.printf("SCREEN %s cleared\n", screen_id_from_index(index));
    return nullptr;
}

const char* monitor_screen_preview(int index, const char* grid,
                                   const std::uint8_t* rgb) {
    if (index < 0 || index >= kScreenCount) return "unknown screen";
    Screen parsed;
    if (!parse_stored_grid(grid, parsed)) {
        return "rows must be 6 rows of 10 characters from . # 1-8";
    }
    screen_preview_art = parsed;
    screen_preview_color =
        rgb != nullptr
            ? Rgb{rgb[0], rgb[1], rgb[2]}
            : screen_effective_color(index, computed_screen_color(index));
    screen_preview_active = true;
    screen_preview_until_ms = millis() + kScreenPreviewMs;
    display_dirty = true;
    return nullptr;
}

void monitor_screen_preview_clear() {
    if (screen_preview_active) {
        screen_preview_active = false;
        display_dirty = true;
    }
}

const char* monitor_display_mode_name(MonitorDisplayMode mode) {
    return display_mode_name(mode);
}

const char* monitor_link_state_label() {
    return link_state_name(link_state);
}

bool monitor_set_display_mode(MonitorDisplayMode mode) {
    if (current_display_mode() != mode) {
        monitor_config().display_mode = static_cast<uint8_t>(mode);
        display_dirty = true;
        Serial.printf("DISPLAY mode %s\n", display_mode_name(mode));
    }
    const bool persisted = config_store_persist();
    if (!persisted) {
        Serial.println("DISPLAY mode not persisted (NVS write failed)");
    }
    return persisted;
}

namespace {

// Inverse of parse_screen: reconstruct the screen_art.h character for one
// cell so the configuration pages preview exactly what this build compiled
// in.
char screen_cell(const Screen& screen, uint16_t row, uint16_t col) {
    if ((screen.art[row] >> col) & 1) return '#';
    const uint8_t threshold = screen.strength[row][col];
    return threshold != 0 ? static_cast<char>('0' + threshold) : '.';
}

// The color render() would actually use for a screen with no override:
// state hues for faces (connected shown settled), band colors for alert
// screens, Ka red for the direction examples, laser's uncapped color, and
// the pairing face's magenta.
Rgb computed_screen_color(int index) {
    switch (index) {
        case 0:
            return {kStartupSmileyPeak,
                    static_cast<uint8_t>(kStartupSmileyPeak * 5 / 8),
                    static_cast<uint8_t>(kStartupSmileyPeak / 6)};
        case 1: return link_face_color(LinkState::scanning, false);
        case 2: return link_face_color(LinkState::connecting, false);
        case 3: return link_face_color(LinkState::connected, true);
        case 4: return link_face_color(LinkState::backoff, false);
        case 5: return band_color(Band::k);
        case 6: return band_color(Band::ka);
        case 7: return band_color(Band::x);
        case 8: return band_color(Band::other);
        case 9: return band_color(Band::laser);
        case 10:
        case 11:
        case 12: return band_color(Band::ka);
        case 13: {
            const uint8_t hue[3] = {230, 60, 240};
            return scale_face_hue(hue);
        }
    }
    return {0, 0, 0};
}

size_t build_panel_state_json(char* out, size_t capacity) {
    size_t len = 0;
    bool ok = json_appendf(
        out, capacity, len,
        "{\"mode\":\"%s\",\"link\":\"%s\",\"silent_pixel\":[%u,%u],"
        "\"screens\":[",
        display_mode_name(current_display_mode()), link_state_name(link_state),
        static_cast<unsigned>(kSilentPixelRow),
        static_cast<unsigned>(kSilentPixelCol));
    for (int index = 0; ok && index < kScreenCount; ++index) {
        const RuntimeScreen& entry = g_screens[index];
        const Rgb color =
            screen_effective_color(index, computed_screen_color(index));
        const bool overridden =
            entry.art_overridden || entry.color_overridden;
        ok = json_appendf(out, capacity, len,
                          "%s{\"id\":\"%s\",\"color\":[%u,%u,%u],"
                          "\"overridden\":%s,\"rows\":[",
                          index == 0 ? "" : ",", screen_id_from_index(index),
                          static_cast<unsigned>(color.r),
                          static_cast<unsigned>(color.g),
                          static_cast<unsigned>(color.b),
                          overridden ? "true" : "false");
        for (uint16_t row = 0; ok && row < screen_rows; ++row) {
            char text[r8w_monitor_contract::screen_columns + 1] = {0};
            for (uint16_t col = 0;
                 col < r8w_monitor_contract::screen_columns; ++col) {
                text[col] = screen_cell(entry.art, row, col);
            }
            ok = json_appendf(out, capacity, len, "%s\"%s\"",
                              row == 0 ? "" : ",", text);
        }
        ok = ok && json_appendf(out, capacity, len, "]}");
    }
    ok = ok && json_appendf(out, capacity, len, "]}");
    return ok ? len : 0;
}

// Printed from monitor_loop() once the USB host is up (or the wait times
// out), never from setup: stalling boot for the host would stall the radio,
// and the radio reconnecting immediately is the whole point of the boot
// order. Everything setup printed before the host enumerated is lost on
// native USB, so this restates where enrollment and the link landed.
void print_boot_banner() {
    Serial.println();
    Serial.println("=== r8w sandbox monitor ===");
    Serial.printf("build:  %s %s\n", __DATE__, __TIME__);
    Serial.printf("panel:  Waveshare ESP32-S3-Touch-AMOLED-1.91 536x240 HUD\n");
    Serial.printf("pairing: %s\n",
                  SANDBOX_ALLOW_REPAIRING
                      ? "UNLOCKED (lock cleared every boot)"
                      : "locked (pair-once, erase flash to change)");
    Serial.printf("reset:  reason %d\n",
                  static_cast<int>(esp_reset_reason()));
    Serial.printf("display: %s mode\n",
                  display_mode_name(current_display_mode()));
    const EnrollmentState state = enrollment_state.load();
    if (state == EnrollmentState::locked) {
        Serial.printf("enrollment: locked to %s\n",
                      enrolled_address.toString().c_str());
    } else {
        Serial.printf("enrollment: %s\n",
                      state == EnrollmentState::open
                          ? "open"
                          : "fault (reason printed before the host opened)");
    }
    Serial.printf("link:   %s\n", link_state_name(link_state));
}

}  // namespace

void monitor_runtime_info(MonitorRuntimeInfo& out) {
    out.link_label = link_state_name(link_state);
    out.detector_enrolled =
        enrollment_state.load() == EnrollmentState::locked;
    out.detector_addr[0] = '\0';
    if (out.detector_enrolled) {
        const std::string addr = enrolled_address.toString();
        snprintf(out.detector_addr, sizeof(out.detector_addr), "%s",
                 addr.c_str());
    }
    out.detector_model = detector_model_name(peer_detector_model);
    snprintf(out.detector_fw, sizeof(out.detector_fw), "%s",
             detector_fw_rev);
    snprintf(out.detector_sw, sizeof(out.detector_sw), "%s",
             detector_sw_rev);
    out.owner_enrolled = owner_enrolled.load();
    out.phone_window_open = monitor_phone_bonding_window_open();
    out.phone_window_remaining_s = monitor_phone_window_remaining_s();
    out.free_heap = esp_get_free_heap_size();
    out.uptime_s = millis() / 1000;
}

size_t monitor_panel_state_json_snapshot(const char** out) {
    // The one panel-state buffer, shared by every configuration channel:
    // all callers run on the loop task and consume it before returning, so
    // two channels can never need it at once. ~1.7 KB used today; the
    // builder fails whole (returns 0) rather than truncating if screen_art
    // ever outgrows it.
    static char buf[4096];
    const size_t len = build_panel_state_json(buf, sizeof(buf));
    *out = len != 0 ? buf : nullptr;
    return len;
}

void monitor_setup() {
    // No waiting for the USB host here — the banner prints from
    // monitor_loop() once the host opens the port (print_boot_banner). Every
    // millisecond spent in setup is a millisecond the radio is not
    // reconnecting to a saved detector.
    Serial.begin(115200);

    config_store_load();
    init_runtime_screens();
    // A stub in default builds (nothing is served over WiFi). When the WiFi
    // panel is compiled in, this raises the AP before the boot animations
    // so it is reachable while the greeting plays instead of seconds later.
    web_panel_setup();

    if (!hud_begin()) {
        Serial.println("HUD: display init failed — continuing without panel");
    }
    hud_touch_begin();
#if SANDBOX_PANEL_SELFTEST >= 2
    // Probe-hold mode still runs synchronously and ahead of BLE: it is a
    // meter target, not a boot — it never returns and must pair with
    // nothing. It also still overrides silent mode, as before.
    panel_selftest();
#endif
    if (current_display_mode() == MonitorDisplayMode::normal) {
        // The sweep and greeting play on their own task so the BLE bring-up
        // below — and the scan/connect state machine once loop() starts —
        // runs underneath them instead of after them.
        boot_animation_active.store(true);
        if (xTaskCreate(boot_animation_task, "r8w-boot-anim", 8192, nullptr,
                        1, nullptr) != pdPASS) {
            // No task, no overlap: fall back to the old blocking boot.
            boot_animation_active.store(false);
#if SANDBOX_PANEL_SELFTEST
            panel_selftest();
#endif
            preview_startup_smiley();
        }
    } else {
        // Silent boots straight to a dark panel — no sweep, no greeting (a
        // mode whose point is a dark panel must not flash 60 pixels at
        // power-up) — but still needs an explicit first repaint.
        hud_clear();
        display_dirty = true;
        Serial.println(
            "sandbox: selftest and greeting skipped (silent display mode)");
    }

    if (!NimBLEDevice::init("R8w Sandbox Monitor")) {
        mark_enrollment_fault("BLE initialization failed");
        return;
    }
    // Owner first: the enrollment inventory checks must already know which
    // bond belongs to the phone.
    initialize_owner();
    initialize_enrollment();
    if (!install_bond_store_guard()) {
        mark_enrollment_fault("could not install bond-store guard");
    }
    NimBLEDevice::setMTU(kRequestedMtu);
    NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);
    NimBLEDevice::setSecurityAuth(true /*bond*/, false /*mitm*/, true /*sc*/);

    // The phone-facing config service. After NimBLE init (it creates the
    // GATT server), before the first scan cycle so advertising and
    // scanning start together.
    ble_panel_setup();

    NimBLEScan* scan = NimBLEDevice::getScan();
    scan->setScanCallbacks(&scan_handler, false);
    scan->setInterval(kScanIntervalMs);
    scan->setWindow(kScanWindowMs);
    scan->setActiveScan(true);
    scan->setMaxResults(0);

    ble_runtime_ready = true;
    if (enrollment_state.load() != EnrollmentState::fault) {
        enter_state(LinkState::scanning);
        // Kick the first scan cycle now rather than on the first loop()
        // pass: with a saved detector, discovery under the greeting is what
        // makes power-on reconnects immediate.
        start_scan_cycle();
    }
}

void monitor_loop() {
    const uint32_t now = millis();

    // The old setup-blocking host wait, made non-blocking: print the banner
    // the moment the host opens the port, or once into the void after the
    // same 2 s bound (UART0 builds are always truthy and print immediately).
    static bool banner_printed = false;
    if (!banner_printed && (Serial || now >= 2000)) {
        banner_printed = true;
        print_boot_banner();
    }

    // Panel handoff: while the boot animation task owns the strip, renders
    // are deferred (display_dirty accumulates); its falling edge forces the
    // first repaint so the panel shows the link as it is by then.
    static bool boot_animation_was_active = false;
    const bool boot_animating = boot_animation_active.load();
    if (boot_animation_was_active && !boot_animating) display_dirty = true;
    boot_animation_was_active = boot_animating;

    // Before the fault early-return on purpose: every configuration channel
    // must stay reachable even when enrollment is fault-locked.
    web_panel_loop();
    serial_panel_loop();
    ble_panel_loop();
    if (!boot_animating) {
        handle_hud_gestures();
        touch_mock_tick(now);
    }

    // Phone-bonding window bookkeeping, also ahead of the fault return so
    // an owner can still (re)claim a faulted unit. The guard's atomic gets
    // a fresh verdict every pass.
    if (repair_window_open && time_reached(now, repair_window_until_ms)) {
        repair_window_open = false;
        display_dirty = true;
        Serial.println("PHONE window closed (timeout)");
    }
    if (!claim_window_expired &&
        now >= static_cast<uint32_t>(SANDBOX_PHONE_CLAIM_WINDOW_MS)) {
        claim_window_expired = true;
        if (!owner_enrolled.load()) {
            Serial.println(
                "PHONE claim window closed; hold BOOT ~3 s (or power-cycle) "
                "to claim this unit");
        }
    }
    guard_allow_phone.store(!owner_enrolled.load() &&
                            !detector_pairing_session.load() &&
                            (repair_window_open || !claim_window_expired));
    // Sunset/sunrise flip the panel brightness on their own; an idle face
    // can otherwise sit unrendered for minutes and hold the old level.
    {
        static bool was_night = false;
        const bool is_night = night_now();
        if (is_night != was_night) {
            was_night = is_night;
            display_dirty = true;
            Serial.printf("CLOCK now %s at %02u:%02u — panel %s\n",
                          is_night ? "night" : "day",
                          static_cast<unsigned>(clock_minute_now() / 60),
                          static_cast<unsigned>(clock_minute_now() % 60),
                          is_night ? "dimmed to night level" : "back to full");
        }
    }

    // The pairing face pulses on time, not on events.
    if (repair_window_open && !boot_animating) {
        static uint32_t last_pulse_bucket = 0;
        const uint32_t bucket = now / 100;
        if (bucket != last_pulse_bucket) {
            last_pulse_bucket = bucket;
            display_dirty = true;
        }
    }

#if SANDBOX_BRINGUP_HEARTBEAT
    static uint32_t last_heartbeat_ms = 0;
    if (now - last_heartbeat_ms >= 5000) {
        last_heartbeat_ms = now;
        Serial.printf("alive: up %lus, link=%d, enrollment=%d, ble_ready=%d\n",
                      static_cast<unsigned long>(now / 1000),
                      static_cast<int>(link_state),
                      static_cast<int>(enrollment_state.load()),
                      ble_runtime_ready ? 1 : 0);
    }
#endif

    if (!ble_runtime_ready ||
        enrollment_state.load() == EnrollmentState::fault) {
        if (display_dirty && !boot_animating) render();
        delay(50);
        return;
    }

    switch (link_state) {
        case LinkState::scanning:
            if (peer_found.load()) {
                // onResult already stopped the scan on the host task.
                enter_state(LinkState::connecting);
            } else {
                start_scan_cycle();
            }
            break;

        case LinkState::connecting:
            if (establish_connection()) {
                enter_state(LinkState::connected);
            } else {
                drop_connection("setup failed");
            }
            // Whatever happened inside, the first-pairing session is over;
            // the phone-bonding window may reopen on the next pass.
            detector_pairing_session.store(false);
            break;

        case LinkState::connected:
            if (peer_disconnected.load() || client == nullptr ||
                !client->isConnected()) {
                drop_connection("link lost");
                break;
            }
            consume_mailboxes();
            break;

        case LinkState::backoff:
            if (time_reached(now, backoff_until_ms)) {
                enter_state(LinkState::scanning);
            }
            break;
    }

    // Safety net: both protocols normally send explicit all-clear frames, but
    // a lost update must not leave a stale detector alert on the display.
    if (!touch_mock_active && link_state == LinkState::connected &&
        current_alerts.active_count > 0 &&
        time_reached(now,
                     last_alert_frame_ms + current_alert_expiry_ms)) {
        Serial.println("ALERT expired (no updates)");
        clear_alerts();
    }
    // The editor's volatile screen preview expires on its own so a
    // crashed app cannot wedge the panel on a half-painted frame.
    if (screen_preview_active &&
        time_reached(now, screen_preview_until_ms)) {
        screen_preview_active = false;
        display_dirty = true;
    }
    if (waze_text[0] != '\0' && waze_until_ms != 0 &&
        time_reached(now, waze_until_ms)) {
        Serial.println("WAZE expired");
        monitor_waze_clear();
    }
    update_alert_effects(now);
    // The connected face animates on time, not on events: everything else
    // only repaints when state changes, so ask for a frame whenever the face
    // is on screen and its bob offset or its green-to-white handoff has
    // ticked over.
    const bool visible_alerts =
        frame_has_visible_alerts(current_alerts, now);
    // A connect can complete under the boot animation, and an alert can land
    // right behind it. The greeting yields: cut it short and let the falling
    // edge above repaint straight into the alert screen.
    if (boot_animating && link_state == LinkState::connected &&
        (visible_alerts || attention_active(now))) {
        boot_animation_abort.store(true);
    }
    // A K alert can become displayable purely by time (its unmuted hold-off
    // settling), so visibility changes must repaint even between frames.
    static bool last_visible_alerts = false;
    if (visible_alerts != last_visible_alerts) {
        last_visible_alerts = visible_alerts;
        display_dirty = true;
    }
    // HUD idle chrome (PPI ping, pairing pulse) animates on a timer.
    if (!boot_animating && !visible_alerts) {
        static uint32_t last_hud_anim_ms = 0;
        if (now - last_hud_anim_ms >= 40) {
            last_hud_anim_ms = now;
            display_dirty = true;
        }
    }
    if (display_dirty && !boot_animating) render();
    delay(5);
}
