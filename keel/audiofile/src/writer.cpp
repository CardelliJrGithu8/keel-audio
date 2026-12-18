// Writing RIFF/WAVE (docs/AUDIO_FILES.md §8). The shape is worked out once and checked against what the
// header's 32- and 16-bit fields can hold before the file's bytes are allocated or the file is opened,
// and one routine encodes the samples for both the in-memory and the file path, so the two cannot
// disagree. The layouts follow the public specifications that section cites.

#include <keel/audiofile/writer.hpp>
#include <keel/audio/ops.hpp>
#include <keel/base/file.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace keel::audiofile {

namespace {

using base::BaseError;
using base::baseError;

// Keel builds for 64-bit targets only (keel/base/platform.hpp), so every file plain RIFF can hold has
// a size_t length.
static_assert(sizeof(std::size_t) >= sizeof(std::uint64_t), "the in-memory encode needs a 64-bit size_t");

constexpr std::uint16_t kTagPcm = 0x0001;
constexpr std::uint16_t kTagFloat = 0x0003;
constexpr std::uint16_t kTagExtensible = 0xFFFE;

/// KSDATAFORMAT_SUBTYPE_PCM and _IEEE_FLOAT are {0000000T-0000-0010-8000-00AA00389B71}: the format tag
/// T in the first two of the sixteen bytes as stored, then these fourteen.
constexpr std::array<std::uint8_t, 14> kSubFormatTail = {0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80,
                                                         0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};

/// SPEAKER_FRONT_CENTER, and SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT. More than two channels get no
/// bits at all, which assigns them no speaker positions (KSAUDIO_SPEAKER_DIRECTOUT).
constexpr std::uint32_t kMaskMono = 0x4;
constexpr std::uint32_t kMaskStereo = 0x3;

/// The most the RIFF size field holds. The whole file is that plus the RIFF chunk's own eight bytes.
constexpr std::uint64_t kRiffSizeMax = 0xFFFFFFFFull;
/// The widest frame the format chunk's 16-bit block alignment states.
constexpr std::uint64_t kFrameBytesMax = 0xFFFFull;

/// What the file writer encodes at a time: 64 KiB of samples, which is never less than one frame.
constexpr std::uint64_t kBlockBytes = 64u * 1024u;
static_assert(kBlockBytes >= kFrameBytesMax);

/// The dither's purpose tag in the hash, "DITH".
constexpr std::uint32_t kDitherPurpose = 0x44495448u;
constexpr std::uint64_t kGolden = 0x9E3779B97F4A7C15ull;

[[nodiscard]] base::Error invalid(const char* message) noexcept {
    return baseError(BaseError::InvalidArgument, message);
}
[[nodiscard]] base::Error capacity(const char* message) noexcept {
    return baseError(BaseError::Capacity, message);
}

constexpr const char* kNoChannels = "a WAVE file needs at least one channel";
constexpr const char* kTooWide = "a frame wider than a WAVE format chunk can state";
constexpr const char* kTooLong = "a WAVE file longer than plain RIFF holds (4 GiB)";

/// Everything the header states, worked out and checked before the file's bytes exist.
struct Layout {
    WaveCoding coding = WaveCoding::Pcm24;
    std::uint32_t channels = 0;
    std::uint32_t frames = 0;
    std::uint32_t sampleBytes = 0;
    std::uint32_t frameBytes = 0;
    std::uint16_t tag = kTagPcm;
    std::uint32_t formatBytes = 0; ///< the fmt chunk's body: 16, 18 or 40
    bool fact = false;
    std::uint64_t dataBytes = 0;   ///< the samples, without the pad byte
    std::uint64_t headerBytes = 0; ///< everything before the first sample
    std::uint64_t fileBytes = 0;   ///< header, samples and pad byte
};

[[nodiscard]] base::Result<Layout> layoutFor(std::uint64_t channels, std::uint64_t frames,
                                             WaveCoding coding) noexcept {
    if (coding != WaveCoding::Pcm16 && coding != WaveCoding::Pcm24 && coding != WaveCoding::Float32) {
        return invalid("a WAVE coding Keel does not write");
    }
    if (channels == 0) {
        return invalid(kNoChannels);
    }
    Layout layout;
    layout.coding = coding;
    layout.sampleBytes = coding == WaveCoding::Pcm16 ? 2u : coding == WaveCoding::Pcm24 ? 3u : 4u;
    // Checked before the product is formed, so that no channel count wraps it.
    if (channels > kFrameBytesMax / layout.sampleBytes) {
        return capacity(kTooWide);
    }
    layout.channels = static_cast<std::uint32_t>(channels);
    layout.frameBytes = layout.channels * layout.sampleBytes;

    // WAVE_FORMAT_EXTENSIBLE where plain WAVEFORMATEX cannot say it unambiguously: more than two
    // channels, or PCM wider than 16 bits. Every format but plain PCM carries a fact chunk.
    const bool extensible = layout.channels > 2 || coding == WaveCoding::Pcm24;
    layout.tag = extensible ? kTagExtensible : coding == WaveCoding::Float32 ? kTagFloat : kTagPcm;
    layout.formatBytes = extensible ? 40u : coding == WaveCoding::Float32 ? 18u : 16u;
    layout.fact = layout.tag != kTagPcm;
    layout.headerBytes = 12u + 8u + layout.formatBytes + (layout.fact ? 12u : 0u) + 8u;

    // The RIFF size is the file less its first eight bytes, pad byte counted, in 32 bits. The frame
    // count is checked before it is multiplied, so no count a caller passes wraps the product either.
    const std::uint64_t room = kRiffSizeMax + 8u - layout.headerBytes;
    if (frames > room / layout.frameBytes) {
        return capacity(kTooLong);
    }
    layout.dataBytes = frames * layout.frameBytes;
    const std::uint64_t padded = layout.dataBytes + (layout.dataBytes & 1u);
    if (padded > room) {
        return capacity(kTooLong);
    }
    layout.frames = static_cast<std::uint32_t>(frames); // under 2^31: a frame is at least two bytes
    layout.fileBytes = layout.headerBytes + padded;
    return layout;
}

/// The rate as WAVE states it, a whole number of hertz in 32 bits.
[[nodiscard]] base::Result<std::uint32_t> wholeHertz(double sampleRate) noexcept {
    // Written so that NaN is refused too: every comparison with it is false.
    if (!(sampleRate >= 0.5 && sampleRate < 4294967295.5)) {
        return invalid("a WAVE sample rate must round to between 1 and 2^32 - 1 hertz");
    }
    return static_cast<std::uint32_t>(std::round(sampleRate));
}

/// The samples, one pointer per channel and a frame count, whichever way they came in.
struct Source {
    std::vector<const float*> channels;
    std::uint64_t frames = 0;
};

[[nodiscard]] base::Result<Source> sourceOf(std::span<const std::span<const float>> channels) {
    if (channels.empty()) {
        return invalid(kNoChannels);
    }
    if (channels.size() > kFrameBytesMax) {
        return capacity(kTooWide);
    }
    Source source;
    source.frames = channels.front().size();
    source.channels.reserve(channels.size());
    for (const std::span<const float>& channel : channels) {
        if (channel.size() != source.frames) {
            return invalid("WAVE channels of different lengths");
        }
        source.channels.push_back(channel.data());
    }
    return source;
}

[[nodiscard]] base::Result<Source> sourceOf(audio::View<const float> samples) {
    if (samples.numChannels() == 0) {
        return invalid(kNoChannels);
    }
    if (samples.numChannels() > kFrameBytesMax) {
        return capacity(kTooWide);
    }
    const bool reads = samples.numFrames() > 0;
    if (reads && samples.channelPointers() == nullptr) {
        return invalid("a view with frames and no channel table");
    }
    Source source;
    source.frames = samples.numFrames();
    source.channels.reserve(samples.numChannels());
    for (std::uint32_t c = 0; c < samples.numChannels(); ++c) {
        if (!reads) {
            source.channels.push_back(nullptr);
            continue;
        }
        if (samples.channelPointers()[c] == nullptr) {
            return invalid("a view with frames and a null channel");
        }
        source.channels.push_back(samples.data(c));
    }
    return source;
}

/// What one encode needs besides the samples: the checked layout and the rate.
struct Plan {
    Layout layout;
    std::uint32_t rate = 0;
};

[[nodiscard]] base::Result<Plan> planFor(const Source& source, double sampleRate,
                                         const WaveOptions& options) noexcept {
    if (options.dither != Dither::None && options.dither != Dither::Triangular) {
        return invalid("a WAVE dither Keel does not know");
    }
    auto rate = wholeHertz(sampleRate);
    KEEL_TRY(rate);
    auto layout = layoutFor(source.channels.size(), source.frames, options.coding);
    KEEL_TRY(layout);
    if (std::uint64_t{rate.value()} * layout.value().frameBytes > kRiffSizeMax) {
        return capacity("a WAVE byte rate past the 32 bits its field holds");
    }
    return Plan{layout.value(), rate.value()};
}

/// SplitMix64's finaliser (Stafford's variant 13): a bijection on 64 bits in which every input bit
/// reaches every output bit.
[[nodiscard]] constexpr std::uint64_t mix(std::uint64_t z) noexcept {
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

/// The dither added to one sample, in steps: the difference of two independent draws uniform on
/// [0, 1), the halves of one hash, which is triangular on (-1, 1). The hash is dsp::Rng::derive(seed,
/// channel, frame, "DITH") written out - the same finaliser, constants and chain as keel/dsp/rng.hpp,
/// which audiofile does not depend on - so the noise is a pure function of the seed, the channel and
/// the frame, and a file written a block at a time carries the same noise as the same file encoded
/// whole.
[[nodiscard]] double triangular(std::uint64_t seed, std::uint32_t channel, std::uint64_t frame) noexcept {
    std::uint64_t h = mix(seed ^ kGolden);
    h = mix(h ^ ((static_cast<std::uint64_t>(channel) << 32) | kDitherPurpose));
    h = mix(h ^ frame);
    h = mix(h + kGolden);
    const double first = static_cast<double>(h >> 32) * 0x1p-32;
    const double second = static_cast<double>(h & 0xFFFFFFFFull) * 0x1p-32;
    return first - second;
}

void putLe(std::byte*& out, std::uint32_t value, std::uint32_t bytes) noexcept {
    for (std::uint32_t i = 0; i < bytes; ++i) {
        *out++ = static_cast<std::byte>((value >> (8u * i)) & 0xFFu);
    }
}

void putTag(std::byte*& out, const char (&tag)[5]) noexcept {
    for (int i = 0; i < 4; ++i) {
        *out++ = static_cast<std::byte>(tag[i]);
    }
}

/// The header - RIFF, fmt, fact when the format is not plain PCM, and the data chunk's own eight bytes
/// - into `out`, which holds layout.headerBytes (at most 80).
void writeHeader(const Layout& layout, std::uint32_t rate, std::byte* out) noexcept {
    putTag(out, "RIFF");
    putLe(out, static_cast<std::uint32_t>(layout.fileBytes - 8u), 4);
    putTag(out, "WAVE");

    putTag(out, "fmt ");
    putLe(out, layout.formatBytes, 4);
    putLe(out, layout.tag, 2);
    putLe(out, layout.channels, 2);
    putLe(out, rate, 4);
    putLe(out, rate * layout.frameBytes, 4); // checked against 32 bits by planFor
    putLe(out, layout.frameBytes, 2);
    putLe(out, layout.sampleBytes * 8u, 2);
    if (layout.tag == kTagFloat) {
        putLe(out, 0, 2); // cbSize: every format but PCM states its extension, here of no bytes
    } else if (layout.tag == kTagExtensible) {
        putLe(out, 22, 2);                      // cbSize
        putLe(out, layout.sampleBytes * 8u, 2); // valid bits: the whole container
        putLe(out, layout.channels == 1 ? kMaskMono : layout.channels == 2 ? kMaskStereo : 0u, 4);
        putLe(out, layout.coding == WaveCoding::Float32 ? kTagFloat : kTagPcm, 2);
        for (const std::uint8_t byte : kSubFormatTail) {
            *out++ = static_cast<std::byte>(byte);
        }
    }

    if (layout.fact) {
        putTag(out, "fact");
        putLe(out, 4, 4);
        putLe(out, layout.frames, 4); // the samples per channel
    }

    putTag(out, "data");
    putLe(out, static_cast<std::uint32_t>(layout.dataBytes), 4);
}

/// Frames [first, first + count) of `source`, interleaved and little-endian, into `out`, which holds
/// count * layout.frameBytes bytes.
void encodeFrames(const Layout& layout, const Source& source, const WaveOptions& options, std::uint32_t first,
                  std::uint32_t count, std::byte* out) noexcept {
    const std::uint32_t end = first + count;
    if (layout.coding == WaveCoding::Float32) {
        for (std::uint32_t f = first; f < end; ++f) {
            for (std::uint32_t c = 0; c < layout.channels; ++c) {
                const float sample = source.channels[c][f];
                std::uint32_t bits = 0; // +0 for a NaN or an infinity
                if (std::isfinite(sample)) {
                    std::memcpy(&bits, &sample, sizeof(bits));
                }
                putLe(out, bits, 4);
            }
        }
        return;
    }
    const double full = layout.coding == WaveCoding::Pcm16 ? 32768.0 : 8388608.0;
    const bool dithered = options.dither == Dither::Triangular;
    for (std::uint32_t f = first; f < end; ++f) {
        for (std::uint32_t c = 0; c < layout.channels; ++c) {
            const double dither = dithered ? triangular(options.ditherSeed, c, f) : 0.0;
            // The rule in writer.hpp is keel/audio's, so a file and a device carry the same code
            // (audio::integerCode; docs/AUDIO_FILES.md section 8).
            const std::int32_t code = audio::integerCode(source.channels[c][f], full, dither);
            putLe(out, static_cast<std::uint32_t>(code), layout.sampleBytes);
        }
    }
}

[[nodiscard]] base::Result<std::vector<std::byte>> encodeWhole(const Source& source, double sampleRate,
                                                               const WaveOptions& options) {
    auto plan = planFor(source, sampleRate, options);
    KEEL_TRY(plan);
    const Layout& layout = plan.value().layout;
    // Zeroed, so the pad byte, where there is one, is already in place.
    std::vector<std::byte> bytes(static_cast<std::size_t>(layout.fileBytes));
    writeHeader(layout, plan.value().rate, bytes.data());
    encodeFrames(layout, source, options, 0, layout.frames,
                 bytes.data() + static_cast<std::size_t>(layout.headerBytes));
    return bytes;
}

[[nodiscard]] base::Status writeBody(base::File& file, const Plan& plan, const Source& source,
                                     const WaveOptions& options) {
    const Layout& layout = plan.layout;
    std::array<std::byte, 80> header{};
    writeHeader(layout, plan.rate, header.data());
    KEEL_TRY(
        file.write(std::span<const std::byte>(header.data(), static_cast<std::size_t>(layout.headerBytes))));

    const auto blockFrames = static_cast<std::uint32_t>(kBlockBytes / layout.frameBytes);
    std::vector<std::byte> block(static_cast<std::size_t>(blockFrames) * layout.frameBytes);
    for (std::uint32_t first = 0; first < layout.frames; first += blockFrames) {
        const std::uint32_t count = std::min(blockFrames, layout.frames - first);
        encodeFrames(layout, source, options, first, count, block.data());
        KEEL_TRY(file.write(
            std::span<const std::byte>(block.data(), static_cast<std::size_t>(count) * layout.frameBytes)));
    }
    if ((layout.dataBytes & 1u) != 0) {
        const std::byte pad{0};
        KEEL_TRY(file.write(std::span<const std::byte>(&pad, 1)));
    }
    return file.flush();
}

[[nodiscard]] base::Status writeWhole(const base::NonRealtime& nrt, const char* path, const Source& source,
                                      double sampleRate, const WaveOptions& options) {
    auto plan = planFor(source, sampleRate, options);
    KEEL_TRY(plan);
    base::File file;
    KEEL_TRY(file.open(nrt, path, base::File::Mode::Write));
    const base::Status written = writeBody(file, plan.value(), source, options);
    if (!written.ok()) {
        // The header already promises samples that never came, and a reader would take the file for a
        // recording cut short. No file is better than that one.
        file.close();
        static_cast<void>(base::removeFile(nrt, path));
    }
    return written;
}

} // namespace

base::Result<std::uint64_t> waveFileBytes(std::uint32_t channels, std::uint64_t frames,
                                          WaveCoding coding) noexcept {
    auto layout = layoutFor(channels, frames, coding);
    KEEL_TRY(layout);
    return layout.value().fileBytes;
}

base::Result<std::vector<std::byte>> encodeWave(const base::NonRealtime& /*nrt*/,
                                                std::span<const std::span<const float>> channels,
                                                double sampleRate, const WaveOptions& options) {
    auto source = sourceOf(channels);
    KEEL_TRY(source);
    return encodeWhole(source.value(), sampleRate, options);
}

base::Result<std::vector<std::byte>> encodeWave(const base::NonRealtime& /*nrt*/,
                                                audio::View<const float> samples, double sampleRate,
                                                const WaveOptions& options) {
    auto source = sourceOf(samples);
    KEEL_TRY(source);
    return encodeWhole(source.value(), sampleRate, options);
}

base::Status writeWaveFile(const base::NonRealtime& nrt, const char* path,
                           std::span<const std::span<const float>> channels, double sampleRate,
                           const WaveOptions& options) {
    auto source = sourceOf(channels);
    KEEL_TRY(source);
    return writeWhole(nrt, path, source.value(), sampleRate, options);
}

base::Status writeWaveFile(const base::NonRealtime& nrt, const char* path, audio::View<const float> samples,
                           double sampleRate, const WaveOptions& options) {
    auto source = sourceOf(samples);
    KEEL_TRY(source);
    return writeWhole(nrt, path, source.value(), sampleRate, options);
}

} // namespace keel::audiofile
