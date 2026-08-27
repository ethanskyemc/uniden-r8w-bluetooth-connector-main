#include "escort_protocol.hpp"

#include <algorithm>

namespace escort_protocol {
namespace {

constexpr std::uint32_t kUnlockDelta = 0xF160A3D8U;
constexpr std::size_t kUnlockRounds = 35;

constexpr std::array<std::uint32_t, 4> kBleSmartphoneKeys{
    0xEFC62E92U,
    0xFB676A4BU,
    0xE29946BDU,
    0xF9AF55CBU,
};

constexpr std::array<std::uint32_t, 4> kBleSmartcordKeys{
    0xB67423ABU,
    0x7B7F599EU,
    0x831E63EBU,
    0x535C1285U,
};

Band decode_band(std::uint8_t raw_band) noexcept {
    if (raw_band <= static_cast<std::uint8_t>(Band::robot)) {
        return static_cast<Band>(raw_band);
    }
    return Band::unknown;
}

Direction decode_direction(std::uint8_t raw_direction) noexcept {
    return static_cast<Direction>(raw_direction & 0x07U);
}

Brand decode_brand(std::uint8_t raw_brand) noexcept {
    if (raw_brand <= static_cast<std::uint8_t>(Brand::cobra)) {
        return static_cast<Brand>(raw_brand);
    }
    return Brand::unknown;
}

std::uint32_t mix(std::uint32_t value) noexcept {
    return (((value << 4U) ^ (value >> 5U)) + value);
}

const std::array<std::uint32_t, 4>& keys_for(BleUnlockKey key) noexcept {
    return key == BleUnlockKey::smartphone ? kBleSmartphoneKeys
                                           : kBleSmartcordKeys;
}

Alert decode_alert_record(const std::uint8_t* record,
                          bool directional) noexcept {
    const std::uint8_t a = record[0];
    const std::uint8_t b = record[1];
    const std::uint8_t c = record[2];
    const std::uint8_t d = record[3];

    const std::uint8_t raw_band =
        static_cast<std::uint8_t>(((c & 0x1CU) >> 2U) |
                                  ((c & 0x40U) != 0U ? 0x08U : 0x00U));

    Alert alert{};
    alert.raw_band = raw_band;
    alert.band = decode_band(raw_band);
    alert.front_strength = static_cast<std::uint8_t>(d & 0x1FU);
    alert.directional = directional;
    alert.locked_out = (c & 0x20U) == 0U;

    if (alert.band == Band::ka || alert.band == Band::pop) {
        alert.locked_out = false;
    }

    if (alert.band == Band::laser) {
        alert.laser_type = static_cast<std::uint8_t>(a & 0x07U);
    } else {
        alert.frequency_mhz = static_cast<std::uint16_t>(
            (a & 0x7FU) | ((b & 0x7FU) << 7U) | ((c & 0x03U) << 14U));
    }

    if (directional) {
        const std::uint8_t e = record[4];
        alert.rear_strength = static_cast<std::uint8_t>(e & 0x1FU);
        const std::uint8_t raw_direction = static_cast<std::uint8_t>(
            (((e & 0x20U) >> 5U) << 2U) + ((d & 0x60U) >> 5U));
        alert.direction = decode_direction(raw_direction);
    }

    return alert;
}

}  // namespace

bool StreamParser::push(std::uint8_t byte, Frame& completed) noexcept {
    if (state_ != State::reading_body && byte == kFrameMarker) {
        if (state_ == State::reading_length) {
            ++malformed_frame_count_;
        }
        state_ = State::reading_length;
        declared_body_size_ = 0;
        received_body_size_ = 0;
        candidate_state_ = State::seeking_marker;
        return false;
    }

    switch (state_) {
        case State::seeking_marker:
            return false;

        case State::reading_length:
            if (byte == 0U) {
                ++malformed_frame_count_;
                state_ = State::seeking_marker;
                candidate_state_ = State::seeking_marker;
                return false;
            }
            declared_body_size_ = byte;
            received_body_size_ = 0;
            candidate_state_ = State::seeking_marker;
            state_ = State::reading_body;
            return false;

        case State::reading_body: {
            const std::size_t body_index = received_body_size_;
            body_[received_body_size_++] = byte;

            bool candidate_complete = false;
            if (byte == kFrameMarker) {
                candidate_state_ = State::reading_length;
                candidate_marker_index_ = body_index;
                candidate_declared_body_size_ = 0;
                candidate_received_body_size_ = 0;
            } else if (candidate_state_ == State::reading_length) {
                if (byte == 0U) {
                    candidate_state_ = State::seeking_marker;
                } else {
                    candidate_declared_body_size_ = byte;
                    candidate_received_body_size_ = 0;
                    candidate_state_ = State::reading_body;
                }
            } else if (candidate_state_ == State::reading_body) {
                ++candidate_received_body_size_;
                candidate_complete =
                    candidate_received_body_size_ ==
                    candidate_declared_body_size_;
            }

            if (received_body_size_ == declared_body_size_) {
                completed.opcode = body_[0];
                completed.payload_size = declared_body_size_ - 1;
                std::copy_n(body_.begin() + 1,
                            completed.payload_size,
                            completed.payload.begin());
                reset();
                return true;
            }

            if (candidate_complete) {
                const std::size_t candidate_body_index =
                    candidate_marker_index_ + 2U;
                completed.opcode = body_[candidate_body_index];
                completed.payload_size = candidate_declared_body_size_ - 1U;
                std::copy_n(
                    body_.begin() +
                        static_cast<std::ptrdiff_t>(candidate_body_index + 1U),
                    completed.payload_size,
                    completed.payload.begin());
                ++malformed_frame_count_;
                reset();
                return true;
            }
            return false;
        }
    }

    return false;
}

void StreamParser::reset() noexcept {
    state_ = State::seeking_marker;
    declared_body_size_ = 0;
    received_body_size_ = 0;
    candidate_state_ = State::seeking_marker;
    candidate_marker_index_ = 0;
    candidate_declared_body_size_ = 0;
    candidate_received_body_size_ = 0;
}

bool make_frame(std::uint8_t opcode,
                const std::uint8_t* payload,
                std::size_t payload_size,
                EncodedFrame& frame) noexcept {
    if (payload_size > kMaxFramePayloadSize ||
        (payload_size != 0U && payload == nullptr)) {
        frame.size = 0;
        return false;
    }

    frame.bytes[0] = kFrameMarker;
    frame.bytes[1] = static_cast<std::uint8_t>(payload_size + 1U);
    frame.bytes[2] = opcode;
    if (payload_size != 0U) {
        std::copy_n(payload, payload_size, frame.bytes.begin() + 3);
    }
    frame.size = payload_size + 3U;
    return true;
}

AlertSnapshotResult parse_alert_snapshot(const Frame& frame,
                                         Alert* alerts,
                                         std::size_t alert_capacity) noexcept {
    AlertSnapshotResult result{};
    const bool directional = frame.opcode == opcode::directional_alert;
    if (!directional && frame.opcode != opcode::normal_alert) {
        return result;
    }
    if (alert_capacity != 0U && alerts == nullptr) {
        return result;
    }

    const std::size_t record_size = directional ? 5U : 4U;
    if ((frame.payload_size % record_size) != 0U) {
        return result;
    }

    result.valid = true;
    result.clear = frame.payload_size == 0U;
    result.record_count = frame.payload_size / record_size;
    result.written_count = std::min(result.record_count, alert_capacity);
    result.truncated = result.written_count != result.record_count;

    for (std::size_t index = 0; index < result.written_count; ++index) {
        alerts[index] =
            decode_alert_record(frame.payload.data() + (index * record_size),
                                directional);
    }

    return result;
}

bool same_alert_identity(const Alert& left, const Alert& right) noexcept {
    return left.raw_band == right.raw_band;
}

std::uint32_t display_alert_identity(const Alert& alert) noexcept {
    if (alert.band == Band::ka) {
        return (static_cast<std::uint32_t>(alert.raw_band) << 16U) |
               alert.frequency_mhz;
    }
    return alert.raw_band;
}

namespace {

std::uint8_t alert_priority(Band band) noexcept {
    switch (band) {
        case Band::laser:
            return 4;
        case Band::ka:
        case Band::pop:
            return 3;
        case Band::k:
            return 2;
        case Band::x:
            return 1;
        default:
            return 0;
    }
}

}  // namespace

void AlertStore::clear() noexcept {
    alerts_ = {};
    last_update_ms_ = 0;
    size_ = 0;
}

bool AlertStore::merge(const Alert* alerts, std::size_t count,
                       std::uint32_t now_ms) noexcept {
    if (count != 0U && alerts == nullptr) return false;
    bool accepted = false;
    for (std::size_t incoming_index = 0; incoming_index < count;
         ++incoming_index) {
        const Alert& incoming = alerts[incoming_index];
        if (incoming.band == Band::sws) continue;

        std::size_t destination = size_;
        for (std::size_t stored_index = 0; stored_index < size_;
             ++stored_index) {
            if (same_alert_identity(alerts_[stored_index], incoming)) {
                destination = stored_index;
                break;
            }
        }
        if (destination == size_) {
            if (size_ != alerts_.size()) {
                ++size_;
            } else {
                std::size_t lowest_priority_index = 0;
                for (std::size_t stored_index = 1; stored_index < size_;
                     ++stored_index) {
                    if (alert_priority(alerts_[stored_index].band) <
                        alert_priority(
                            alerts_[lowest_priority_index].band)) {
                        lowest_priority_index = stored_index;
                    }
                }
                if (alert_priority(incoming.band) <=
                    alert_priority(
                        alerts_[lowest_priority_index].band)) {
                    continue;
                }
                destination = lowest_priority_index;
            }
        }
        alerts_[destination] = incoming;
        accepted = true;
    }
    if (accepted) last_update_ms_ = now_ms;
    return accepted;
}

bool AlertStore::expire(std::uint32_t now_ms,
                        std::uint32_t expiry_ms) noexcept {
    if (size_ == 0U) return false;
    const std::uint32_t deadline = last_update_ms_ + expiry_ms;
    const bool reached =
        static_cast<std::uint32_t>(now_ms - deadline) < 0x80000000UL;
    if (!reached) return false;
    clear();
    return true;
}

bool parse_detector_status(const Frame& frame,
                           DetectorStatus& status) noexcept {
    if (frame.opcode != opcode::status_response ||
        frame.payload_size != 1U) {
        return false;
    }

    status.raw = frame.payload[0];
    status.communicating = (status.raw & 0x01U) != 0U;
    status.powered = (status.raw & 0x02U) != 0U;
    status.globally_muted = (status.raw & 0x04U) != 0U;
    return true;
}

bool parse_model_info(const Frame& frame, ModelInfo& model) noexcept {
    if (frame.opcode != opcode::model_response ||
        frame.payload_size < 1U) {
        return false;
    }

    model.raw_brand = frame.payload[0];
    model.brand = decode_brand(model.raw_brand);
    model.model_size = frame.payload_size - 1U;
    std::copy_n(frame.payload.begin() + 1,
                model.model_size,
                model.model.begin());
    model.model[model.model_size] = '\0';
    return true;
}

bool valid_model_identity(const ModelInfo& model) noexcept {
    if (model.brand == Brand::unknown || model.model_size == 0U ||
        model.model_size > kMaxModelNameSize) {
        return false;
    }
    for (std::size_t index = 0; index < model.model_size; ++index) {
        const auto value =
            static_cast<std::uint8_t>(model.model[index]);
        if (value < 0x20U || value == 0x7FU) return false;
    }
    return model.model[model.model_size] == '\0';
}

UnlockWords encipher_ble_unlock(UnlockWords words,
                                BleUnlockKey key) noexcept {
    const auto& keys = keys_for(key);
    std::uint32_t sum = 0;

    for (std::size_t round = 0; round < kUnlockRounds; ++round) {
        words.first += mix(words.second) ^ (keys[0] + sum);
        sum += kUnlockDelta;
        words.second +=
            mix(words.first) ^ (keys[(sum >> 11U) & 0x03U] + sum);
    }

    return words;
}

std::array<std::uint8_t, kUnlockPayloadSize>
pack_unlock_words(UnlockWords words) noexcept {
    return {
        static_cast<std::uint8_t>(words.first & 0x7FU),
        static_cast<std::uint8_t>((words.first >> 7U) & 0x7FU),
        static_cast<std::uint8_t>((words.first >> 14U) & 0x7FU),
        static_cast<std::uint8_t>((words.first >> 21U) & 0x7FU),
        static_cast<std::uint8_t>(((words.first >> 28U) & 0x0FU) |
                                  ((words.second & 0x07U) << 4U)),
        static_cast<std::uint8_t>((words.second >> 3U) & 0x7FU),
        static_cast<std::uint8_t>((words.second >> 10U) & 0x7FU),
        static_cast<std::uint8_t>((words.second >> 17U) & 0x7FU),
        static_cast<std::uint8_t>((words.second >> 24U) & 0x7FU),
        static_cast<std::uint8_t>((words.second >> 31U) & 0x01U),
    };
}

bool unpack_unlock_words(const std::uint8_t* payload,
                         std::size_t payload_size,
                         UnlockWords& words) noexcept {
    if (payload == nullptr || payload_size != kUnlockPayloadSize) {
        return false;
    }

    words.first =
        static_cast<std::uint32_t>(payload[0] & 0x7FU) |
        (static_cast<std::uint32_t>(payload[1] & 0x7FU) << 7U) |
        (static_cast<std::uint32_t>(payload[2] & 0x7FU) << 14U) |
        (static_cast<std::uint32_t>(payload[3] & 0x7FU) << 21U) |
        (static_cast<std::uint32_t>(payload[4] & 0x0FU) << 28U);

    words.second =
        (static_cast<std::uint32_t>((payload[4] >> 4U) & 0x07U)) |
        (static_cast<std::uint32_t>(payload[5] & 0x7FU) << 3U) |
        (static_cast<std::uint32_t>(payload[6] & 0x7FU) << 10U) |
        (static_cast<std::uint32_t>(payload[7] & 0x7FU) << 17U) |
        (static_cast<std::uint32_t>(payload[8] & 0x7FU) << 24U) |
        (static_cast<std::uint32_t>(payload[9] & 0x01U) << 31U);
    return true;
}

PhoneChallenge make_ble_phone_challenge(
    std::uint64_t uuid_least_significant_bits,
    std::uint64_t uuid_most_significant_bits) noexcept {
    PhoneChallenge challenge{};
    const UnlockWords source{
        static_cast<std::uint32_t>(uuid_least_significant_bits) & 0x7FFFFFFFU,
        static_cast<std::uint32_t>(uuid_most_significant_bits) & 0x7FFFFFFFU,
    };
    challenge.saved_words =
        encipher_ble_unlock(source, BleUnlockKey::smartphone);
    challenge.payload = pack_unlock_words(challenge.saved_words);
    make_frame(opcode::phone_challenge,
               challenge.payload.data(),
               challenge.payload.size(),
               challenge.frame);
    return challenge;
}

std::array<std::uint8_t, kUnlockPayloadSize>
expected_ble_detector_response(UnlockWords saved_phone_words) noexcept {
    return pack_unlock_words(
        encipher_ble_unlock(saved_phone_words, BleUnlockKey::smartphone));
}

bool verify_ble_detector_response(const std::uint8_t* response,
                                  std::size_t response_size,
                                  UnlockWords saved_phone_words) noexcept {
    if (response == nullptr || response_size != kUnlockPayloadSize) {
        return false;
    }

    const auto expected = expected_ble_detector_response(saved_phone_words);
    std::uint8_t difference = 0;
    for (std::size_t index = 0; index < expected.size(); ++index) {
        difference =
            static_cast<std::uint8_t>(difference |
                                      (expected[index] ^ response[index]));
    }
    return difference == 0U;
}

bool make_ble_detector_challenge_response(
    const std::uint8_t* challenge,
    std::size_t challenge_size,
    EncodedFrame& response_frame) noexcept {
    UnlockWords challenge_words{};
    if (!unpack_unlock_words(challenge, challenge_size, challenge_words)) {
        response_frame.size = 0;
        return false;
    }

    const auto response = pack_unlock_words(
        encipher_ble_unlock(challenge_words, BleUnlockKey::smartcord));
    return make_frame(opcode::phone_response_to_detector,
                      response.data(),
                      response.size(),
                      response_frame);
}

bool make_ble_unlock_status(std::uint8_t status,
                            EncodedFrame& status_frame) noexcept {
    return make_frame(opcode::phone_unlock_status, &status, 1U, status_frame);
}

}  // namespace escort_protocol
