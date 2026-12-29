// FORM/AIFF and FORM/AIFC (docs/AUDIO_FILES.md). AIFF is big-endian throughout, including its
// samples, and states its sample rate as an 80-bit IEEE 754 extended number. AIFF-C adds a
// compression type: Keel reads the uncompressed ones (`NONE`, and the little-endian `sowt` that
// Apple's tools write), plus the two float codings, and refuses the rest rather than guessing.

#include "containers.hpp"
#include "cursor.hpp"

#include <cmath>

namespace keel::audiofile::detail {

namespace {

constexpr std::uint32_t kForm = fourcc("FORM");
constexpr std::uint32_t kAiff = fourcc("AIFF");
constexpr std::uint32_t kAifc = fourcc("AIFC");
constexpr std::uint32_t kComm = fourcc("COMM");
constexpr std::uint32_t kSsnd = fourcc("SSND");

/// AIFF-C compression types Keel reads. Everything else is a codec, not a spelling.
constexpr std::uint32_t kNone = fourcc("NONE"); ///< big-endian PCM, the AIFF default
constexpr std::uint32_t kSowt = fourcc("sowt"); ///< "twos" backwards: little-endian PCM
constexpr std::uint32_t kTwos = fourcc("twos"); ///< big-endian PCM, spelled out
constexpr std::uint32_t kFl32 = fourcc("fl32");
constexpr std::uint32_t kFL32 = fourcc("FL32");
constexpr std::uint32_t kFl64 = fourcc("fl64");
constexpr std::uint32_t kFL64 = fourcc("FL64");

[[nodiscard]] base::Error corrupt(const char* message) noexcept { return base::baseError(base::BaseError::Corrupt, message); }
[[nodiscard]] base::Error unsupported(const char* message) noexcept {
    return base::baseError(base::BaseError::Unsupported, message);
}

} // namespace

bool Cursor::extended80(double& out) noexcept {
    std::uint16_t exponent = 0;
    std::uint64_t mantissa = 0;
    if (!u16be(exponent) || !u64be(mantissa)) {
        return false;
    }
    const bool negative = (exponent & 0x8000u) != 0;
    const int unbiased = static_cast<int>(exponent & 0x7FFFu) - 16383;
    if ((exponent & 0x7FFFu) == 0x7FFFu || mantissa == 0) {
        out = 0.0; // an infinity, a NaN or a zero is not a sample rate
        return true;
    }
    // The explicit leading bit means the mantissa is the whole significand, scaled by 2^-63.
    const double value = std::ldexp(static_cast<double>(mantissa), unbiased - 63);
    out = !std::isfinite(value) || value <= 0.0 ? 0.0 : (negative ? -value : value);
    return true;
}

base::Result<Layout> readAiffHeader(std::span<const std::byte> bytes) {
    Cursor c(bytes);
    std::uint32_t form = 0;
    std::uint32_t formSize = 0;
    std::uint32_t kind = 0;
    if (!c.tag(form) || !c.u32be(formSize) || !c.tag(kind)) {
        return unsupported("not an AIFF file");
    }
    if (form != kForm || (kind != kAiff && kind != kAifc)) {
        return unsupported("not a FORM/AIFF file");
    }
    const bool aifc = kind == kAifc;

    bool haveComm = false;
    std::uint16_t channels = 0;
    std::uint32_t frames = 0;
    std::uint16_t bits = 0;
    double rate = 0.0;
    std::uint32_t compression = kNone;
    std::span<const std::byte> sound;
    bool haveSsnd = false;

    while (c.remaining() >= 8) {
        std::uint32_t id = 0;
        std::uint32_t declared = 0;
        if (!c.tag(id) || !c.u32be(declared)) {
            break;
        }
        const std::uint64_t usable = declared <= c.remaining() ? declared : c.remaining();
        std::span<const std::byte> body;
        if (!c.take(usable, body)) {
            break;
        }
        if (id == kComm) {
            Cursor m(body);
            if (!m.u16be(channels) || !m.u32be(frames) || !m.u16be(bits) || !m.extended80(rate)) {
                return corrupt("malformed AIFF common chunk");
            }
            if (aifc && !m.tag(compression)) {
                compression = kNone; // an AIFF-C common chunk without one reads as uncompressed
            }
            haveComm = true;
        } else if (id == kSsnd) {
            Cursor s(body);
            std::uint32_t offset = 0;
            std::uint32_t blockSize = 0;
            if (!s.u32be(offset) || !s.u32be(blockSize)) {
                return corrupt("malformed AIFF sound chunk");
            }
            // The offset is padding the writer left before the first frame.
            if (!s.skip(offset)) {
                return corrupt("AIFF sound chunk offset past its end");
            }
            std::span<const std::byte> rest;
            if (!s.take(s.remaining(), rest)) {
                return corrupt("malformed AIFF sound chunk");
            }
            sound = rest;
            haveSsnd = true;
        }
        if ((usable & 1u) != 0 && !c.skip(1)) {
            break;
        }
    }

    if (!haveComm) {
        return corrupt("AIFF file without a common chunk");
    }
    if (!haveSsnd) {
        return corrupt("AIFF file without a sound chunk");
    }
    if (channels == 0) {
        return corrupt("AIFF file with no channels");
    }
    if (!(rate > 0.0)) {
        return corrupt("AIFF file with no sample rate");
    }

    Layout layout;
    layout.info.container = Container::Aiff;
    layout.info.channels = channels;
    layout.info.sampleRate = rate;
    layout.info.bitsPerSample = bits;
    layout.littleEndian = compression == kSowt;
    if (compression == kNone || compression == kSowt || compression == kTwos) {
        // AIFF sizes a sample by whole bytes: 20-bit samples sit in three, as 24-bit ones do.
        if (bits == 0 || bits > 32) {
            return unsupported("AIFF depth Keel does not read");
        }
        layout.coding = Coding::PcmSigned;
        layout.info.sampleType = SampleType::PcmInteger;
        layout.bytesPerSample = (bits + 7u) / 8u;
    } else if (compression == kFl32 || compression == kFL32) {
        layout.coding = Coding::Float32;
        layout.info.sampleType = SampleType::Float;
        layout.bytesPerSample = 4;
        layout.info.bitsPerSample = 32;
    } else if (compression == kFl64 || compression == kFL64) {
        layout.coding = Coding::Float64;
        layout.info.sampleType = SampleType::Float;
        layout.bytesPerSample = 8;
        layout.info.bitsPerSample = 64;
    } else {
        return unsupported("AIFF-C compression Keel does not read");
    }

    const std::uint64_t frameBytes = static_cast<std::uint64_t>(layout.bytesPerSample) * channels;
    const std::uint64_t held = frameBytes == 0 ? 0 : sound.size() / frameBytes;
    // The common chunk states the count; the sound chunk is what is actually there, and a file
    // that promises more than it holds is read for what it holds.
    layout.info.frames = frames < held ? frames : held;
    layout.samples = sound;
    return layout;
}

} // namespace keel::audiofile::detail
