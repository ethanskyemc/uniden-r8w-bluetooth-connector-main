#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace r8w_monitor_contract {

enum class DetectorModel : std::uint8_t {
    unknown,
    r3,
    r4,
    r8,
};

enum class AttentionBand : std::uint8_t {
    none,
    k,
    ka,
};

[[nodiscard]] constexpr bool attention_window_active(
    AttentionBand band, std::uint32_t started_ms, std::uint32_t now_ms,
    std::uint32_t duration_ms) noexcept {
    return band != AttentionBand::none &&
           static_cast<std::uint32_t>(now_ms - started_ms) < duration_ms;
}

inline constexpr std::size_t attention_identity_capacity = 4;
inline constexpr std::size_t attention_identity_length = 40;

struct AttentionSignal {
    AttentionBand band = AttentionBand::none;
    bool unmuted = false;
    const char* identity = nullptr;
};

[[nodiscard]] constexpr char ascii_lower(char value) noexcept {
    return value >= 'A' && value <= 'Z'
               ? static_cast<char>(value + ('a' - 'A'))
               : value;
}

[[nodiscard]] constexpr char ascii_upper(char value) noexcept {
    return value >= 'a' && value <= 'z'
               ? static_cast<char>(value - ('a' - 'A'))
               : value;
}

[[nodiscard]] constexpr bool ascii_alnum(char value) noexcept {
    return (value >= '0' && value <= '9') ||
           (value >= 'a' && value <= 'z') ||
           (value >= 'A' && value <= 'Z');
}

// Returns zero unless the entire field is an unsigned decimal value inside
// the requested nonzero protocol range.
[[nodiscard]] constexpr std::uint8_t strict_decimal_code(
    const char* value, std::uint8_t minimum,
    std::uint8_t maximum) noexcept {
    if (value == nullptr || value[0] == '\0' || minimum == 0 ||
        minimum > maximum) {
        return 0;
    }
    std::uint16_t parsed = 0;
    for (std::size_t index = 0; value[index] != '\0'; ++index) {
        if (value[index] < '0' || value[index] > '9') return 0;
        parsed = static_cast<std::uint16_t>(
            parsed * 10U + static_cast<std::uint16_t>(value[index] - '0'));
        if (parsed > maximum) return 0;
    }
    return parsed >= minimum ? static_cast<std::uint8_t>(parsed) : 0;
}

// Muted signals never request attention: a new Ka blips only when unmuted,
// and a new K identity must stay continuously present and unmuted for
// k_confirm_ms before it blips. Real detectors can report the first frames
// of a signal they are about to mute (mute memory, blind-spot radar) as
// unmuted; the hold-off lets that classification land before anything
// flashes. Going muted inside the window cancels the pending blip for good
// — a continuing detection can never blip just because its mute state later
// changes to unmuted — while disappearing from a valid snapshot resets the
// identity entirely. Ka wins when both bands earn attention at once.
class AttentionIdentityTracker final {
 public:
    [[nodiscard]] AttentionBand update(const AttentionSignal* signals,
                                       std::size_t count,
                                       std::uint32_t now_ms,
                                       std::uint32_t k_confirm_ms) noexcept {
        KRecordSet current_k{};
        IdentitySet current_ka{};
        std::size_t current_k_count = 0;
        std::size_t current_ka_count = 0;
        bool confirmed_unmuted_k = false;
        bool introduced_ka = false;

        if (signals == nullptr) count = 0;
        if (count > attention_identity_capacity) {
            count = attention_identity_capacity;
        }
        for (std::size_t index = 0; index < count; ++index) {
            const AttentionSignal& signal = signals[index];
            const Identity identity = normalized(signal.identity);
            if (identity[0] == '\0') continue;

            if (signal.band == AttentionBand::ka) {
                if (signal.unmuted &&
                    !contains(previous_ka_, previous_ka_count_, identity)) {
                    introduced_ka = true;
                }
                append_unique(current_ka, current_ka_count, identity);
            } else if (signal.band == AttentionBand::k) {
                const KRecord* previous = find_k(identity);
                KRecord record{};
                if (previous != nullptr) {
                    record = *previous;
                    if (!signal.unmuted) {
                        record.blip_pending = false;
                    } else if (record.blip_pending &&
                               static_cast<std::uint32_t>(
                                   now_ms - record.first_seen_ms) >=
                                   k_confirm_ms) {
                        confirmed_unmuted_k = true;
                        record.blip_pending = false;
                    }
                } else {
                    record.identity = identity;
                    record.first_seen_ms = now_ms;
                    record.blip_pending = signal.unmuted;
                    if (record.blip_pending && k_confirm_ms == 0) {
                        confirmed_unmuted_k = true;
                        record.blip_pending = false;
                    }
                }
                append_unique_k(current_k, current_k_count, record);
            }
        }

        previous_k_records_ = current_k;
        previous_k_count_ = current_k_count;
        previous_ka_ = current_ka;
        previous_ka_count_ = current_ka_count;
        if (introduced_ka) return AttentionBand::ka;
        return confirmed_unmuted_k ? AttentionBand::k
                                   : AttentionBand::none;
    }

    // True once a tracked K identity has been known for confirm_ms. Display
    // gating: an unmuted K alert should render only when settled, so the
    // panel never shows a K signal its detector is still deciding to mute.
    [[nodiscard]] bool k_identity_settled(
        const char* identity, std::uint32_t now_ms,
        std::uint32_t confirm_ms) const noexcept {
        const Identity normalized_identity = normalized(identity);
        if (normalized_identity[0] == '\0') return false;
        const KRecord* record = find_k(normalized_identity);
        return record != nullptr &&
               static_cast<std::uint32_t>(now_ms - record->first_seen_ms) >=
                   confirm_ms;
    }

    void reset() noexcept {
        previous_k_records_ = {};
        previous_ka_ = {};
        previous_k_count_ = 0;
        previous_ka_count_ = 0;
    }

 private:
    using Identity = std::array<char, attention_identity_length>;
    using IdentitySet =
        std::array<Identity, attention_identity_capacity>;

    struct KRecord {
        Identity identity{};
        std::uint32_t first_seen_ms = 0;
        bool blip_pending = false;
    };
    using KRecordSet = std::array<KRecord, attention_identity_capacity>;

    [[nodiscard]] static Identity normalized(const char* value) noexcept {
        Identity result{};
        if (value == nullptr) return result;
        for (std::size_t index = 0;
             value[index] != '\0' && index + 1 < result.size(); ++index) {
            result[index] = ascii_upper(value[index]);
        }
        return result;
    }

    [[nodiscard]] static bool equal(const Identity& left,
                                    const Identity& right) noexcept {
        for (std::size_t index = 0; index < left.size(); ++index) {
            if (left[index] != right[index]) return false;
            if (left[index] == '\0') return true;
        }
        return true;
    }

    [[nodiscard]] static bool contains(const IdentitySet& identities,
                                       std::size_t count,
                                       const Identity& candidate) noexcept {
        for (std::size_t index = 0; index < count; ++index) {
            if (equal(identities[index], candidate)) return true;
        }
        return false;
    }

    static void append_unique(IdentitySet& identities, std::size_t& count,
                              const Identity& candidate) noexcept {
        if (count >= identities.size() ||
            contains(identities, count, candidate)) {
            return;
        }
        identities[count++] = candidate;
    }

    [[nodiscard]] const KRecord* find_k(
        const Identity& candidate) const noexcept {
        for (std::size_t index = 0; index < previous_k_count_; ++index) {
            if (equal(previous_k_records_[index].identity, candidate)) {
                return &previous_k_records_[index];
            }
        }
        return nullptr;
    }

    static void append_unique_k(KRecordSet& records, std::size_t& count,
                                const KRecord& candidate) noexcept {
        if (count >= records.size()) return;
        for (std::size_t index = 0; index < count; ++index) {
            if (equal(records[index].identity, candidate.identity)) return;
        }
        records[count++] = candidate;
    }

    KRecordSet previous_k_records_{};
    IdentitySet previous_ka_{};
    std::size_t previous_k_count_ = 0;
    std::size_t previous_ka_count_ = 0;
};

[[nodiscard]] constexpr std::size_t cstring_length(
    const char* text) noexcept {
    if (text == nullptr) return 0;
    std::size_t length = 0;
    while (text[length] != '\0') ++length;
    return length;
}

[[nodiscard]] constexpr DetectorModel model_for_digit(char digit) noexcept {
    switch (digit) {
        case '3': return DetectorModel::r3;
        case '4': return DetectorModel::r4;
        case '8': return DetectorModel::r8;
        default: return DetectorModel::unknown;
    }
}

// Match complete R3/R3W, R4/R4W, or R8/R8W tokens. Incidental substrings and
// names that contain conflicting model tokens fail closed as unknown.
[[nodiscard]] constexpr DetectorModel classify_detector_model(
    const char* text, std::size_t length) noexcept {
    if (text == nullptr) return DetectorModel::unknown;

    DetectorModel found = DetectorModel::unknown;
    for (std::size_t index = 0; index < length; ++index) {
        if (index > 0 && ascii_alnum(text[index - 1])) continue;
        if (ascii_lower(text[index]) != 'r' || index + 1 >= length) continue;

        const DetectorModel candidate = model_for_digit(text[index + 1]);
        if (candidate == DetectorModel::unknown) continue;

        std::size_t end = index + 2;
        if (end < length && ascii_lower(text[end]) == 'w') ++end;
        if (end < length && ascii_alnum(text[end])) continue;

        if (found != DetectorModel::unknown && found != candidate) {
            return DetectorModel::unknown;
        }
        found = candidate;
    }
    return found;
}

[[nodiscard]] constexpr DetectorModel classify_detector_model(
    const char* text) noexcept {
    return classify_detector_model(text, cstring_length(text));
}

// Device Information Software Revision is model/number/number/... . Require
// the model in the first field so malformed text cannot grant R8 capability.
[[nodiscard]] constexpr DetectorModel classify_software_revision_model(
    const char* text, std::size_t length) noexcept {
    if (text == nullptr || length < 2 || ascii_lower(text[0]) != 'r') {
        return DetectorModel::unknown;
    }

    const DetectorModel model = model_for_digit(text[1]);
    if (model == DetectorModel::unknown) return DetectorModel::unknown;

    std::size_t end = 2;
    if (end < length && ascii_lower(text[end]) == 'w') ++end;
    if (end < length && text[end] != '/') return DetectorModel::unknown;
    return model;
}

[[nodiscard]] constexpr DetectorModel classify_software_revision_model(
    const char* text) noexcept {
    return classify_software_revision_model(text, cstring_length(text));
}

// Advertisement names are less structured than Software Revision values.
// Accept a model marker at the start of a word plus vendor suffixes such as
// R3BT, while rejecting incidental endings such as Printer3 and other numeric
// models such as R30.
[[nodiscard]] constexpr DetectorModel classify_advertised_detector_model(
    const char* text, std::size_t length) noexcept {
    if (text == nullptr) return DetectorModel::unknown;

    DetectorModel found = DetectorModel::unknown;
    for (std::size_t index = 0; index < length; ++index) {
        if (index > 0 && ascii_alnum(text[index - 1])) continue;
        if (ascii_lower(text[index]) != 'r' || index + 1 >= length) continue;

        const DetectorModel candidate = model_for_digit(text[index + 1]);
        if (candidate == DetectorModel::unknown) continue;
        if (index + 2 < length && text[index + 2] >= '0' &&
            text[index + 2] <= '9') {
            continue;
        }

        if (found != DetectorModel::unknown && found != candidate) {
            return DetectorModel::unknown;
        }
        found = candidate;
    }
    return found;
}

[[nodiscard]] constexpr DetectorModel classify_advertised_detector_model(
    const char* text) noexcept {
    return classify_advertised_detector_model(text, cstring_length(text));
}

[[nodiscard]] constexpr const char* detector_model_name(
    DetectorModel model) noexcept {
    switch (model) {
        case DetectorModel::r3: return "R3";
        case DetectorModel::r4: return "R4";
        case DetectorModel::r8: return "R8";
        case DetectorModel::unknown: break;
    }
    return "unknown";
}

[[nodiscard]] constexpr bool supported_detector(
    DetectorModel model) noexcept {
    return model == DetectorModel::r3 || model == DetectorModel::r4 ||
           model == DetectorModel::r8;
}

[[nodiscard]] constexpr bool direction_capable(
    DetectorModel model) noexcept {
    return model == DetectorModel::r8;
}

[[nodiscard]] constexpr bool should_render_direction(
    DetectorModel model, std::size_t active_alerts) noexcept {
    return direction_capable(model) && active_alerts == 1;
}

// The direction screens themselves are pixel art in screen_art.h — full
// alert screens that replace the band screen (arrows instead of a face) on
// a direction-capable detector; the contract only decides which one a
// protocol direction letter selects.
enum class DirectionScreen : std::uint8_t { none, front, rear, side };

[[nodiscard]] constexpr DirectionScreen direction_screen(
    char direction) noexcept {
    switch (ascii_upper(direction)) {
        case 'F': return DirectionScreen::front;
        case 'R': return DirectionScreen::rear;
        case 'S': return DirectionScreen::side;
        default: return DirectionScreen::none;
    }
}

// Screens are drawn as pixel art in screen_art.h — 6 rows of exactly 10
// characters — and parsed at compile time into row bitmasks plus per-cell
// strength thresholds. Grammar: '.' off, '#' always lit in the screen's
// color, '1'-'8' a strength cell that lights while the alert strength
// reaches the digit. There is no mute glyph on purpose: alerts the detector
// reports muted are never displayed at all.
inline constexpr std::uint8_t screen_rows = 6;
inline constexpr std::uint8_t screen_columns = 10;

struct Screen {
    std::uint16_t art[screen_rows];
    std::uint8_t strength[screen_rows][screen_columns];
};

[[nodiscard]] constexpr bool valid_screen_char(char value) noexcept {
    return value == '.' || value == '#' ||
           (value >= '1' && value <= '8');
}

[[nodiscard]] constexpr bool screen_valid(
    const char* const (&rows)[screen_rows]) noexcept {
    for (std::size_t row = 0; row < screen_rows; ++row) {
        if (rows[row] == nullptr) return false;
        std::size_t length = 0;
        for (; rows[row][length] != '\0'; ++length) {
            if (!valid_screen_char(rows[row][length])) return false;
        }
        if (length != screen_columns) return false;
    }
    return true;
}

// An invalid grid parses to an all-dark screen; the screen_valid
// static_assert at each parse site is what keeps that from shipping
// silently.
[[nodiscard]] constexpr Screen parse_screen(
    const char* const (&rows)[screen_rows]) noexcept {
    Screen result{};
    if (!screen_valid(rows)) return result;
    for (std::size_t row = 0; row < screen_rows; ++row) {
        for (std::size_t col = 0; col < screen_columns; ++col) {
            const char cell = rows[row][col];
            if (cell == '#') {
                result.art[row] |= static_cast<std::uint16_t>(1u << col);
            } else if (cell >= '1' && cell <= '8') {
                result.strength[row][col] =
                    static_cast<std::uint8_t>(cell - '0');
            }
        }
    }
    return result;
}

// Gentle one-pixel bob for the connected face: row offset 0 for the first
// half of each period, offset 1 for the second. The millis() wrap shifts the
// phase once every 49.7 days — at worst one early bob, invisible in
// decoration.
[[nodiscard]] constexpr std::uint8_t link_face_bob_offset(
    std::uint32_t now_ms, std::uint32_t period_ms) noexcept {
    if (period_ms < 2) return 0;
    return now_ms % period_ms < period_ms / 2 ? 0 : 1;
}

}  // namespace r8w_monitor_contract
