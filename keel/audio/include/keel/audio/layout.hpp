#pragma once

#include <bit>
#include <cstdint>

// Channel layouts (R-BUF-05): named speaker sets, ambisonic orders and discrete channel counts.
// Channel order for speaker layouts is ascending Speaker enumerator order.

namespace keel::audio {

enum class Speaker : uint8_t {
    L,    ///< front left
    R,    ///< front right
    C,    ///< front centre (also the single channel of mono)
    Lfe,  ///< low-frequency effects
    Ls,   ///< rear left
    Rs,   ///< rear right
    Lc,   ///< front left of centre
    Rc,   ///< front right of centre
    Cs,   ///< rear centre
    Sl,   ///< side left
    Sr,   ///< side right
    Tfl,  ///< top front left
    Tfr,  ///< top front right
    Tfc,  ///< top front centre
    Tbl,  ///< top rear left
    Tbr,  ///< top rear right
    Tbc,  ///< top rear centre
    Tsl,  ///< top side left
    Tsr,  ///< top side right
    Lfe2, ///< second LFE
    Count,
};

[[nodiscard]] constexpr uint64_t speakerBit(Speaker speaker) noexcept {
    return uint64_t{1} << static_cast<unsigned>(speaker);
}

enum class LayoutKind : uint8_t {
    Discrete,  ///< N unnamed channels
    Speakers,  ///< a set of named speakers
    Ambisonic, ///< full-sphere ambisonics of a given order
};

enum class AmbisonicNormalization : uint8_t {
    Sn3d,
    N3d,
};

struct ChannelLayout {
    LayoutKind kind = LayoutKind::Discrete;
    uint32_t channels = 0;
    uint64_t speakerMask = 0;
    uint8_t ambisonicOrder = 0;
    AmbisonicNormalization normalization = AmbisonicNormalization::Sn3d;

    [[nodiscard]] static constexpr ChannelLayout discrete(uint32_t count) noexcept {
        ChannelLayout layout;
        layout.kind = LayoutKind::Discrete;
        layout.channels = count;
        return layout;
    }

    [[nodiscard]] static constexpr ChannelLayout speakers(uint64_t mask) noexcept {
        ChannelLayout layout;
        layout.kind = LayoutKind::Speakers;
        layout.speakerMask = mask;
        layout.channels = static_cast<uint32_t>(std::popcount(mask));
        return layout;
    }

    [[nodiscard]] static constexpr ChannelLayout ambisonic(uint8_t order, AmbisonicNormalization norm = AmbisonicNormalization::Sn3d) noexcept {
        ChannelLayout layout;
        layout.kind = LayoutKind::Ambisonic;
        layout.ambisonicOrder = order;
        layout.normalization = norm;
        layout.channels = static_cast<uint32_t>((order + 1) * (order + 1));
        return layout;
    }

    [[nodiscard]] static constexpr ChannelLayout mono() noexcept { return speakers(speakerBit(Speaker::C)); }
    [[nodiscard]] static constexpr ChannelLayout stereo() noexcept {
        return speakers(speakerBit(Speaker::L) | speakerBit(Speaker::R));
    }
    [[nodiscard]] static constexpr ChannelLayout lcr() noexcept {
        return speakers(speakerBit(Speaker::L) | speakerBit(Speaker::R) | speakerBit(Speaker::C));
    }
    [[nodiscard]] static constexpr ChannelLayout quad() noexcept {
        return speakers(speakerBit(Speaker::L) | speakerBit(Speaker::R) | speakerBit(Speaker::Ls) | speakerBit(Speaker::Rs));
    }
    [[nodiscard]] static constexpr ChannelLayout surround50() noexcept {
        return speakers(speakerBit(Speaker::L) | speakerBit(Speaker::R) | speakerBit(Speaker::C) | speakerBit(Speaker::Ls) |
                        speakerBit(Speaker::Rs));
    }
    [[nodiscard]] static constexpr ChannelLayout surround51() noexcept {
        return speakers(surround50().speakerMask | speakerBit(Speaker::Lfe));
    }
    [[nodiscard]] static constexpr ChannelLayout surround70() noexcept {
        return speakers(surround50().speakerMask | speakerBit(Speaker::Sl) | speakerBit(Speaker::Sr));
    }
    [[nodiscard]] static constexpr ChannelLayout surround71() noexcept {
        return speakers(surround70().speakerMask | speakerBit(Speaker::Lfe));
    }
    [[nodiscard]] static constexpr ChannelLayout surround714() noexcept {
        return speakers(surround71().speakerMask | speakerBit(Speaker::Tfl) | speakerBit(Speaker::Tfr) |
                        speakerBit(Speaker::Tbl) | speakerBit(Speaker::Tbr));
    }

    [[nodiscard]] constexpr uint32_t channelCount() const noexcept { return channels; }
    [[nodiscard]] constexpr bool empty() const noexcept { return channels == 0; }
    [[nodiscard]] constexpr bool hasSpeaker(Speaker speaker) const noexcept {
        return kind == LayoutKind::Speakers && (speakerMask & speakerBit(speaker)) != 0;
    }

    /// Channel index of a speaker in this layout, or -1.
    [[nodiscard]] constexpr int32_t indexOf(Speaker speaker) const noexcept {
        if (!hasSpeaker(speaker)) {
            return -1;
        }
        const uint64_t below = speakerMask & (speakerBit(speaker) - 1);
        return static_cast<int32_t>(std::popcount(below));
    }

    [[nodiscard]] constexpr bool operator==(const ChannelLayout& other) const noexcept = default;

    /// Static name for well-known layouts ("stereo", "5.1", "ambisonic-2", "discrete-6").
    [[nodiscard]] const char* name() const noexcept;
};

/// Speaker abbreviation ("L", "Lfe", ...).
[[nodiscard]] const char* speakerName(Speaker speaker) noexcept;

} // namespace keel::audio
