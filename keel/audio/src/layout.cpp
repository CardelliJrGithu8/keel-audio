#include <keel/audio/layout.hpp>

namespace keel::audio {

const char* speakerName(Speaker speaker) noexcept {
    switch (speaker) {
    case Speaker::L:
        return "L";
    case Speaker::R:
        return "R";
    case Speaker::C:
        return "C";
    case Speaker::Lfe:
        return "Lfe";
    case Speaker::Ls:
        return "Ls";
    case Speaker::Rs:
        return "Rs";
    case Speaker::Lc:
        return "Lc";
    case Speaker::Rc:
        return "Rc";
    case Speaker::Cs:
        return "Cs";
    case Speaker::Sl:
        return "Sl";
    case Speaker::Sr:
        return "Sr";
    case Speaker::Tfl:
        return "Tfl";
    case Speaker::Tfr:
        return "Tfr";
    case Speaker::Tfc:
        return "Tfc";
    case Speaker::Tbl:
        return "Tbl";
    case Speaker::Tbr:
        return "Tbr";
    case Speaker::Tbc:
        return "Tbc";
    case Speaker::Tsl:
        return "Tsl";
    case Speaker::Tsr:
        return "Tsr";
    case Speaker::Lfe2:
        return "Lfe2";
    case Speaker::Count:
        break;
    }
    return "?";
}

const char* ChannelLayout::name() const noexcept {
    switch (kind) {
    case LayoutKind::Discrete:
        switch (channels) {
        case 0:
            return "none";
        case 1:
            return "discrete-1";
        case 2:
            return "discrete-2";
        case 4:
            return "discrete-4";
        case 6:
            return "discrete-6";
        case 8:
            return "discrete-8";
        default:
            return "discrete";
        }
    case LayoutKind::Ambisonic:
        switch (ambisonicOrder) {
        case 1:
            return "ambisonic-1";
        case 2:
            return "ambisonic-2";
        case 3:
            return "ambisonic-3";
        default:
            return "ambisonic";
        }
    case LayoutKind::Speakers:
        if (*this == mono()) {
            return "mono";
        }
        if (*this == stereo()) {
            return "stereo";
        }
        if (*this == lcr()) {
            return "lcr";
        }
        if (*this == quad()) {
            return "quad";
        }
        if (*this == surround50()) {
            return "5.0";
        }
        if (*this == surround51()) {
            return "5.1";
        }
        if (*this == surround70()) {
            return "7.0";
        }
        if (*this == surround71()) {
            return "7.1";
        }
        if (*this == surround714()) {
            return "7.1.4";
        }
        return "speakers";
    }
    return "unknown";
}

} // namespace keel::audio
