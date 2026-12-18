#pragma once

#include <keel/base/platform.hpp>
#include <keel/events/event.hpp>

#include <cstdint>
#include <span>

// MPE (MIDI Polyphonic Expression) decoder (ADR-0006): turns the per-channel pitch bend, channel
// pressure and CC 74 of an MPE controller into per-note expression addressed by channel and key,
// so products never see MPE's channel rotation.
//
// A zone has a master channel and a run of member channels. A note on a member channel starts
// with the channel's current bend as its initial tuning; later bend, pressure and CC 74 on that
// channel address every note sounding on it (key wildcard); messages on the master channel address
// every member channel of the zone. Notes are tracked per channel so master fan-out only visits
// channels that are sounding.
//
// Threads: realtime. Allocation: none.

namespace keel::events::mpe {

struct Zone {
    bool enabled = false;
    std::uint8_t masterChannel = 0;      ///< 0 for the lower zone, 15 for the upper zone
    std::uint8_t firstMember = 1;
    std::uint8_t memberCount = 0;        ///< 0 disables the zone
    float memberBendRange = 48.0f;       ///< semitones, the MPE default for member channels
    float masterBendRange = 2.0f;        ///< semitones, the MPE default for the master channel

    [[nodiscard]] constexpr bool contains(std::uint8_t channel) const noexcept {
        return enabled && ((channel == masterChannel) ||
                           (channel >= firstMember && channel < static_cast<std::uint8_t>(firstMember + memberCount)));
    }
    [[nodiscard]] constexpr bool isMember(std::uint8_t channel) const noexcept {
        return enabled && channel >= firstMember && channel < static_cast<std::uint8_t>(firstMember + memberCount);
    }
};

struct Config {
    Zone lower{};
    Zone upper{};

    /// A lower zone with `members` member channels (1..15) on channels 1..members, master 0.
    [[nodiscard]] static constexpr Config lowerZone(std::uint8_t members) noexcept {
        Config config;
        config.lower.enabled = members > 0;
        config.lower.masterChannel = 0;
        config.lower.firstMember = 1;
        config.lower.memberCount = members > 15 ? std::uint8_t{15} : members;
        return config;
    }
    /// An upper zone with `members` member channels on channels 14 downwards, master 15.
    [[nodiscard]] static constexpr Config upperZone(std::uint8_t members) noexcept {
        Config config;
        const std::uint8_t count = members > 15 ? std::uint8_t{15} : members;
        config.upper.enabled = count > 0;
        config.upper.masterChannel = 15;
        config.upper.firstMember = static_cast<std::uint8_t>(15 - count);
        config.upper.memberCount = count;
        return config;
    }
};

class Decoder {
public:
    static constexpr std::uint32_t kMaxFanOut = 16;

    void configure(const Config& config) noexcept;
    void reset() noexcept;
    [[nodiscard]] const Config& config() const noexcept { return config_; }

    /// Translates one MIDI 1.0 channel message into up to `out.size()` events (a master-channel
    /// message fans out to every sounding member channel) and returns how many were written.
    /// Messages outside every zone, and messages the decoder does not interpret, return 0: the
    /// caller passes them through the plain MIDI 1.0 codec.
    [[nodiscard]] std::uint32_t decode(const Midi1Message& message, Frames frame, std::span<Event> out) noexcept;

    /// Current per-channel state, for tests and diagnostics.
    [[nodiscard]] float bend(std::uint8_t channel) const noexcept { return state_[channel & 0x0Fu].bend; }
    [[nodiscard]] float pressure(std::uint8_t channel) const noexcept { return state_[channel & 0x0Fu].pressure; }
    [[nodiscard]] float brightness(std::uint8_t channel) const noexcept { return state_[channel & 0x0Fu].brightness; }
    [[nodiscard]] bool sounding(std::uint8_t channel, std::uint8_t key) const noexcept;

private:
    struct ChannelState {
        float bend = 0.0f;       ///< semitones
        float pressure = 0.0f;
        float brightness = 0.0f;
        std::uint32_t keys[4] = {0, 0, 0, 0}; ///< sounding keys, one bit each
        std::uint8_t soundingCount = 0;
    };

    [[nodiscard]] const Zone* zoneOf(std::uint8_t channel) const noexcept;
    std::uint32_t emitToChannel(const Zone& zone, std::uint8_t channel, Frames frame, std::uint16_t port,
                                ExpressionKind kind, double value, std::span<Event> out, std::uint32_t written) noexcept;

    Config config_{};
    ChannelState state_[16]{};
};

} // namespace keel::events::mpe
