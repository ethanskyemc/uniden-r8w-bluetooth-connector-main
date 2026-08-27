#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace escort_protocol {

constexpr std::uint8_t kFrameMarker = 0xF5;
constexpr std::size_t kMaxFrameBodySize = 255;
constexpr std::size_t kMaxFramePayloadSize = kMaxFrameBodySize - 1;
constexpr std::size_t kMaxEncodedFrameSize = kMaxFrameBodySize + 2;
constexpr std::size_t kUnlockPayloadSize = 10;

namespace opcode {
constexpr std::uint8_t normal_alert = 0x82;
constexpr std::uint8_t model_request = 0x91;
constexpr std::uint8_t status_request = 0x94;
constexpr std::uint8_t model_response = 0x95;
constexpr std::uint8_t status_response = 0x99;
constexpr std::uint8_t detector_challenge = 0xA1;
constexpr std::uint8_t detector_response_to_phone = 0xA2;
constexpr std::uint8_t phone_challenge = 0xA3;
constexpr std::uint8_t detector_unlock_status = 0xA3;
constexpr std::uint8_t phone_response_to_detector = 0xA4;
constexpr std::uint8_t phone_unlock_status = 0xA5;
constexpr std::uint8_t directional_alert = 0xA9;
constexpr std::uint8_t unsupported_request = 0xF0;
}  // namespace opcode

struct Frame {
    std::uint8_t opcode{0};
    std::array<std::uint8_t, kMaxFramePayloadSize> payload{};
    std::size_t payload_size{0};
};

struct EncodedFrame {
    std::array<std::uint8_t, kMaxEncodedFrameSize> bytes{};
    std::size_t size{0};
};

// Declared length remains authoritative. If an embedded marker begins a
// complete replacement frame before the outer frame can finish, the parser
// deliberately resynchronizes to that replacement.
class StreamParser {
  public:
    bool push(std::uint8_t byte, Frame& completed) noexcept;
    void reset() noexcept;

    std::uint32_t malformed_frame_count() const noexcept {
        return malformed_frame_count_;
    }

  private:
    enum class State : std::uint8_t {
        seeking_marker,
        reading_length,
        reading_body,
    };

    State state_{State::seeking_marker};
    std::array<std::uint8_t, kMaxFrameBodySize> body_{};
    std::size_t declared_body_size_{0};
    std::size_t received_body_size_{0};
    State candidate_state_{State::seeking_marker};
    std::size_t candidate_marker_index_{0};
    std::size_t candidate_declared_body_size_{0};
    std::size_t candidate_received_body_size_{0};
    std::uint32_t malformed_frame_count_{0};
};

bool make_frame(std::uint8_t opcode,
                const std::uint8_t* payload,
                std::size_t payload_size,
                EncodedFrame& frame) noexcept;

enum class Band : std::uint8_t {
    x = 0,
    ku = 1,
    k = 2,
    sws = 3,
    ka = 4,
    pop = 5,
    laser = 6,
    strelka = 7,
    multa_radar_cd = 8,
    multa_radar_ct = 9,
    gatso = 10,
    vg2 = 11,
    robot = 12,
    unknown = 0xFF,
};

enum class Direction : std::uint8_t {
    none = 0,
    front = 1,
    rear = 2,
    side_front_to_rear = 3,
    side_rear_to_front = 4,
    both_sides = 5,
    all = 6,
    unsupported = 7,
};

struct Alert {
    Band band{Band::unknown};
    std::uint8_t raw_band{0};
    std::uint16_t frequency_mhz{0};
    std::uint8_t laser_type{0};
    std::uint8_t front_strength{0};
    std::uint8_t rear_strength{0};
    Direction direction{Direction::none};
    bool directional{false};
    bool locked_out{false};
};

struct AlertSnapshotResult {
    bool valid{false};
    bool clear{false};
    bool truncated{false};
    std::size_t record_count{0};
    std::size_t written_count{0};
};

AlertSnapshotResult parse_alert_snapshot(const Frame& frame,
                                         Alert* alerts,
                                         std::size_t alert_capacity) noexcept;

// Drive Smarter replaces the active entry for a repeated alert of the same
// band. Strength, frequency drift, direction, lockout, and mute do not make a
// repeated K-band refresh a new alert identity.
bool same_alert_identity(const Alert& left, const Alert& right) noexcept;

// The retained per-band store and the Ka attention renderer have different
// identity needs. Ka frequency distinguishes a replacement signal for the
// one-shot attention effect; other bands remain stable across refreshes.
std::uint32_t display_alert_identity(const Alert& alert) noexcept;

constexpr std::size_t kAlertStoreCapacity = 4;

class AlertStore {
  public:
    void clear() noexcept;
    bool merge(const Alert* alerts, std::size_t count,
               std::uint32_t now_ms) noexcept;
    bool expire(std::uint32_t now_ms, std::uint32_t expiry_ms) noexcept;

    const Alert& at(std::size_t index) const noexcept {
        return alerts_[index];
    }

    std::size_t size() const noexcept {
        return size_;
    }

  private:
    std::array<Alert, kAlertStoreCapacity> alerts_{};
    std::uint32_t last_update_ms_{0};
    std::size_t size_{0};
};

struct DetectorStatus {
    std::uint8_t raw{0};
    bool communicating{false};
    bool powered{false};
    bool globally_muted{false};
};

bool parse_detector_status(const Frame& frame,
                           DetectorStatus& status) noexcept;

enum class Brand : std::uint8_t {
    escort = 0,
    beltronics = 1,
    cincinnati_microwave = 2,
    cobra = 3,
    unknown = 0xFF,
};

constexpr std::size_t kMaxModelNameSize = kMaxFramePayloadSize - 1;

struct ModelInfo {
    Brand brand{Brand::unknown};
    std::uint8_t raw_brand{0};
    std::array<char, kMaxModelNameSize + 1> model{};
    std::size_t model_size{0};
};

bool parse_model_info(const Frame& frame, ModelInfo& model) noexcept;
bool valid_model_identity(const ModelInfo& model) noexcept;

struct UnlockWords {
    std::uint32_t first{0};
    std::uint32_t second{0};
};

enum class BleUnlockKey : std::uint8_t {
    smartphone,
    smartcord,
};

UnlockWords encipher_ble_unlock(UnlockWords words,
                                BleUnlockKey key) noexcept;

std::array<std::uint8_t, kUnlockPayloadSize>
pack_unlock_words(UnlockWords words) noexcept;

bool unpack_unlock_words(const std::uint8_t* payload,
                         std::size_t payload_size,
                         UnlockWords& words) noexcept;

struct PhoneChallenge {
    UnlockWords saved_words{};
    std::array<std::uint8_t, kUnlockPayloadSize> payload{};
    EncodedFrame frame{};
};

PhoneChallenge make_ble_phone_challenge(
    std::uint64_t uuid_least_significant_bits,
    std::uint64_t uuid_most_significant_bits) noexcept;

std::array<std::uint8_t, kUnlockPayloadSize>
expected_ble_detector_response(UnlockWords saved_phone_words) noexcept;

bool verify_ble_detector_response(const std::uint8_t* response,
                                  std::size_t response_size,
                                  UnlockWords saved_phone_words) noexcept;

bool make_ble_detector_challenge_response(
    const std::uint8_t* challenge,
    std::size_t challenge_size,
    EncodedFrame& response_frame) noexcept;

bool make_ble_unlock_status(std::uint8_t status,
                            EncodedFrame& status_frame) noexcept;

}  // namespace escort_protocol
