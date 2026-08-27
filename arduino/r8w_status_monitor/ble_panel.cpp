// BLE transport for the configuration protocol — see ble_panel.h for the
// GATT layout and threading contract. The server role coexists with the
// monitor's central role on the one NimBLE host; advertising runs
// alongside scanning and both connections fit CONFIG_BT_NIMBLE_MAX_CONNECTIONS.

#include "ble_panel.h"

// Compile the BLE channel out entirely (stubs below keep the monitor's
// calls valid).
#ifndef SANDBOX_BLE_PANEL
#define SANDBOX_BLE_PANEL 1
#endif

#if SANDBOX_BLE_PANEL

#include "panel_protocol.h"
#include "r8w_monitor.h"

#include <Arduino.h>
#include <NimBLEDevice.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

// Hold BOOT (GPIO 0 on the Waveshare ESP32-S3) this long to open the phone
// re-pairing window. -1 disables the button. (The legacy WiFi panel used
// the same pin for its AP-reopen button; the two are not built together
// in practice.)
#ifndef SANDBOX_PHONE_WINDOW_BUTTON_PIN
#define SANDBOX_PHONE_WINDOW_BUTTON_PIN 0
#endif
#ifndef SANDBOX_PHONE_WINDOW_HOLD_MS
#define SANDBOX_PHONE_WINDOW_HOLD_MS 3000
#endif

namespace {

constexpr const char* kServiceUuid = "c0de0001-8f7a-4a2b-b1c9-2a58e1f0d8c3";
constexpr const char* kCmdRxUuid = "c0de0002-8f7a-4a2b-b1c9-2a58e1f0d8c3";
constexpr const char* kCmdTxUuid = "c0de0003-8f7a-4a2b-b1c9-2a58e1f0d8c3";
constexpr const char* kEvtUuid = "c0de0004-8f7a-4a2b-b1c9-2a58e1f0d8c3";

// Advertised name (scan response; the 128-bit service UUID fills the ADV
// payload). The app scans by service UUID and shows this name.
constexpr const char* kAdvertisedName = "R8W Monitor";

// Manufacturer data rides next to the service UUID (flags 3 + UUID 18 +
// this 7 = 28 of 31 bytes): test company id 0xFFFF, 'R''8', one flags
// byte with bit0 = clock synced. The companion app reads it passively —
// a unit that just powered on advertises bit0 clear, which is the app's
// cue to connect and relay the time; once synced the bit saves the app a
// pointless connect on every later sighting.
constexpr std::uint8_t kMfgFlagClockSynced = 0x01;

std::vector<uint8_t> manufacturer_data(bool clock_synced) {
    return {0xFF, 0xFF, 'R', '8',
            static_cast<uint8_t>(clock_synced ? kMfgFlagClockSynced : 0)};
}

// 250-500 ms in 0.625 ms units: fast enough that the app's scan finds the
// unit in about a second, slow enough not to starve the detector link.
constexpr uint16_t kAdvMinInterval = 400;
constexpr uint16_t kAdvMaxInterval = 800;

NimBLEServer* server = nullptr;
NimBLECharacteristic* cmd_tx = nullptr;
NimBLECharacteristic* evt_tx = nullptr;

// ---------------------------------------------------------- host -> loop
// Inbound bytes cross from the NimBLE host task (onWrite) to the loop task
// through a byte ring, NOT a latest-wins mailbox: commands must never be
// dropped silently mid-stream, and a chunked line must never tear. When a
// write cannot fit whole, it is dropped whole and the flag below makes the
// loop task discard the (now gapped) partial line and answer with one err.
constexpr size_t kRxRingSize = 2048;
char rx_ring[kRxRingSize];
size_t rx_head = 0;  // write position (host task, under rx_mux)
size_t rx_tail = 0;  // read position (loop task, under rx_mux)
portMUX_TYPE rx_mux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<bool> rx_overflowed{false};

void rx_push(const uint8_t* data, size_t len) {
    portENTER_CRITICAL(&rx_mux);
    const size_t used = (rx_head + kRxRingSize - rx_tail) % kRxRingSize;
    const size_t free_bytes = kRxRingSize - 1 - used;
    if (len > free_bytes) {
        portEXIT_CRITICAL(&rx_mux);
        rx_overflowed.store(true);
        return;
    }
    for (size_t i = 0; i < len; ++i) {
        rx_ring[rx_head] = static_cast<char>(data[i]);
        rx_head = (rx_head + 1) % kRxRingSize;
    }
    portEXIT_CRITICAL(&rx_mux);
}

size_t rx_pop(char* out, size_t cap) {
    portENTER_CRITICAL(&rx_mux);
    size_t n = 0;
    while (n < cap && rx_tail != rx_head) {
        out[n++] = rx_ring[rx_tail];
        rx_tail = (rx_tail + 1) % kRxRingSize;
    }
    portEXIT_CRITICAL(&rx_mux);
    return n;
}

// ------------------------------------------------------------ loop -> phone
// Everything below the ring runs on the loop task only.
PanelLineAssembler assembler;

std::atomic<bool> cmd_subscribed{false};
std::atomic<bool> evt_subscribed{false};
std::atomic<uint16_t> phone_conn{BLE_HS_CONN_HANDLE_NONE};
// Set by the loop task once monitor_validate_phone accepts the peer; every
// response and event is gated on it, and the RX ring is not drained until
// it flips, so a stranger who somehow encrypts can neither command nor
// listen while their verdict is pending.
std::atomic<bool> phone_authorized{false};

// Authentication results cross from the host task in a one-slot mailbox.
struct AuthCandidate {
    uint8_t addr_val[6];
    uint8_t addr_type;
    bool bonded;
    uint16_t conn_handle;
};
AuthCandidate auth_candidate = {};
std::atomic<bool> auth_pending{false};
portMUX_TYPE auth_mux = portMUX_INITIALIZER_UNLOCKED;

// BOOT-hold detection: the ISR only records edges; the loop task evaluates
// them, so a hold completed inside the ~30 s blocking detector connect is
// honored late rather than lost.
volatile uint32_t button_press_ms = 0;
volatile uint32_t button_release_ms = 0;
volatile bool button_down = false;

#if SANDBOX_PHONE_WINDOW_BUTTON_PIN >= 0
void IRAM_ATTR button_isr() {
    if (digitalRead(SANDBOX_PHONE_WINDOW_BUTTON_PIN) == LOW) {
        button_down = true;
        button_press_ms = millis();
    } else {
        button_down = false;
        button_release_ms = millis();
    }
}
#endif

// Responses chunk at the negotiated MTU minus the 3-byte ATT notify
// header; the phone reassembles on the newline. A full notify buffer gets
// a brief bounded retry — better a late response than a torn one — and a
// mid-line unsubscribe abandons the rest of the line (the phone that
// unsubscribed is not listening for its tail).
void ble_emit(void* /*ctx*/, const char* line, std::size_t len) {
    if (!phone_authorized.load()) return;
    if (!cmd_subscribed.load() || cmd_tx == nullptr) return;
    const uint16_t conn = phone_conn.load();
    if (conn == BLE_HS_CONN_HANDLE_NONE || server == nullptr) return;
    uint16_t mtu = server->getPeerMTU(conn);
    if (mtu < 23) mtu = 23;
    const size_t chunk_max = static_cast<size_t>(mtu) - 3;
    size_t offset = 0;
    while (offset < len) {
        const size_t n =
            len - offset < chunk_max ? len - offset : chunk_max;
        const uint32_t deadline = millis() + 250;
        while (!cmd_tx->notify(
            reinterpret_cast<const uint8_t*>(line) + offset, n, conn)) {
            if (millis() >= deadline || !cmd_subscribed.load()) {
                // Giving up mid-line would glue our tail to the next
                // response in the phone's reassembler. Send a bare newline
                // so it closes the fragment and discards it as garbage.
                if (offset > 0) {
                    const uint8_t terminator = '\n';
                    cmd_tx->notify(&terminator, 1, conn);
                }
                return;
            }
            delay(2);
        }
        offset += n;
    }
}

bool events_on = false;
constexpr PanelSink kBleSink{ble_emit, nullptr, &events_on};

// Events ride their own characteristic so a chunked command response can
// never interleave with an event line. Same gating as responses, plus the
// EVT subscription.
// Set false when any chunk of an event line is dropped; the pump keeps its
// pending flag so the next pass re-sends the current state. Without this a
// single dropped notification strands the dashboard on a stale alert.
bool evt_emit_ok = true;

void evt_emit(void* /*ctx*/, const char* line, std::size_t len) {
    if (!phone_authorized.load() || !evt_subscribed.load() ||
        evt_tx == nullptr) {
        evt_emit_ok = false;
        return;
    }
    const uint16_t conn = phone_conn.load();
    if (conn == BLE_HS_CONN_HANDLE_NONE || server == nullptr) {
        evt_emit_ok = false;
        return;
    }
    uint16_t mtu = server->getPeerMTU(conn);
    if (mtu < 23) mtu = 23;
    const size_t chunk_max = static_cast<size_t>(mtu) - 3;
    size_t offset = 0;
    while (offset < len) {
        const size_t n = len - offset < chunk_max ? len - offset : chunk_max;
        if (!evt_tx->notify(reinterpret_cast<const uint8_t*>(line) + offset,
                            n, conn)) {
            evt_emit_ok = false;
            if (offset > 0) {
                const uint8_t terminator = '\n';
                evt_tx->notify(&terminator, 1, conn);
            }
            return;  // the pump keeps `pending` and re-emits
        }
        offset += n;
    }
}

constexpr PanelSink kEvtSink{evt_emit, nullptr, nullptr};

// --------------------------------------------------------------- callbacks
// A central that connects but never authorizes (never pairs, or pairs and
// is refused) would otherwise hold the single phone slot forever, keeping
// the unit off the air for its owner.
constexpr uint32_t kAuthorizeDeadlineMs = 20000;
std::atomic<uint32_t> connected_since_ms{0};

class PanelServerHandler final : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer* /*srv*/, NimBLEConnInfo& info) override {
        phone_conn.store(info.getConnHandle());
        connected_since_ms.store(millis());
        Serial.printf("BLE panel: central connected (%s)\n",
                      info.getAddress().toString().c_str());
    }
    void onDisconnect(NimBLEServer* /*srv*/, NimBLEConnInfo& info,
                      int reason) override {
        if (phone_conn.load() == info.getConnHandle()) {
            phone_conn.store(BLE_HS_CONN_HANDLE_NONE);
            phone_authorized.store(false);
            cmd_subscribed.store(false);
            evt_subscribed.store(false);
        }
        Serial.printf("BLE panel: central disconnected (reason %d)\n",
                      reason);
        // The loop task restarts advertising if policy still wants it.
    }
    void onAuthenticationComplete(NimBLEConnInfo& info) override {
        // Host task: post the IRK-resolved identity; the loop task decides
        // owner/adopt/reject (it owns the NVS identities and the guard).
        const NimBLEAddress identity = info.getIdAddress();
        portENTER_CRITICAL(&auth_mux);
        memcpy(auth_candidate.addr_val, identity.getVal(), 6);
        auth_candidate.addr_type = identity.getType();
        auth_candidate.bonded = info.isBonded() && info.isEncrypted();
        auth_candidate.conn_handle = info.getConnHandle();
        portEXIT_CRITICAL(&auth_mux);
        auth_pending.store(true);
    }
};

class CmdRxHandler final : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic* c, NimBLEConnInfo& /*info*/) override {
        // Host task: copy into the ring and get out; the loop task parses.
        NimBLEAttValue value = c->getValue();
        rx_push(value.data(), value.size());
    }
};

class CmdTxHandler final : public NimBLECharacteristicCallbacks {
    void onSubscribe(NimBLECharacteristic* /*c*/, NimBLEConnInfo& info,
                     uint16_t subValue) override {
        cmd_subscribed.store((subValue & 0x0001) != 0);
        phone_conn.store(info.getConnHandle());
    }
};

class EvtHandler final : public NimBLECharacteristicCallbacks {
    void onSubscribe(NimBLECharacteristic* /*c*/, NimBLEConnInfo& info,
                     uint16_t subValue) override {
        evt_subscribed.store((subValue & 0x0001) != 0);
        phone_conn.store(info.getConnHandle());
    }
};

PanelServerHandler server_handler;
CmdRxHandler cmd_rx_handler;
CmdTxHandler cmd_tx_handler;
EvtHandler evt_handler;

}  // namespace

// Advertising is policy-driven, not always-on (user rule): an owned unit
// advertises for its owner whenever no phone is connected; a never-claimed
// unit advertises only while the power-on claim window or the explicit
// re-pairing window is open, then goes quiet until a power-cycle or a
// BOOT hold.
bool advertising_desired() {
    if (phone_conn.load() != BLE_HS_CONN_HANDLE_NONE) return false;
    return monitor_owner_enrolled() || monitor_phone_bonding_window_open();
}

void ble_panel_setup() {
    server = NimBLEDevice::createServer();
    if (server == nullptr) {
        Serial.println("BLE panel: createServer failed; channel disabled");
        return;
    }
    server->setCallbacks(&server_handler, false);
    server->advertiseOnDisconnect(false);  // the loop applies the policy

    NimBLEService* service = server->createService(kServiceUuid);
    // WRITE_ENC forces pairing on the first command a phone sends; the
    // bond-store guard then decides whether that pairing may bond, and
    // monitor_validate_phone decides whether the link may stay.
    NimBLECharacteristic* cmd_rx = service->createCharacteristic(
        kCmdRxUuid, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR |
                        NIMBLE_PROPERTY::WRITE_ENC);
    cmd_rx->setCallbacks(&cmd_rx_handler);
    cmd_tx = service->createCharacteristic(kCmdTxUuid,
                                           NIMBLE_PROPERTY::NOTIFY);
    cmd_tx->setCallbacks(&cmd_tx_handler);
    evt_tx = service->createCharacteristic(kEvtUuid,
                                           NIMBLE_PROPERTY::NOTIFY);
    evt_tx->setCallbacks(&evt_handler);
    // NimBLE 2.x registers services in server->start(), which resets the
    // GATT table. That reset is only legal while no scan/adv/connect is
    // active — ble_svc_gap_init asserts otherwise. Start GATT here, before
    // the monitor's first scan cycle, so later advertising starts reuse the
    // already-started server instead of resetting under a live scan.
    if (!server->start()) {
        Serial.println("BLE panel: GATT start failed; channel disabled");
        server = nullptr;
        return;
    }

    NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
    adv->addServiceUUID(kServiceUuid);
    adv->setName(kAdvertisedName);
    adv->setManufacturerData(manufacturer_data(false));
    adv->enableScanResponse(true);
    adv->setMinInterval(kAdvMinInterval);
    adv->setMaxInterval(kAdvMaxInterval);

#if SANDBOX_PHONE_WINDOW_BUTTON_PIN >= 0
    pinMode(SANDBOX_PHONE_WINDOW_BUTTON_PIN, INPUT_PULLUP);
    attachInterrupt(digitalPinToInterrupt(SANDBOX_PHONE_WINDOW_BUTTON_PIN),
                    button_isr, CHANGE);
#endif
    const bool want_adv = advertising_desired();
    if (want_adv && !adv->start()) {
        Serial.println("BLE panel: advertising start failed");
    }
    Serial.printf("BLE panel: service up; advertising as \"%s\" %s\n",
                  kAdvertisedName,
                  want_adv ? "(claim window open)" : "(waiting for a window)");
}

void ble_panel_loop() {
    if (server == nullptr) return;

    // BOOT hold opens the re-pairing window. Evaluated from edge
    // timestamps so a hold that completed while the loop was blocked in a
    // detector connect still fires, once per press.
#if SANDBOX_PHONE_WINDOW_BUTTON_PIN >= 0
    {
        static uint32_t handled_press_ms = 0;
        const uint32_t press = button_press_ms;
        if (press != 0 && press != handled_press_ms) {
            const bool held_now =
                button_down &&
                millis() - press >= SANDBOX_PHONE_WINDOW_HOLD_MS;
            const bool held_past =
                !button_down &&
                button_release_ms - press >= SANDBOX_PHONE_WINDOW_HOLD_MS;
            if (held_now || held_past) {
                handled_press_ms = press;
                monitor_open_phone_window();
                const uint16_t conn = phone_conn.load();
                if (conn != BLE_HS_CONN_HANDLE_NONE) {
                    server->disconnect(conn);
                }
            }
        }
    }
#endif

    // Authentication verdicts before anything else: a freshly encrypted
    // peer must be validated (or dropped) before its queued commands run.
    if (auth_pending.exchange(false)) {
        AuthCandidate candidate;
        portENTER_CRITICAL(&auth_mux);
        candidate = auth_candidate;
        portEXIT_CRITICAL(&auth_mux);
        // The verdict describes one connection; if that peer already went
        // away, authorizing (or disconnecting) would land on whoever holds
        // the slot now.
        if (candidate.conn_handle != phone_conn.load()) {
            Serial.println("BLE panel: stale auth verdict ignored");
            return;
        }
        const MonitorPhoneVerdict verdict = monitor_validate_phone(
            candidate.addr_val, candidate.addr_type, candidate.bonded);
        if (verdict == MonitorPhoneVerdict::rejected) {
            phone_authorized.store(false);
            server->disconnect(candidate.conn_handle);
            // Drop anything they managed to queue.
            char sink_hole[64];
            while (rx_pop(sink_hole, sizeof(sink_hole)) > 0) {
            }
            assembler.len = 0;
            assembler.overflow = false;
        } else {
            phone_authorized.store(true);
        }
    }

    // Apply the advertising policy every pass, comparing against what the
    // controller is actually doing: a connect+disconnect that both happen
    // inside one blocked loop pass would desync a cached flag and could
    // leave the unit invisible forever.
    {
        NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
        const bool want = advertising_desired();
        const bool is_on = adv->isAdvertising();
        if (want && !is_on) {
            // Refresh the clock-synced bit on every start: a sync happens
            // over a connection, and advertising only resumes after that
            // connection drops, so start time is exactly when the bit can
            // have changed.
            MonitorClockState clock;
            monitor_clock_state(clock);
            adv->setManufacturerData(manufacturer_data(clock.synced));
            if (adv->start()) Serial.println("BLE panel: advertising started");
        } else if (!want && is_on) {
            adv->stop();
            Serial.println("BLE panel: advertising stopped");
        }
    }

    // Evict a central that never became authorized.
    {
        const uint16_t conn = phone_conn.load();
        if (conn != BLE_HS_CONN_HANDLE_NONE && !phone_authorized.load()) {
            const uint32_t since = connected_since_ms.load();
            if (since != 0 && millis() - since >= kAuthorizeDeadlineMs) {
                Serial.println(
                    "BLE panel: dropping central that never authorized");
                connected_since_ms.store(0);
                server->disconnect(conn);
            }
        }
    }

    if (rx_overflowed.exchange(false)) {
        // A write was dropped whole, so the partial line in the assembler
        // has a gap: poison it (overflow discards through the next '\n')
        // and tell the phone once.
        assembler.len = 0;
        assembler.overflow = true;
        constexpr char kErr[] = "r8w:err={\"error\":\"input overflow\"}\n";
        ble_emit(nullptr, kErr, sizeof(kErr) - 1);
    }
    // Commands wait until the link is validated; an unauthorized peer's
    // bytes sit in the ring and die with the connection.
    if (phone_conn.load() == BLE_HS_CONN_HANDLE_NONE) events_on = false;
    if (!phone_authorized.load()) return;
    char chunk[128];
    size_t n;
    while ((n = rx_pop(chunk, sizeof(chunk))) > 0) {
        panel_protocol_feed(assembler, chunk, n, kBleSink);
    }
    // Live-event pump: coalesced to one emission per 100 ms, latest-wins.
    if (events_on && evt_subscribed.load()) {
        static uint32_t last_revision = 0;
        static uint32_t last_emit_ms = 0;
        static bool pending = false;
        const uint32_t revision = monitor_status_revision();
        if (revision != last_revision) {
            last_revision = revision;
            pending = true;
        }
        const uint32_t now = millis();
        if (pending && now - last_emit_ms >= 100) {
            evt_emit_ok = true;
            panel_protocol_emit_status_events(kEvtSink);
            pending = !evt_emit_ok;  // dropped: re-send next pass
            last_emit_ms = now;
        }
    }
}

bool ble_panel_phone_connected() { return phone_authorized.load(); }

#else  // !SANDBOX_BLE_PANEL

void ble_panel_setup() {}
void ble_panel_loop() {}
bool ble_panel_phone_connected() { return false; }

#endif
