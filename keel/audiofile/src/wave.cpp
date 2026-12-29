// RIFF/WAVE and RF64 (docs/AUDIO_FILES.md). The chunk walk is bounds-checked at every step: a
// chunk that claims more than the file holds is clamped to what is there, and the walk stops
// rather than wrapping. Keel writes this parser itself; the format is public and simple, and its
// error handling is the point.

#include "containers.hpp"
#include "cursor.hpp"

namespace keel::audiofile::detail {

namespace {

constexpr std::uint32_t kRiff = fourcc("RIFF");
constexpr std::uint32_t kRf64 = fourcc("RF64");
constexpr std::uint32_t kWave = fourcc("WAVE");
constexpr std::uint32_t kFmt = fourcc("fmt ");
constexpr std::uint32_t kData = fourcc("data");
constexpr std::uint32_t kDs64 = fourcc("ds64");

/// The WAVE format tags Keel reads. The extensible tag carries the real one in its sub-format.
constexpr std::uint16_t kTagPcm = 0x0001;
constexpr std::uint16_t kTagFloat = 0x0003;
constexpr std::uint16_t kTagExtensible = 0xFFFE;

[[nodiscard]] base::Error corrupt(const char* message) noexcept { return base::baseError(base::BaseError::Corrupt, message); }
[[nodiscard]] base::Error unsupported(const char* message) noexcept {
    return base::baseError(base::BaseError::Unsupported, message);
}

/// What the fmt chunk said, before it is checked.
struct Format {
    std::uint16_t tag = 0;
    std::uint16_t channels = 0;
    std::uint32_t sampleRate = 0;
    std::uint16_t bits = 0;
    bool present = false;
};

[[nodiscard]] bool readFormat(std::span<const std::byte> body, Format& out) noexcept {
    Cursor c(body);
    std::uint32_t byteRate = 0;
    std::uint16_t blockAlign = 0;
    if (!c.u16le(out.tag) || !c.u16le(out.channels) || !c.u32le(out.sampleRate) || !c.u32le(byteRate) ||
        !c.u16le(blockAlign) || !c.u16le(out.bits)) {
        return false;
    }
    if (out.tag == kTagExtensible) {
        // cbSize, then validBitsPerSample, the channel mask and a 16-byte sub-format GUID whose
        // first two bytes are the tag the file really means.
        std::uint16_t extraSize = 0;
        std::uint16_t validBits = 0;
        std::uint32_t channelMask = 0;
        std::uint16_t subTag = 0;
        if (!c.u16le(extraSize) || extraSize < 22 || !c.u16le(validBits) || !c.u32le(channelMask) || !c.u16le(subTag)) {
            return false;
        }
        out.tag = subTag;
    }
    out.present = true;
    return true;
}

} // namespace

base::Result<Layout> readWaveHeader(std::span<const std::byte> bytes) {
    Cursor c(bytes);
    std::uint32_t riff = 0;
    std::uint32_t riffSize = 0;
    std::uint32_t wave = 0;
    if (!c.tag(riff) || !c.u32le(riffSize) || !c.tag(wave)) {
        return unsupported("not a RIFF file");
    }
    const bool rf64 = riff == kRf64;
    if ((riff != kRiff && !rf64) || wave != kWave) {
        return unsupported("not a RIFF/WAVE file");
    }

    Format format;
    std::span<const std::byte> data;
    bool haveData = false;
    // RF64 states the real sizes in ds64, because the 32-bit fields cannot hold them.
    std::uint64_t dataSize64 = 0;
    bool haveDs64 = false;

    while (c.remaining() >= 8) {
        std::uint32_t id = 0;
        std::uint32_t declared = 0;
        if (!c.tag(id) || !c.u32le(declared)) {
            break;
        }
        // A chunk that claims more than is left is read for what is actually there; the file is
        // truncated, which is worth reading rather than refusing outright.
        const std::uint64_t usable = declared <= c.remaining() ? declared : c.remaining();
        std::span<const std::byte> body;
        if (!c.take(usable, body)) {
            break;
        }
        if (id == kFmt) {
            if (!readFormat(body, format)) {
                return corrupt("malformed WAVE format chunk");
            }
        } else if (id == kData) {
            data = body;
            haveData = true;
            if (rf64 && haveDs64 && dataSize64 < body.size()) {
                data = body.subspan(0, static_cast<std::size_t>(dataSize64));
            }
        } else if (id == kDs64 && rf64) {
            Cursor d(body);
            std::uint64_t riffSize64 = 0;
            if (d.u64le(riffSize64) && d.u64le(dataSize64)) {
                haveDs64 = true;
            }
        }
        // Chunks are padded to an even length; the pad byte is not part of the body.
        if ((usable & 1u) != 0 && !c.skip(1)) {
            break;
        }
    }

    if (!format.present) {
        return corrupt("WAVE file without a format chunk");
    }
    if (!haveData) {
        return corrupt("WAVE file without a data chunk");
    }
    if (format.channels == 0) {
        return corrupt("WAVE file with no channels");
    }
    if (format.sampleRate == 0) {
        return corrupt("WAVE file with no sample rate");
    }

    Layout layout;
    layout.littleEndian = true;
    layout.info.container = Container::Wave;
    layout.info.channels = format.channels;
    layout.info.sampleRate = static_cast<double>(format.sampleRate);
    layout.info.bitsPerSample = format.bits;
    if (format.tag == kTagPcm) {
        switch (format.bits) {
        case 8:
            layout.coding = Coding::PcmUnsigned;
            break;
        case 16:
        case 24:
        case 32:
            layout.coding = Coding::PcmSigned;
            break;
        default:
            return unsupported("WAVE PCM depth Keel does not read");
        }
        layout.info.sampleType = SampleType::PcmInteger;
    } else if (format.tag == kTagFloat) {
        if (format.bits == 32) {
            layout.coding = Coding::Float32;
        } else if (format.bits == 64) {
            layout.coding = Coding::Float64;
        } else {
            return unsupported("WAVE float depth Keel does not read");
        }
        layout.info.sampleType = SampleType::Float;
    } else {
        return unsupported("WAVE coding Keel does not read");
    }

    layout.bytesPerSample = format.bits / 8u;
    const std::uint64_t frameBytes = static_cast<std::uint64_t>(layout.bytesPerSample) * format.channels;
    // A whole number of frames; a trailing partial frame is not one.
    layout.info.frames = frameBytes == 0 ? 0 : data.size() / frameBytes;
    layout.samples = data;
    return layout;
}

} // namespace keel::audiofile::detail
