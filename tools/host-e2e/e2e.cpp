// Host-side end-to-end harness for the configuration protocol: compiles
// the real panel_protocol.cpp and config_store.cpp against stubbed monitor
// hooks and an in-memory NVS fake, feeds the wire bytes a client sends,
// and asserts the response bytes exactly — including persistence across a
// simulated reboot (config_store_load again on the same fake flash). Run
// with tools/host-e2e/run.sh; not part of the firmware build.
#include "config_store.h"
#include "panel_protocol.h"
#include "r8w_monitor.h"

#include "nvs.h"  // the fake in fakes/

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// ---- stubs for the monitor API the protocol layer calls -------------------
static bool g_snapshot_ok = true;
static int g_config_applied = 0;
static int g_preview_applied = 0;
static int g_preview_cleared = 0;
static MonitorAlertFrame g_last_preview;
static std::uint32_t g_last_expiry = 0;

MonitorDisplayMode monitor_display_mode() {
    return static_cast<MonitorDisplayMode>(monitor_config().display_mode);
}
bool monitor_set_display_mode(MonitorDisplayMode mode) {
    monitor_config().display_mode = static_cast<std::uint8_t>(mode);
    return config_store_persist();
}
const char* monitor_display_mode_name(MonitorDisplayMode mode) {
    return mode == MonitorDisplayMode::silent ? "silent" : "normal";
}
const char* monitor_link_state_label() { return "scanning"; }
void monitor_config_applied() { ++g_config_applied; }
std::size_t monitor_panel_state_json_snapshot(const char** out) {
    static const char kJson[] = "{\"mode\":\"normal\",\"link\":\"scanning\",\"screens\":[]}";
    if (!g_snapshot_ok) { *out = nullptr; return 0; }
    *out = kJson;
    return sizeof(kJson) - 1;
}
void monitor_runtime_info(MonitorRuntimeInfo& out) {
    out.link_label = "scanning";
    out.detector_enrolled = true;
    snprintf(out.detector_addr, sizeof(out.detector_addr), "%s",
             "aa:bb:cc:dd:ee:ff");
    out.owner_enrolled = true;
    out.phone_window_open = false;
    out.phone_window_remaining_s = 0;
    out.detector_model = "R8";
    snprintf(out.detector_fw, sizeof(out.detector_fw), "%s", "1.0.9");
    snprintf(out.detector_sw, sizeof(out.detector_sw), "%s", "R8W_1.09");
    out.free_heap = 123456;
    out.uptime_s = 42;
}
static int g_unpairs = 0;
static bool g_unpair_ok = true;
const char* monitor_unpair_detector() {
    if (!g_unpair_ok) return "could not delete the detector bond";
    ++g_unpairs;
    return nullptr;
}
static std::uint32_t g_status_revision = 1;
static MonitorLinkState g_link = MonitorLinkState::connected;
static MonitorAlertFrame g_alerts;
std::uint32_t monitor_status_revision() { return g_status_revision; }
void monitor_status_snapshot(MonitorLinkState& link,
                             MonitorAlertFrame& alerts) {
    link = g_link;
    alerts = g_alerts;
}
static int g_windows_opened = 0;
std::uint32_t monitor_open_phone_window() {
    ++g_windows_opened;
    return 300;
}
// Clock stub mirrors the device's day rule (sunrise <= now < sunset, day
// while unsynced) so the clock-ack's night verdict is covered end to end.
static bool g_clock_synced = false;
static std::uint16_t g_clock_now = 0;
static std::uint16_t g_clock_sunrise = 0;
static std::uint16_t g_clock_sunset = 0;
void monitor_clock_sync(std::uint16_t now_min, std::uint16_t sunrise_min,
                        std::uint16_t sunset_min) {
    g_clock_synced = true;
    g_clock_now = now_min;
    g_clock_sunrise = sunrise_min;
    g_clock_sunset = sunset_min;
}
void monitor_clock_state(MonitorClockState& out) {
    out.synced = g_clock_synced;
    out.minute = g_clock_synced ? g_clock_now : 0;
    out.sunrise = g_clock_sunrise;
    out.sunset = g_clock_sunset;
    out.night = g_clock_synced && !(g_clock_now >= g_clock_sunrise &&
                                    g_clock_now < g_clock_sunset);
}
bool monitor_owner_enrolled() { return true; }
bool monitor_phone_bonding_window_open() { return false; }
std::uint32_t monitor_phone_window_remaining_s() { return 0; }
MonitorPhoneVerdict monitor_validate_phone(const std::uint8_t*, std::uint8_t,
                                           bool) {
    return MonitorPhoneVerdict::rejected;
}
// Screen hooks: charset validation mimics parse_stored_grid on the device;
// storage goes through the REAL screen_store so blob IO is covered.
static int g_screen_previews = 0;
static int g_screen_preview_clears = 0;
static bool grid_chars_valid(const char* grid) {
    for (int i = 0; i < 60; ++i) {
        const char c = grid[i];
        if (c != '.' && c != '#' && !(c >= '1' && c <= '8')) return false;
    }
    return true;
}
const char* monitor_screen_set(int index, const char* grid,
                               const std::uint8_t* rgb, bool& persisted) {
    persisted = false;
    if (index < 0 || index >= kScreenCount) return "unknown screen";
    if (!grid_chars_valid(grid)) {
        return "rows must be 6 rows of 10 characters from . # 1-8";
    }
    persisted = screen_store_save(index, grid, rgb,
                                  rgb != nullptr ? kScreenFlagColor : 0);
    return nullptr;
}
const char* monitor_screen_clear(int index, bool& persisted) {
    persisted = false;
    if (index == -1) {
        bool ok = true;
        for (int i = 0; i < kScreenCount; ++i) ok = screen_store_erase(i) && ok;
        persisted = ok;
        return nullptr;
    }
    if (index < 0 || index >= kScreenCount) return "unknown screen";
    persisted = screen_store_erase(index);
    return nullptr;
}
const char* monitor_screen_preview(int index, const char* grid,
                                   const std::uint8_t* /*rgb*/) {
    if (index < 0 || index >= kScreenCount) return "unknown screen";
    if (!grid_chars_valid(grid)) {
        return "rows must be 6 rows of 10 characters from . # 1-8";
    }
    ++g_screen_previews;
    return nullptr;
}
void monitor_screen_preview_clear() { ++g_screen_preview_clears; }
void monitor_setup() {}
void monitor_loop() {}
void monitor_external_set_link_state(MonitorLinkState) {}
void monitor_external_apply_alerts(const MonitorAlertFrame& frame,
                                   std::uint32_t expiry_ms) {
    g_last_preview = frame;
    g_last_expiry = expiry_ms;
    ++g_preview_applied;
}
void monitor_external_clear_alerts() { ++g_preview_cleared; }

static MonitorRoadState g_road;
static MonitorWazeAlert g_waze;
void monitor_road_set(std::uint8_t speed_limit, bool mph, const char* street) {
    g_road.speed_limit = speed_limit;
    g_road.mph = mph;
    if (street == nullptr) {
        g_road.street[0] = '\0';
    } else {
        snprintf(g_road.street, sizeof(g_road.street), "%s", street);
    }
}
void monitor_road_clear() { g_road = MonitorRoadState{}; }
void monitor_road_state(MonitorRoadState& out) { out = g_road; }
const char* monitor_waze_set(const char* text) {
    if (text == nullptr) return "waze text missing";
    for (const char* p = text; *p != '\0'; ++p) {
        const unsigned char c = static_cast<unsigned char>(*p);
        if (c < 32 || c > 126) return "waze text must be printable ASCII";
        if (c == '"' || c == '\\') return "waze text cannot contain quotes";
    }
    snprintf(g_waze.text, sizeof(g_waze.text), "%s", text);
    return nullptr;
}
void monitor_waze_clear() { g_waze = MonitorWazeAlert{}; }
void monitor_waze_state(MonitorWazeAlert& out) { out = g_waze; }

// ---- capture sink ----------------------------------------------------------
// With an argv[1] path, every request ("> "-prefixed) and verbatim response
// byte is teed into a transcript file — the golden corpus the Flutter
// app's codec-conformance tests replay (app/test/transcript_test.dart).
static FILE* g_transcript = nullptr;
static std::vector<std::string> g_lines;
static void capture(void*, const char* line, std::size_t len) {
    g_lines.push_back(std::string(line, len));
    if (g_transcript != nullptr) fwrite(line, 1, len, g_transcript);
    assert(line[len] == '\0');  // NUL-terminated as documented
}
static bool g_events_on = false;
static const PanelSink kSink{capture, nullptr, &g_events_on};
static const PanelSink kNoEventsSink{capture, nullptr, nullptr};

static void feed(PanelLineAssembler& a, const char* s) {
    if (g_transcript != nullptr) fprintf(g_transcript, "> %s", s);
    // Byte at a time, exactly like serial_panel_loop pumps it.
    for (const char* p = s; *p; ++p) panel_protocol_feed(a, p, 1, kSink);
}
static int g_failures = 0;
static void expect(const char* what, const std::string& got, const std::string& want) {
    if (got != want) {
        ++g_failures;
        std::printf("FAIL %s\n  got:  %s\n  want: %s\n", what, got.c_str(), want.c_str());
    } else {
        std::printf("ok   %s\n", what);
    }
}
static void check(const char* what, bool condition) {
    if (!condition) {
        ++g_failures;
        std::printf("FAIL %s\n", what);
    } else {
        std::printf("ok   %s\n", what);
    }
}

static const char* kDefaultConfigJson =
    "r8w:config={\"mode\":\"normal\",\"face_level\":12,\"night_pct\":25,"
    "\"bob_ms\":1432,"
    "\"green_ms\":5000,\"k_confirm_ms\":500,\"quiet_connect\":true,"
    "\"blip\":{\"ka\":true,\"k\":true,\"ms\":80},"
    "\"bands\":{\"x\":true,\"k\":true,\"ka\":true,\"other\":true},"
    "\"colors\":{\"x\":\"003800\",\"k\":\"402400\",\"ka\":\"480000\","
    "\"laser\":\"FF0000\",\"other\":\"282828\"},"
    "\"faces\":{\"scanning\":\"0000FF\",\"connecting\":\"FFAA00\","
    "\"connected_new\":\"00FF00\",\"connected\":\"FFFFFF\","
    "\"backoff\":\"FF0000\"},\"radar\":\"28DC5A\",\"radar_style\":\"ping\"}\n";

int main(int argc, char** argv) {
    if (argc > 1) g_transcript = fopen(argv[1], "w");
    PanelLineAssembler a;
    fake_nvs_reset();
    config_store_load();

    // ---- protocol basics (pre-config regression set) -----------------------

    // ping? — build stamp varies, check the fixed skeleton around it.
    feed(a, "r8w:ping?\n");
    assert(g_lines.size() == 1);
    {
        const std::string& l = g_lines[0];
        const char* head = "r8w:pong={\"proto\":2,\"name\":\"r8w-monitor\",\"build\":\"";
        expect("pong head", l.substr(0, std::strlen(head)), head);
        expect("pong tail", l.substr(l.size() - 3), "\"}\n");
    }

    // info? — build stamp varies, check head and tail around it.
    g_lines.clear();
    feed(a, "r8w:info?\n");
    assert(g_lines.size() == 1);
    {
        const std::string& l = g_lines[0];
        expect("info head", l.substr(0, 25), "r8w:info={\"proto\":2,\"buil");
        const char* tail =
            "\",\"link\":\"scanning\","
            "\"detector\":{\"enrolled\":true,\"addr\":\"aa:bb:cc:dd:ee:ff\","
            "\"model\":\"R8\",\"fw\":\"1.0.9\",\"sw\":\"R8W_1.09\"},"
            "\"owner\":{\"enrolled\":true},"
            "\"repair\":{\"open\":false,\"remaining_s\":0},"
            "\"heap\":123456,\"uptime_s\":42}\n";
        expect("info tail", l.substr(l.size() - std::strlen(tail)), tail);
    }

    // unpair-detector!
    g_lines.clear();
    feed(a, "r8w:unpair-detector!\n");
    expect("unpair ack", g_lines.at(0),
           "r8w:unpair-ack={\"ok\":true,\"enrollment\":\"open\"}\n");
    check("unpair ran", g_unpairs == 1);
    g_unpair_ok = false;
    g_lines.clear();
    feed(a, "r8w:unpair-detector!\n");
    expect("unpair fail-closed", g_lines.at(0),
           "r8w:err={\"error\":\"could not delete the detector bond\"}\n");
    g_unpair_ok = true;

    // phone-window!
    g_lines.clear();
    feed(a, "r8w:phone-window!\n");
    expect("phone-window ack", g_lines.at(0),
           "r8w:phone-window-ack={\"ok\":true,\"open\":true,"
           "\"window_s\":300}\n");
    check("phone window opened", g_windows_opened == 1);

    // link?
    g_lines.clear();
    feed(a, "r8w:link?\n");
    expect("link", g_lines.at(0),
           "r8w:link={\"mode\":\"normal\",\"link\":\"scanning\"}\n");

    // panel?
    g_lines.clear();
    feed(a, "r8w:panel?\n");
    expect("panel", g_lines.at(0),
           "r8w:panel={\"mode\":\"normal\",\"link\":\"scanning\",\"screens\":[]}\n");

    // panel? with an over-large document
    g_snapshot_ok = false;
    g_lines.clear();
    feed(a, "r8w:panel?\n");
    expect("panel overflow", g_lines.at(0),
           "r8w:err={\"error\":\"panel state overflowed its buffer\"}\n");
    g_snapshot_ok = true;

    // mode=silent with CRLF framing; persists through the config blob now.
    g_lines.clear();
    feed(a, "r8w:mode=silent\r\n");
    expect("mode-ack silent", g_lines.at(0),
           "r8w:mode-ack={\"ok\":true,\"mode\":\"silent\",\"persisted\":true}\n");
    check("mode reached config blob",
          fake_nvs_storage().count("r8w-monitor/cfg") == 1);

    // mode persist failure still acks with persisted:false
    fake_nvs_fail_writes(true);
    g_lines.clear();
    feed(a, "r8w:mode=normal\n");
    expect("mode-ack unpersisted", g_lines.at(0),
           "r8w:mode-ack={\"ok\":true,\"mode\":\"normal\",\"persisted\":false}\n");
    fake_nvs_fail_writes(false);

    // bad mode value
    g_lines.clear();
    feed(a, "r8w:mode=blue\n");
    expect("mode err", g_lines.at(0),
           "r8w:err={\"error\":\"mode must be normal or silent\"}\n");

    // unknown command
    g_lines.clear();
    feed(a, "r8w:reboot!\n");
    expect("unknown", g_lines.at(0), "r8w:err={\"error\":\"unknown command\"}\n");

    // unprefixed line: ignored silently (human with a terminal)
    g_lines.clear();
    feed(a, "hello there\n");
    check("unprefixed ignored", g_lines.empty());

    // over-long line: dropped whole, next command unharmed
    g_lines.clear();
    std::string junk = "r8w:";
    junk.append(400, 'x');
    junk += "\nr8w:link?\n";
    feed(a, junk.c_str());
    check("overflow dropped whole", g_lines.size() == 1);
    if (g_lines.size() == 1) {
        expect("overflow then link", g_lines.at(0),
               "r8w:link={\"mode\":\"normal\",\"link\":\"scanning\"}\n");
    }

    // multi-command burst in one buffer (chunked feed, not byte-at-a-time)
    g_lines.clear();
    const char* burst = "r8w:link?\nr8w:mode=silent\nr8w:link?\n";
    panel_protocol_feed(a, burst, std::strlen(burst), kSink);
    check("burst count", g_lines.size() == 3);
    if (g_lines.size() == 3) {
        expect("burst 3", g_lines.at(2),
               "r8w:link={\"mode\":\"silent\",\"link\":\"scanning\"}\n");
    }

    // ---- config store: defaults, sets, bounds ------------------------------

    fake_nvs_reset();
    config_store_load();
    g_lines.clear();
    feed(a, "r8w:config?\n");
    expect("config defaults", g_lines.at(0), kDefaultConfigJson);

    g_config_applied = 0;
    g_lines.clear();
    feed(a, "r8w:set=face_level=64\n");
    expect("set face_level", g_lines.at(0),
           "r8w:set-ack={\"ok\":true,\"key\":\"face_level\",\"value\":\"64\","
           "\"persisted\":true}\n");
    check("set applied to RAM", monitor_config().face_level == 64);
    check("set triggered repaint hook", g_config_applied == 1);

    g_lines.clear();
    feed(a, "r8w:set=face_level=0\n");
    expect("set face_level bound", g_lines.at(0),
           "r8w:err={\"error\":\"face_level must be 1-255\"}\n");
    check("bad set left RAM alone", monitor_config().face_level == 64);

    g_lines.clear();
    feed(a, "r8w:set=k_confirm_ms=800\n");
    expect("set k_confirm", g_lines.at(0),
           "r8w:set-ack={\"ok\":true,\"key\":\"k_confirm_ms\",\"value\":\"800\","
           "\"persisted\":true}\n");

    g_lines.clear();
    feed(a, "r8w:set=k_confirm_ms=99999\n");
    expect("set k_confirm bound", g_lines.at(0),
           "r8w:err={\"error\":\"k_confirm_ms must be 0-10000\"}\n");

    g_lines.clear();
    feed(a, "r8w:set=color_ka=FF2000\n");
    expect("set color", g_lines.at(0),
           "r8w:set-ack={\"ok\":true,\"key\":\"color_ka\",\"value\":\"FF2000\","
           "\"persisted\":true}\n");
    check("color applied",
          monitor_config().band_colors[kCfgBandKa][0] == 0xFF &&
              monitor_config().band_colors[kCfgBandKa][1] == 0x20 &&
              monitor_config().band_colors[kCfgBandKa][2] == 0x00);

    g_lines.clear();
    feed(a, "r8w:set=color_ka=RED\n");
    expect("set color bad hex", g_lines.at(0),
           "r8w:err={\"error\":\"color must be RRGGBB hex\"}\n");

    g_lines.clear();
    feed(a, "r8w:set=band_x=off\n");
    expect("set band off", g_lines.at(0),
           "r8w:set-ack={\"ok\":true,\"key\":\"band_x\",\"value\":\"off\","
           "\"persisted\":true}\n");
    check("band bit cleared",
          (monitor_config().band_enable & kCfgEnableX) == 0);

    g_lines.clear();
    feed(a, "r8w:set=color_radar=FF00AA\n");
    expect("set radar color", g_lines.at(0),
           "r8w:set-ack={\"ok\":true,\"key\":\"color_radar\",\"value\":\"FF00AA\","
           "\"persisted\":true}\n");
    check("radar color applied",
          monitor_config().radar_color[0] == 0xFF &&
              monitor_config().radar_color[1] == 0x00 &&
              monitor_config().radar_color[2] == 0xAA);

    g_lines.clear();
    feed(a, "r8w:set=color_radar=red\n");
    expect("set radar color bad hex", g_lines.at(0),
           "r8w:err={\"error\":\"color must be RRGGBB hex\"}\n");

    g_lines.clear();
    feed(a, "r8w:set=radar_style=arcs\n");
    expect("set radar style", g_lines.at(0),
           "r8w:set-ack={\"ok\":true,\"key\":\"radar_style\",\"value\":\"arcs\","
           "\"persisted\":true}\n");
    check("radar style applied",
          monitor_config().radar_style == kCfgRadarArcs);

    g_lines.clear();
    feed(a, "r8w:set=radar_style=flow\n");
    expect("set radar style flow", g_lines.at(0),
           "r8w:set-ack={\"ok\":true,\"key\":\"radar_style\",\"value\":\"flow\","
           "\"persisted\":true}\n");

    g_lines.clear();
    feed(a, "r8w:set=radar_style=disco\n");
    expect("set radar style bad", g_lines.at(0),
           "r8w:err={\"error\":\"radar_style must be ping, arcs, or flow\"}\n");

    g_lines.clear();
    feed(a, "r8w:set=band_x=maybe\n");
    expect("set band bad bool", g_lines.at(0),
           "r8w:err={\"error\":\"value must be on or off\"}\n");

    g_lines.clear();
    feed(a, "r8w:set=blip_ms=5000\n");
    expect("set blip bound", g_lines.at(0),
           "r8w:err={\"error\":\"blip_ms must be 10-2000\"}\n");

    g_lines.clear();
    feed(a, "r8w:set=night_pct=40\n");
    expect("set night_pct", g_lines.at(0),
           "r8w:set-ack={\"ok\":true,\"key\":\"night_pct\",\"value\":\"40\","
           "\"persisted\":true}\n");
    check("night_pct applied", monitor_config().night_pct == 40);

    g_lines.clear();
    feed(a, "r8w:set=night_pct=0\n");
    expect("set night_pct low bound", g_lines.at(0),
           "r8w:err={\"error\":\"night_pct must be 1-100\"}\n");

    g_lines.clear();
    feed(a, "r8w:set=night_pct=101\n");
    expect("set night_pct high bound", g_lines.at(0),
           "r8w:err={\"error\":\"night_pct must be 1-100\"}\n");

    g_lines.clear();
    feed(a, "r8w:set=warp_drive=on\n");
    expect("set unknown key", g_lines.at(0),
           "r8w:err={\"error\":\"unknown key\"}\n");

    g_lines.clear();
    feed(a, "r8w:set=face_level\n");
    expect("set missing value", g_lines.at(0),
           "r8w:err={\"error\":\"set needs key=value\"}\n");

    // ---- persistence across a simulated reboot -----------------------------

    monitor_config().face_level = 200;  // unsaved RAM change...
    config_store_load();                // ...reboot: reload from fake flash
    check("reboot restored persisted face_level",
          monitor_config().face_level == 64);
    check("reboot restored persisted night_pct",
          monitor_config().night_pct == 40);
    check("reboot restored persisted k_confirm",
          monitor_config().k_confirm_ms == 800);
    check("reboot restored persisted color",
          monitor_config().band_colors[kCfgBandKa][0] == 0xFF);
    check("reboot restored band enable",
          (monitor_config().band_enable & kCfgEnableX) == 0);
    check("reboot restored radar color",
          monitor_config().radar_color[0] == 0xFF &&
              monitor_config().radar_color[2] == 0xAA);
    check("reboot restored radar style",
          monitor_config().radar_style == kCfgRadarFlow);

    // ---- corrupt blob falls back to defaults -------------------------------

    {
        auto& blob = fake_nvs_storage()["r8w-monitor/cfg"];
        blob[10] ^= 0xFF;  // flip bits inside the record
        config_store_load();
        check("corrupt blob -> defaults", monitor_config().face_level == 12);
    }

    // ---- pre-night_pct blob: reserved byte 0 reads as the default ----------

    {
        monitor_config().night_pct = 0;  // what the first blobs persisted
        config_store_persist();
        config_store_load();
        check("legacy zero night_pct -> default",
              monitor_config().night_pct == 25);
    }

    {
        memset(monitor_config().radar_color, 0, 3);
        config_store_persist();
        config_store_load();
        check("legacy zero radar -> default phosphor",
              monitor_config().radar_color[0] == 40 &&
                  monitor_config().radar_color[1] == 220 &&
                  monitor_config().radar_color[2] == 90);
    }

    // ---- legacy disp-mode migration ----------------------------------------

    fake_nvs_reset();
    fake_nvs_storage()["r8w-monitor/disp-mode"] = {1};
    config_store_load();
    check("legacy silent migrated", monitor_config().display_mode == 1);
    check("legacy key erased",
          fake_nvs_storage().count("r8w-monitor/disp-mode") == 0);
    check("migration wrote the blob",
          fake_nvs_storage().count("r8w-monitor/cfg") == 1);
    config_store_load();
    check("migrated mode survives reload", monitor_config().display_mode == 1);

    // ---- preview command ----------------------------------------------------

    g_lines.clear();
    feed(a, "r8w:preview=ka:7:F\n");
    expect("preview ka", g_lines.at(0), "r8w:preview-ack={\"ok\":true}\n");
    check("preview frame applied",
          g_preview_applied == 1 && g_last_preview.count == 1 &&
              g_last_preview.alerts[0].band == MonitorBand::ka &&
              g_last_preview.alerts[0].strength == 7 &&
              g_last_preview.alerts[0].direction == MonitorDirection::front &&
              g_last_expiry == 3000);

    g_lines.clear();
    feed(a, "r8w:preview=k:5:0\n");
    expect("preview k", g_lines.at(0), "r8w:preview-ack={\"ok\":true}\n");
    check("preview no direction",
          g_last_preview.alerts[0].direction == MonitorDirection::none);

    g_lines.clear();
    feed(a, "r8w:preview=k:9:0\n");
    expect("preview bad rssi", g_lines.at(0),
           "r8w:err={\"error\":\"preview needs band:rssi:dir or clear\"}\n");

    g_lines.clear();
    feed(a, "r8w:preview=clear\n");
    expect("preview clear", g_lines.at(0),
           "r8w:preview-ack={\"ok\":true,\"cleared\":true}\n");
    check("preview cleared", g_preview_cleared == 1);

    // ---- clock relay (phone-fed day/night) ----------------------------------

    g_lines.clear();
    feed(a, "r8w:clock=780:360:1180\n");  // 13:00, sun 06:00-19:40 -> day
    expect("clock day", g_lines.at(0),
           "r8w:clock-ack={\"ok\":true,\"now\":780,\"sunrise\":360,"
           "\"sunset\":1180,\"night\":false}\n");
    check("clock stored",
          g_clock_synced && g_clock_now == 780 && g_clock_sunrise == 360 &&
              g_clock_sunset == 1180);

    g_lines.clear();
    feed(a, "r8w:clock=1300:360:1180\n");  // 21:40 -> night
    expect("clock night", g_lines.at(0),
           "r8w:clock-ack={\"ok\":true,\"now\":1300,\"sunrise\":360,"
           "\"sunset\":1180,\"night\":true}\n");

    g_lines.clear();
    feed(a, "r8w:clock=300:360:1180\n");  // 05:00, before sunrise -> night
    expect("clock pre-dawn", g_lines.at(0),
           "r8w:clock-ack={\"ok\":true,\"now\":300,\"sunrise\":360,"
           "\"sunset\":1180,\"night\":true}\n");

    g_lines.clear();
    feed(a, "r8w:clock=700:0:1440\n");  // polar day encoding
    expect("clock polar day", g_lines.at(0),
           "r8w:clock-ack={\"ok\":true,\"now\":700,\"sunrise\":0,"
           "\"sunset\":1440,\"night\":false}\n");

    g_lines.clear();
    feed(a, "r8w:clock=700:0:0\n");  // polar night encoding
    expect("clock polar night", g_lines.at(0),
           "r8w:clock-ack={\"ok\":true,\"now\":700,\"sunrise\":0,"
           "\"sunset\":0,\"night\":true}\n");

    g_lines.clear();
    feed(a, "r8w:clock=1500:360:1180\n");  // now past 1439
    expect("clock now out of range", g_lines.at(0),
           "r8w:err={\"error\":\"clock needs now:sunrise:sunset in minutes "
           "since midnight\"}\n");

    g_lines.clear();
    feed(a, "r8w:clock=780:360\n");  // missing field
    expect("clock missing field", g_lines.at(0),
           "r8w:err={\"error\":\"clock needs now:sunrise:sunset in minutes "
           "since midnight\"}\n");

    g_lines.clear();
    feed(a, "r8w:clock=noon:360:1180\n");  // not a number
    expect("clock not numeric", g_lines.at(0),
           "r8w:err={\"error\":\"clock needs now:sunrise:sunset in minutes "
           "since midnight\"}\n");

    g_lines.clear();
    feed(a, "r8w:clock=780:360:1180:9\n");  // trailing junk
    expect("clock trailing junk", g_lines.at(0),
           "r8w:err={\"error\":\"clock needs now:sunrise:sunset in minutes "
           "since midnight\"}\n");

    // ---- screen overrides ---------------------------------------------------

    check("screen id map: greeting", screen_index_from_id("greeting") == 0);
    check("screen id map: face_pairing",
          screen_index_from_id("face_pairing") == 13);
    check("screen id map: bogus", screen_index_from_id("bogus") == -1);
    expect("screen id name", screen_id_from_index(6), "alert_ka");

    const char* kArt =
        "..#....#../.#.#..#.#./........../...#..#.../....##..../..........";
    g_lines.clear();
    feed(a, (std::string("r8w:screen-set=face_connected:00FF80:") + kArt +
             "\n").c_str());
    expect("screen-set", g_lines.at(0),
           "r8w:screen-ack={\"ok\":true,\"id\":\"face_connected\","
           "\"persisted\":true}\n");
    check("screen blob written",
          fake_nvs_storage().count("r8w-monitor/scr-03") == 1);

    {
        char grid[60];
        std::uint8_t rgb[3];
        std::uint8_t flags = 0;
        check("screen_store_load roundtrip",
              screen_store_load(3, grid, rgb, flags) &&
                  memcmp(grid, "..#....#..", 10) == 0 && rgb[0] == 0x00 &&
                  rgb[1] == 0xFF && rgb[2] == 0x80 &&
                  flags == kScreenFlagColor);
    }

    g_lines.clear();
    feed(a, (std::string("r8w:screen-set=alert_ka:-:") + kArt + "\n").c_str());
    expect("screen-set keep color", g_lines.at(0),
           "r8w:screen-ack={\"ok\":true,\"id\":\"alert_ka\","
           "\"persisted\":true}\n");
    {
        char grid[60];
        std::uint8_t rgb[3];
        std::uint8_t flags = 0xFF;
        check("dash color -> no color flag",
              screen_store_load(6, grid, rgb, flags) && flags == 0);
    }

    g_lines.clear();
    feed(a, (std::string("r8w:screen-set=warp_core:00FF80:") + kArt + "\n").c_str());
    expect("screen-set unknown id", g_lines.at(0),
           "r8w:err={\"error\":\"unknown screen\"}\n");

    g_lines.clear();
    feed(a, (std::string("r8w:screen-set=greeting:ZZZZZZ:") + kArt + "\n").c_str());
    expect("screen-set bad color", g_lines.at(0),
           "r8w:err={\"error\":\"color must be RRGGBB hex or -\"}\n");

    g_lines.clear();
    feed(a, "r8w:screen-set=greeting:-:..#....#../too/short\n");
    expect("screen-set bad rows", g_lines.at(0),
           "r8w:err={\"error\":\"rows must be 6 rows of 10 characters "
           "from . # 1-8\"}\n");

    {
        std::string bad_char = kArt;
        bad_char[0] = '9';
        g_lines.clear();
        feed(a, (std::string("r8w:screen-set=greeting:-:") + bad_char + "\n").c_str());
        expect("screen-set bad char", g_lines.at(0),
               "r8w:err={\"error\":\"rows must be 6 rows of 10 characters "
               "from . # 1-8\"}\n");
    }

    // corrupt stored blob is rejected by the load path
    {
        auto& blob = fake_nvs_storage()["r8w-monitor/scr-03"];
        blob[8] ^= 0xFF;
        char grid[60];
        std::uint8_t rgb[3];
        std::uint8_t flags = 0;
        check("corrupt screen blob rejected",
              !screen_store_load(3, grid, rgb, flags));
    }

    g_lines.clear();
    feed(a, "r8w:screen-clear=alert_ka\n");
    expect("screen-clear", g_lines.at(0),
           "r8w:screen-ack={\"ok\":true,\"id\":\"alert_ka\",\"cleared\":true,"
           "\"persisted\":true}\n");
    check("screen blob erased",
          fake_nvs_storage().count("r8w-monitor/scr-06") == 0);

    g_lines.clear();
    feed(a, "r8w:screen-clear=all\n");
    expect("screen-clear all", g_lines.at(0),
           "r8w:screen-ack={\"ok\":true,\"id\":\"all\",\"cleared\":true,"
           "\"persisted\":true}\n");

    g_lines.clear();
    feed(a, "r8w:screen-clear=warp_core\n");
    expect("screen-clear unknown", g_lines.at(0),
           "r8w:err={\"error\":\"unknown screen\"}\n");

    g_lines.clear();
    feed(a, (std::string("r8w:screen-preview=alert_k:FFAA00:") + kArt + "\n").c_str());
    expect("screen-preview", g_lines.at(0),
           "r8w:screen-ack={\"ok\":true,\"id\":\"alert_k\",\"preview\":true}\n");
    check("preview recorded", g_screen_previews == 1);

    g_lines.clear();
    feed(a, "r8w:screen-preview=clear\n");
    expect("screen-preview clear", g_lines.at(0),
           "r8w:screen-ack={\"ok\":true,\"preview\":false}\n");
    check("preview clear recorded", g_screen_preview_clears == 1);

    // ---- live events --------------------------------------------------------

    g_lines.clear();
    feed(a, "r8w:events=on\n");
    expect("events on", g_lines.at(0),
           "r8w:events-ack={\"ok\":true,\"events\":true}\n");
    check("events flag set", g_events_on);

    g_lines.clear();
    feed(a, "r8w:events=maybe\n");
    expect("events bad value", g_lines.at(0),
           "r8w:err={\"error\":\"events must be on or off\"}\n");

    g_lines.clear();
    panel_protocol_handle_line("r8w:events=on", kNoEventsSink);
    expect("events unsupported channel", g_lines.at(0),
           "r8w:err={\"error\":\"events not supported on this channel\"}\n");

    // event emission: two alerts, then all clear
    g_alerts = MonitorAlertFrame{};
    g_alerts.count = 2;
    g_alerts.alerts[0] = {MonitorBand::ka, MonitorDirection::front,
                          MonitorMuteState::none, 1, 7};
    g_alerts.alerts[1] = {MonitorBand::k, MonitorDirection::none,
                          MonitorMuteState::muted, 2, 3};
    g_link = MonitorLinkState::connected;
    g_lines.clear();
    panel_protocol_emit_status_events(kSink);
    check("event line count", g_lines.size() == 2);
    if (g_lines.size() == 2) {
        expect("event link", g_lines.at(0),
               "r8w:evt={\"t\":\"link\",\"link\":\"connected\"}\n");
        expect("event alerts", g_lines.at(1),
               "r8w:evt={\"t\":\"alerts\",\"alerts\":["
               "{\"band\":\"KA\",\"rssi\":7,\"dir\":\"F\",\"mute\":1},"
               "{\"band\":\"K\",\"rssi\":3,\"dir\":\"0\",\"mute\":2}]}\n");
    }
    g_alerts = MonitorAlertFrame{};
    g_link = MonitorLinkState::scanning;
    g_lines.clear();
    panel_protocol_emit_status_events(kSink);
    check("clear event count", g_lines.size() == 2);
    if (g_lines.size() == 2) {
        expect("event link scanning", g_lines.at(0),
               "r8w:evt={\"t\":\"link\",\"link\":\"scanning\"}\n");
        expect("event clear", g_lines.at(1), "r8w:evt={\"t\":\"clear\"}\n");
    }

    g_lines.clear();
    feed(a, "r8w:events=off\n");
    expect("events off", g_lines.at(0),
           "r8w:events-ack={\"ok\":true,\"events\":false}\n");
    check("events flag cleared", !g_events_on);

    // handle_line direct entry (the BLE path)
    g_lines.clear();
    panel_protocol_handle_line("r8w:ping?", kSink);
    check("handle_line direct", g_lines.size() == 1);

    g_lines.clear();
    feed(a, "r8w:road=65:mph\n");
    expect("road set", g_lines.at(0),
           "r8w:road-ack={\"ok\":true,\"limit\":65,\"unit\":\"mph\"}\n");
    g_lines.clear();
    feed(a, "r8w:road=65:mph:US-101\n");
    expect("road set street", g_lines.at(0),
           "r8w:road-ack={\"ok\":true,\"limit\":65,\"unit\":\"mph\","
           "\"street\":\"US-101\"}\n");
    g_lines.clear();
    feed(a, "r8w:road?\n");
    expect("road query", g_lines.at(0),
           "r8w:road={\"limit\":65,\"unit\":\"mph\",\"street\":\"US-101\"}\n");
    g_lines.clear();
    feed(a, "r8w:road=clear\n");
    expect("road clear", g_lines.at(0),
           "r8w:road-ack={\"ok\":true,\"limit\":null}\n");
    g_lines.clear();
    feed(a, "r8w:waze=Police 0.4 mi\n");
    expect("waze set", g_lines.at(0),
           "r8w:waze-ack={\"ok\":true,\"text\":\"Police 0.4 mi\"}\n");
    g_lines.clear();
    feed(a, "r8w:waze=clear\n");
    expect("waze clear", g_lines.at(0),
           "r8w:waze-ack={\"ok\":true,\"text\":null}\n");

    if (g_transcript != nullptr) fclose(g_transcript);
    std::printf(g_failures ? "\n%d FAILURE(S)\n" : "\nALL PASS\n", g_failures);
    return g_failures ? 1 : 0;
}
