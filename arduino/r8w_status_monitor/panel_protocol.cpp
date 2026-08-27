// Configuration-protocol parser and dispatcher — see panel_protocol.h for
// the transport contract. The command handlers moved here verbatim from
// serial_panel.cpp so USB serial and the BLE panel can never drift apart;
// response bytes are unchanged.

#include "panel_protocol.h"

#include "config_store.h"
#include "panel_json.h"
#include "r8w_monitor.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace {

constexpr char kPrefix[] = "r8w:";
constexpr std::size_t kPrefixLen = sizeof(kPrefix) - 1;

// Every response line is assembled here, then handed to the transport in
// one emit() call. Sized for the largest response: "r8w:panel=" plus the
// 4 KB panel-state snapshot plus the newline. One shared buffer is enough
// for every transport: handlers run on the loop task only, one command at
// a time, and every sink consumes the line before returning (the same
// reasoning as monitor_panel_state_json_snapshot's shared buffer).
char response[4096 + 32];

// Formats one complete response line and emits it, or emits nothing at
// all: a line that would not fit is dropped whole so a transport can never
// forward a truncated document.
__attribute__((format(printf, 2, 3))) void emitf(const PanelSink& sink,
                                                 const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const int wrote = vsnprintf(response, sizeof(response), fmt, args);
    va_end(args);
    if (wrote <= 0 || static_cast<std::size_t>(wrote) >= sizeof(response)) {
        return;
    }
    sink.emit(sink.ctx, response, static_cast<std::size_t>(wrote));
}

// Shared parser for screen-set and screen-preview:
//   <id>:<RRGGBB|->:<r0>/<r1>/<r2>/<r3>/<r4>/<r5>
// where each row is exactly 10 characters of the screen grammar. The '-'
// color keeps the screen's computed color (band/state hue).
void handle_screen_art(const char* args, const PanelSink& sink,
                       bool preview) {
    const char* first_colon = strchr(args, ':');
    if (first_colon == nullptr) {
        emitf(sink,
              "r8w:err={\"error\":\"screen command needs "
              "id:color:rows\"}\n");
        return;
    }
    char id[24];
    const size_t id_length = static_cast<size_t>(first_colon - args);
    if (id_length == 0 || id_length >= sizeof(id)) {
        emitf(sink, "r8w:err={\"error\":\"unknown screen\"}\n");
        return;
    }
    memcpy(id, args, id_length);
    id[id_length] = '\0';
    const int index = screen_index_from_id(id);
    if (index < 0) {
        emitf(sink, "r8w:err={\"error\":\"unknown screen\"}\n");
        return;
    }

    const char* second_colon = strchr(first_colon + 1, ':');
    if (second_colon == nullptr) {
        emitf(sink,
              "r8w:err={\"error\":\"screen command needs "
              "id:color:rows\"}\n");
        return;
    }
    uint8_t rgb[3];
    const uint8_t* rgb_ptr = nullptr;
    const size_t color_length =
        static_cast<size_t>(second_colon - (first_colon + 1));
    if (!(color_length == 1 && first_colon[1] == '-')) {
        char color_text[8];
        if (color_length >= sizeof(color_text)) {
            emitf(sink,
                  "r8w:err={\"error\":\"color must be RRGGBB hex or -\"}\n");
            return;
        }
        memcpy(color_text, first_colon + 1, color_length);
        color_text[color_length] = '\0';
        if (!config_store_parse_color(color_text, rgb)) {
            emitf(sink,
                  "r8w:err={\"error\":\"color must be RRGGBB hex or -\"}\n");
            return;
        }
        rgb_ptr = rgb;
    }

    // Rows: 6 x 10 chars joined by '/', 65 chars total.
    const char* rows_text = second_colon + 1;
    char grid[60];
    size_t grid_length = 0;
    for (const char* p = rows_text; *p != '\0'; ++p) {
        if (*p == '/') continue;
        if (grid_length >= sizeof(grid)) {
            grid_length = sizeof(grid) + 1;  // overlong
            break;
        }
        grid[grid_length++] = *p;
    }
    if (grid_length != sizeof(grid)) {
        emitf(sink,
              "r8w:err={\"error\":\"rows must be 6 rows of 10 characters "
              "from . # 1-8\"}\n");
        return;
    }

    if (preview) {
        const char* error = monitor_screen_preview(index, grid, rgb_ptr);
        if (error != nullptr) {
            emitf(sink, "r8w:err={\"error\":\"%s\"}\n", error);
            return;
        }
        emitf(sink,
              "r8w:screen-ack={\"ok\":true,\"id\":\"%s\",\"preview\":true}\n",
              screen_id_from_index(index));
        return;
    }
    bool persisted = false;
    const char* error = monitor_screen_set(index, grid, rgb_ptr, persisted);
    if (error != nullptr) {
        emitf(sink, "r8w:err={\"error\":\"%s\"}\n", error);
        return;
    }
    emitf(sink,
          "r8w:screen-ack={\"ok\":true,\"id\":\"%s\",\"persisted\":%s}\n",
          screen_id_from_index(index), persisted ? "true" : "false");
}

void respond_link(const PanelSink& sink) {
    emitf(sink, "r8w:link={\"mode\":\"%s\",\"link\":\"%s\"}\n",
          monitor_display_mode_name(monitor_display_mode()),
          monitor_link_state_label());
}

void process_command(const char* command, const PanelSink& sink) {
    if (strcmp(command, "ping?") == 0) {
        emitf(sink,
              "r8w:pong={\"proto\":2,\"name\":\"r8w-monitor\","
              "\"build\":\"%s %s\"}\n",
              __DATE__, __TIME__);
        return;
    }
    if (strcmp(command, "info?") == 0) {
        MonitorRuntimeInfo info{};
        monitor_runtime_info(info);
        emitf(sink,
              "r8w:info={\"proto\":2,\"build\":\"%s %s\",\"link\":\"%s\","
              "\"detector\":{\"enrolled\":%s,\"addr\":\"%s\","
              "\"model\":\"%s\",\"fw\":\"%s\",\"sw\":\"%s\"},"
              "\"owner\":{\"enrolled\":%s},"
              "\"repair\":{\"open\":%s,\"remaining_s\":%lu},"
              "\"heap\":%lu,\"uptime_s\":%lu}\n",
              __DATE__, __TIME__, info.link_label,
              info.detector_enrolled ? "true" : "false", info.detector_addr,
              info.detector_model, info.detector_fw, info.detector_sw,
              info.owner_enrolled ? "true" : "false",
              info.phone_window_open ? "true" : "false",
              static_cast<unsigned long>(info.phone_window_remaining_s),
              static_cast<unsigned long>(info.free_heap),
              static_cast<unsigned long>(info.uptime_s));
        return;
    }
    if (strncmp(command, "events=", 7) == 0) {
        const char* value = command + 7;
        bool on = false;
        if (strcmp(value, "on") == 0) {
            on = true;
        } else if (strcmp(value, "off") != 0) {
            emitf(sink, "r8w:err={\"error\":\"events must be on or off\"}\n");
            return;
        }
        if (sink.events_on == nullptr) {
            emitf(sink,
                  "r8w:err={\"error\":\"events not supported on this "
                  "channel\"}\n");
            return;
        }
        *sink.events_on = on;
        emitf(sink, "r8w:events-ack={\"ok\":true,\"events\":%s}\n",
              on ? "true" : "false");
        return;
    }
    if (strcmp(command, "unpair-detector!") == 0) {
        const char* error = monitor_unpair_detector();
        if (error != nullptr) {
            emitf(sink, "r8w:err={\"error\":\"%s\"}\n", error);
            return;
        }
        emitf(sink,
              "r8w:unpair-ack={\"ok\":true,\"enrollment\":\"open\"}\n");
        return;
    }
    if (strcmp(command, "phone-window!") == 0) {
        const unsigned long window_s = monitor_open_phone_window();
        emitf(sink,
              "r8w:phone-window-ack={\"ok\":true,\"open\":true,"
              "\"window_s\":%lu}\n",
              window_s);
        return;
    }
    if (strcmp(command, "panel?") == 0) {
        const char* json = nullptr;
        if (monitor_panel_state_json_snapshot(&json) == 0) {
            emitf(sink,
                  "r8w:err={\"error\":\"panel state overflowed its "
                  "buffer\"}\n");
            return;
        }
        emitf(sink, "r8w:panel=%s\n", json);
        return;
    }
    if (strcmp(command, "link?") == 0) {
        respond_link(sink);
        return;
    }
    if (strcmp(command, "config?") == 0) {
        static char config_json[640];
        if (config_store_json(config_json, sizeof(config_json)) == 0) {
            emitf(sink,
                  "r8w:err={\"error\":\"config overflowed its buffer\"}\n");
            return;
        }
        emitf(sink, "r8w:config=%s\n", config_json);
        return;
    }
    if (strncmp(command, "set=", 4) == 0) {
        const char* body = command + 4;
        const char* separator = strchr(body, '=');
        if (separator == nullptr || separator == body ||
            separator[1] == '\0') {
            emitf(sink, "r8w:err={\"error\":\"set needs key=value\"}\n");
            return;
        }
        char key[32];
        const size_t key_length = static_cast<size_t>(separator - body);
        if (key_length >= sizeof(key)) {
            emitf(sink, "r8w:err={\"error\":\"unknown key\"}\n");
            return;
        }
        memcpy(key, body, key_length);
        key[key_length] = '\0';
        bool persisted = false;
        const char* error = config_store_set(key, separator + 1, persisted);
        if (error != nullptr) {
            emitf(sink, "r8w:err={\"error\":\"%s\"}\n", error);
            return;
        }
        monitor_config_applied();
        // The value is echoed as validated: every accepted value is plain
        // alphanumeric (decimal, hex color, or on/off), so it is JSON-safe.
        emitf(sink,
              "r8w:set-ack={\"ok\":true,\"key\":\"%s\",\"value\":\"%s\","
              "\"persisted\":%s}\n",
              key, separator + 1, persisted ? "true" : "false");
        return;
    }
    if (strncmp(command, "screen-set=", 11) == 0) {
        handle_screen_art(command + 11, sink, false);
        return;
    }
    if (strncmp(command, "screen-preview=", 15) == 0) {
        if (strcmp(command + 15, "clear") == 0) {
            monitor_screen_preview_clear();
            emitf(sink,
                  "r8w:screen-ack={\"ok\":true,\"preview\":false}\n");
            return;
        }
        handle_screen_art(command + 15, sink, true);
        return;
    }
    if (strncmp(command, "screen-clear=", 13) == 0) {
        const char* id = command + 13;
        bool persisted = false;
        if (strcmp(id, "all") == 0) {
            monitor_screen_clear(-1, persisted);
            emitf(sink,
                  "r8w:screen-ack={\"ok\":true,\"id\":\"all\","
                  "\"cleared\":true,\"persisted\":%s}\n",
                  persisted ? "true" : "false");
            return;
        }
        const int index = screen_index_from_id(id);
        if (index < 0) {
            emitf(sink, "r8w:err={\"error\":\"unknown screen\"}\n");
            return;
        }
        monitor_screen_clear(index, persisted);
        emitf(sink,
              "r8w:screen-ack={\"ok\":true,\"id\":\"%s\",\"cleared\":true,"
              "\"persisted\":%s}\n",
              screen_id_from_index(index), persisted ? "true" : "false");
        return;
    }
    if (strncmp(command, "preview=", 8) == 0) {
        const char* args = command + 8;
        if (strcmp(args, "clear") == 0) {
            monitor_external_clear_alerts();
            emitf(sink, "r8w:preview-ack={\"ok\":true,\"cleared\":true}\n");
            return;
        }
        // <band>:<rssi 1-8>:<dir 0|F|R|S> — a fake alert frame through the
        // external seam so the app can demo colors and art on the real
        // panel. Expires in 3 s unless re-sent; any real detector frame
        // overwrites it.
        static const struct {
            const char* name;
            MonitorBand band;
        } kBands[] = {
            {"x", MonitorBand::x},           {"k", MonitorBand::k},
            {"ka", MonitorBand::ka},         {"laser", MonitorBand::laser},
            {"other", MonitorBand::other},
        };
        const char* first_colon = strchr(args, ':');
        const char* second_colon =
            first_colon != nullptr ? strchr(first_colon + 1, ':') : nullptr;
        MonitorAlertFrame frame;
        bool parsed = false;
        if (first_colon != nullptr && second_colon != nullptr &&
            second_colon - first_colon == 2 && second_colon[1] != '\0' &&
            second_colon[2] == '\0') {
            const char rssi = first_colon[1];
            const char direction = second_colon[1];
            for (const auto& entry : kBands) {
                const size_t name_length = strlen(entry.name);
                if (static_cast<size_t>(first_colon - args) != name_length ||
                    strncmp(args, entry.name, name_length) != 0) {
                    continue;
                }
                if (rssi < '1' || rssi > '8') break;
                MonitorAlert& alert = frame.alerts[0];
                alert.band = entry.band;
                alert.strength = static_cast<std::uint8_t>(rssi - '0');
                alert.mute = MonitorMuteState::none;
                alert.identity = 1;
                if (direction == 'F' || direction == 'f') {
                    alert.direction = MonitorDirection::front;
                } else if (direction == 'R' || direction == 'r') {
                    alert.direction = MonitorDirection::rear;
                } else if (direction == 'S' || direction == 's') {
                    alert.direction = MonitorDirection::side;
                } else if (direction == '0') {
                    alert.direction = MonitorDirection::none;
                } else {
                    break;
                }
                frame.count = 1;
                parsed = true;
                break;
            }
        }
        if (!parsed) {
            emitf(sink,
                  "r8w:err={\"error\":\"preview needs "
                  "band:rssi:dir or clear\"}\n");
            return;
        }
        monitor_external_apply_alerts(frame, 3000);
        emitf(sink, "r8w:preview-ack={\"ok\":true}\n");
        return;
    }
    if (strcmp(command, "road?") == 0) {
        MonitorRoadState road{};
        monitor_road_state(road);
        if (road.speed_limit == 0) {
            emitf(sink, "r8w:road={\"limit\":null,\"unit\":\"%s\"}\n",
                  road.mph ? "mph" : "kph");
        } else if (road.street[0] != '\0') {
            emitf(sink, "r8w:road={\"limit\":%u,\"unit\":\"%s\",\"street\":\"%s\"}\n",
                  static_cast<unsigned>(road.speed_limit),
                  road.mph ? "mph" : "kph", road.street);
        } else {
            emitf(sink, "r8w:road={\"limit\":%u,\"unit\":\"%s\"}\n",
                  static_cast<unsigned>(road.speed_limit),
                  road.mph ? "mph" : "kph");
        }
        return;
    }
    if (strncmp(command, "road=", 5) == 0) {
        const char* args = command + 5;
        if (strcmp(args, "clear") == 0) {
            monitor_road_clear();
            emitf(sink, "r8w:road-ack={\"ok\":true,\"limit\":null}\n");
            return;
        }
        unsigned long limit = 0;
        char unit[8] = {0};
        int consumed = 0;
        if (sscanf(args, "%lu:%7[a-zA-Z]%n", &limit, unit, &consumed) < 2 ||
            limit > 120) {
            emitf(sink,
                  "r8w:err={\"error\":\"road needs limit:mph|kph, "
                  "0-120, or clear\"}\n");
            return;
        }
        const char* street = nullptr;
        if (args[consumed] == ':') {
            street = args + consumed + 1;
        } else if (args[consumed] != '\0') {
            emitf(sink,
                  "r8w:err={\"error\":\"road needs limit:mph|kph, "
                  "0-120, or clear\"}\n");
            return;
        }
        bool mph = true;
        if (strcmp(unit, "mph") == 0 || strcmp(unit, "MPH") == 0) {
            mph = true;
        } else if (strcmp(unit, "kph") == 0 || strcmp(unit, "kmh") == 0 ||
                   strcmp(unit, "KPH") == 0) {
            mph = false;
        } else {
            emitf(sink,
                  "r8w:err={\"error\":\"road unit must be mph or kph\"}\n");
            return;
        }
        monitor_road_set(static_cast<std::uint8_t>(limit), mph, street);
        MonitorRoadState road{};
        monitor_road_state(road);
        if (road.street[0] != '\0') {
            emitf(sink,
                  "r8w:road-ack={\"ok\":true,\"limit\":%lu,\"unit\":\"%s\","
                  "\"street\":\"%s\"}\n",
                  limit, mph ? "mph" : "kph", road.street);
        } else {
            emitf(sink,
                  "r8w:road-ack={\"ok\":true,\"limit\":%lu,\"unit\":\"%s\"}\n",
                  limit, mph ? "mph" : "kph");
        }
        return;
    }
    if (strcmp(command, "waze?") == 0) {
        MonitorWazeAlert waze{};
        monitor_waze_state(waze);
        if (waze.text[0] == '\0') {
            emitf(sink, "r8w:waze={\"text\":null}\n");
        } else {
            emitf(sink, "r8w:waze={\"text\":\"%s\"}\n", waze.text);
        }
        return;
    }
    if (strncmp(command, "waze=", 5) == 0) {
        const char* args = command + 5;
        if (strcmp(args, "clear") == 0 || args[0] == '\0') {
            monitor_waze_clear();
            emitf(sink, "r8w:waze-ack={\"ok\":true,\"text\":null}\n");
            return;
        }
        const char* error = monitor_waze_set(args);
        if (error != nullptr) {
            emitf(sink, "r8w:err={\"error\":\"%s\"}\n", error);
            return;
        }
        MonitorWazeAlert waze{};
        monitor_waze_state(waze);
        emitf(sink, "r8w:waze-ack={\"ok\":true,\"text\":\"%s\"}\n", waze.text);
        return;
    }
    if (strncmp(command, "clock=", 6) == 0) {
        // <now>:<sunrise>:<sunset>, minutes since local midnight. now is
        // 0-1439; sunrise/sunset run to 1440 so 0:1440 can say "day all
        // day" and equal values "night all day" (the polar edges). The
        // phone relays this after every unit power-on; the monitor
        // free-runs from it and flips brightness at the sun times alone.
        unsigned long now_min = 0, sunrise = 0, sunset = 0;
        int consumed = 0;
        if (sscanf(command + 6, "%lu:%lu:%lu%n", &now_min, &sunrise, &sunset,
                   &consumed) != 3 ||
            command[6 + consumed] != '\0' || now_min > 1439 ||
            sunrise > 1440 || sunset > 1440) {
            emitf(sink,
                  "r8w:err={\"error\":\"clock needs now:sunrise:sunset in "
                  "minutes since midnight\"}\n");
            return;
        }
        monitor_clock_sync(static_cast<std::uint16_t>(now_min),
                           static_cast<std::uint16_t>(sunrise),
                           static_cast<std::uint16_t>(sunset));
        MonitorClockState clock;
        monitor_clock_state(clock);
        emitf(sink,
              "r8w:clock-ack={\"ok\":true,\"now\":%u,\"sunrise\":%u,"
              "\"sunset\":%u,\"night\":%s}\n",
              static_cast<unsigned>(clock.minute),
              static_cast<unsigned>(clock.sunrise),
              static_cast<unsigned>(clock.sunset),
              clock.night ? "true" : "false");
        return;
    }
    if (strncmp(command, "mode=", 5) == 0) {
        const char* value = command + 5;
        MonitorDisplayMode mode;
        if (strcmp(value, "normal") == 0) {
            mode = MonitorDisplayMode::normal;
        } else if (strcmp(value, "silent") == 0) {
            mode = MonitorDisplayMode::silent;
        } else {
            emitf(sink,
                  "r8w:err={\"error\":\"mode must be normal or "
                  "silent\"}\n");
            return;
        }
        const bool persisted = monitor_set_display_mode(mode);
        emitf(sink,
              "r8w:mode-ack={\"ok\":true,\"mode\":\"%s\",\"persisted\":%s}\n",
              monitor_display_mode_name(mode), persisted ? "true" : "false");
        return;
    }
    emitf(sink, "r8w:err={\"error\":\"unknown command\"}\n");
}

}  // namespace

void panel_protocol_emit_status_events(const PanelSink& sink) {
    MonitorLinkState link = MonitorLinkState::scanning;
    MonitorAlertFrame alerts;
    monitor_status_snapshot(link, alerts);
    const char* link_name = "scanning";
    switch (link) {
        case MonitorLinkState::scanning: link_name = "scanning"; break;
        case MonitorLinkState::connecting: link_name = "connecting"; break;
        case MonitorLinkState::connected: link_name = "connected"; break;
        case MonitorLinkState::backoff: link_name = "backoff"; break;
    }
    emitf(sink, "r8w:evt={\"t\":\"link\",\"link\":\"%s\"}\n", link_name);
    if (alerts.count == 0) {
        emitf(sink, "r8w:evt={\"t\":\"clear\"}\n");
        return;
    }
    char body[320];
    std::size_t len = 0;
    bool ok = json_appendf(body, sizeof(body), len,
                           "{\"t\":\"alerts\",\"alerts\":[");
    for (std::uint8_t i = 0; ok && i < alerts.count; ++i) {
        const MonitorAlert& alert = alerts.alerts[i];
        const char* band = "OTHER";
        switch (alert.band) {
            case MonitorBand::x: band = "X"; break;
            case MonitorBand::k: band = "K"; break;
            case MonitorBand::ka: band = "KA"; break;
            case MonitorBand::laser: band = "LASER"; break;
            case MonitorBand::other: band = "OTHER"; break;
        }
        const char* direction = "0";
        switch (alert.direction) {
            case MonitorDirection::front: direction = "F"; break;
            case MonitorDirection::rear: direction = "R"; break;
            case MonitorDirection::side: direction = "S"; break;
            case MonitorDirection::none: direction = "0"; break;
        }
        int mute = 1;
        if (alert.mute == MonitorMuteState::muted) mute = 2;
        if (alert.mute == MonitorMuteState::lockout) mute = 3;
        ok = json_appendf(body, sizeof(body), len,
                          "%s{\"band\":\"%s\",\"rssi\":%u,\"dir\":\"%s\","
                          "\"mute\":%d}",
                          i == 0 ? "" : ",", band,
                          static_cast<unsigned>(alert.strength), direction,
                          mute);
    }
    ok = ok && json_appendf(body, sizeof(body), len, "]}");
    if (!ok) return;  // never emit a truncated event
    emitf(sink, "r8w:evt=%s\n", body);
}

void panel_protocol_handle_line(const char* line, const PanelSink& sink) {
    if (strncmp(line, kPrefix, kPrefixLen) != 0) {
        return;
    }
    process_command(line + kPrefixLen, sink);
}

void panel_protocol_feed(PanelLineAssembler& assembler, const char* data,
                         std::size_t size, const PanelSink& sink) {
    for (std::size_t i = 0; i < size; ++i) {
        const char c = data[i];
        if (c == '\r') continue;
        if (c == '\n') {
            assembler.buf[assembler.len] = '\0';
            const bool dropped = assembler.overflow;
            assembler.len = 0;
            assembler.overflow = false;
            if (dropped) continue;
            panel_protocol_handle_line(assembler.buf, sink);
            continue;
        }
        if (assembler.len + 1 >= sizeof(assembler.buf)) {
            assembler.overflow = true;
            continue;
        }
        assembler.buf[assembler.len++] = c;
    }
}
