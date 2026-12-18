// The reader's front door: sniff a container, read its header, check what it asks for against the
// limits, and only then allocate and convert (docs/AUDIO_FILES.md). The order matters: nothing is
// allocated on the strength of a number a file made up. A compressed container goes to the
// operating system instead, from its file ("Compressed audio through the operating system" there),
// and never from bytes in memory.

#include "containers.hpp"
#include "cursor.hpp"

#include <keel/base/file.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>

namespace keel::audiofile {

namespace {

using detail::Coding;
using detail::Layout;

[[nodiscard]] base::Error unsupported(const char* message) noexcept {
    return base::baseError(base::BaseError::Unsupported, message);
}
[[nodiscard]] base::Error capacity(const char* message) noexcept {
    return base::baseError(base::BaseError::Capacity, message);
}

constexpr const char* kFromAFile =
    "compressed audio is decoded by the operating system, from a file: use inspectFile or decodeFile";

/// One sample of `bytes` bytes, most or least significant byte first, as a signed integer. The
/// value is sign-extended from the width it was stored in, which is also what left-justified
/// samples (AIFF's 20-bit in three bytes) mean.
[[nodiscard]] std::int32_t signedSample(const std::byte* p, std::uint32_t bytes, bool littleEndian) noexcept {
    std::uint32_t raw = 0;
    for (std::uint32_t i = 0; i < bytes; ++i) {
        const auto byte = static_cast<std::uint32_t>(static_cast<std::uint8_t>(p[littleEndian ? bytes - 1 - i : i]));
        raw = (raw << 8) | byte;
    }
    const std::uint32_t bits = bytes * 8u;
    if (bits < 32u) {
        const std::uint32_t sign = 1u << (bits - 1u);
        if ((raw & sign) != 0) {
            raw |= ~((1u << bits) - 1u); // sign-extend into the unused high bits
        }
    }
    return static_cast<std::int32_t>(raw);
}

[[nodiscard]] float readFloat32(const std::byte* p, bool littleEndian) noexcept {
    std::uint32_t raw = 0;
    for (std::uint32_t i = 0; i < 4; ++i) {
        const auto byte = static_cast<std::uint32_t>(static_cast<std::uint8_t>(p[littleEndian ? 3 - i : i]));
        raw = (raw << 8) | byte;
    }
    float value = 0.0f;
    std::memcpy(&value, &raw, sizeof(value));
    return value;
}

[[nodiscard]] double readFloat64(const std::byte* p, bool littleEndian) noexcept {
    std::uint64_t raw = 0;
    for (std::uint32_t i = 0; i < 8; ++i) {
        const auto byte = static_cast<std::uint64_t>(static_cast<std::uint8_t>(p[littleEndian ? 7 - i : i]));
        raw = (raw << 8) | byte;
    }
    double value = 0.0;
    std::memcpy(&value, &raw, sizeof(value));
    return value;
}

} // namespace

namespace detail {

void convertSamples(const Layout& layout, audio::View<float> out) noexcept {
    const std::uint32_t channels = out.numChannels();
    const std::uint32_t frames = out.numFrames();
    if (channels == 0 || frames == 0 || layout.bytesPerSample == 0) {
        return;
    }
    const std::byte* base = layout.samples.data();
    const std::size_t frameBytes = static_cast<std::size_t>(layout.bytesPerSample) * channels;
    // Full-scale negative is -1.0, the same convention as the audio module's own kernels.
    const float scale = 1.0f / static_cast<float>(std::ldexp(1.0, static_cast<int>(layout.bytesPerSample * 8u) - 1));
    for (std::uint32_t f = 0; f < frames; ++f) {
        const std::byte* frame = base + static_cast<std::size_t>(f) * frameBytes;
        for (std::uint32_t c = 0; c < channels; ++c) {
            const std::byte* p = frame + static_cast<std::size_t>(c) * layout.bytesPerSample;
            float value = 0.0f;
            switch (layout.coding) {
            case Coding::PcmSigned:
                value = static_cast<float>(signedSample(p, layout.bytesPerSample, layout.littleEndian)) * scale;
                break;
            case Coding::PcmUnsigned:
                // 8-bit WAVE is offset by half its range and has no other spelling.
                value = (static_cast<float>(static_cast<std::uint8_t>(*p)) - 128.0f) / 128.0f;
                break;
            case Coding::Float32:
                value = readFloat32(p, layout.littleEndian);
                break;
            case Coding::Float64:
                value = static_cast<float>(readFloat64(p, layout.littleEndian));
                break;
            }
            out.at(c, f) = value;
        }
    }
}

namespace {

[[nodiscard]] std::uint8_t byteAt(std::span<const std::byte> bytes, std::size_t at) noexcept {
    return static_cast<std::uint8_t>(bytes[at]);
}

/// What an MPEG audio layer III frame header says about its frame (ISO/IEC 11172-3 and 13818-3,
/// with the MPEG 2.5 extension for the lowest rates). A header is four bytes.
struct MpegFrame {
    std::uint32_t bytes = 0;  ///< the whole frame, header included; zero when this is no header
    std::uint8_t version = 0; ///< the two version bits: 0 MPEG 2.5, 2 MPEG-2, 3 MPEG-1
    std::uint8_t rate = 0;    ///< the two sample-rate bits
};

[[nodiscard]] MpegFrame mpegFrame(std::span<const std::byte> bytes) noexcept {
    MpegFrame frame;
    if (bytes.size() < 4 || byteAt(bytes, 0) != 0xFF || (byteAt(bytes, 1) & 0xE0u) != 0xE0u) {
        return frame; // not the eleven sync bits
    }
    const auto version = static_cast<std::uint8_t>((byteAt(bytes, 1) >> 3) & 3u);
    const auto layer = static_cast<std::uint8_t>((byteAt(bytes, 1) >> 1) & 3u);
    const auto bitrate = static_cast<std::uint8_t>(byteAt(bytes, 2) >> 4);
    const auto rate = static_cast<std::uint8_t>((byteAt(bytes, 2) >> 2) & 3u);
    const auto padding = static_cast<std::uint32_t>((byteAt(bytes, 2) >> 1) & 1u);
    const auto emphasis = static_cast<std::uint8_t>(byteAt(bytes, 3) & 3u);
    // Layer III only (bits 01). Version 01, rate 11 and emphasis 10 are reserved; bitrate 0 is the
    // free format, whose frame length no header states, and 15 is forbidden.
    if (version == 1 || layer != 1 || bitrate == 0 || bitrate == 15 || rate == 3 || emphasis == 2) {
        return frame;
    }
    // Kilobits per second by bitrate index, and MPEG-1's rates, which MPEG-2 halves and 2.5 quarters.
    constexpr std::uint32_t kMpeg1Kbps[15] = {0,   32,  40,  48,  56,  64,  80, 96,
                                              112, 128, 160, 192, 224, 256, 320};
    constexpr std::uint32_t kMpeg2Kbps[15] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};
    constexpr std::uint32_t kMpeg1Rates[3] = {44100, 48000, 32000};
    const std::uint32_t hertz = kMpeg1Rates[rate] >> (version == 3 ? 0 : version == 2 ? 1 : 2);
    const std::uint32_t kbps = version == 3 ? kMpeg1Kbps[bitrate] : kMpeg2Kbps[bitrate];
    // A layer III frame holds 1152 samples in MPEG-1 and 576 in the others, so it is 1152 / 8 = 144
    // (or 72) bytes per bit per second of bitrate, over the sample rate, plus the padding byte.
    frame.bytes = (version == 3 ? 144000u : 72000u) * kbps / hertz + padding;
    frame.version = version;
    frame.rate = rate;
    return frame;
}

/// What an ADTS header says about its AAC frame (ISO/IEC 13818-7 and 14496-3): seven bytes, nine
/// with a CRC.
struct AdtsFrame {
    std::uint32_t bytes = 0; ///< the whole frame, header included; zero when this is no header
    std::uint8_t rate = 0;   ///< the sampling-frequency index
};

[[nodiscard]] AdtsFrame adtsFrame(std::span<const std::byte> bytes) noexcept {
    AdtsFrame frame;
    // Twelve sync bits, the MPEG version bit, then a layer of 00, which is what tells ADTS from MPEG audio.
    if (bytes.size() < 7 || byteAt(bytes, 0) != 0xFF || (byteAt(bytes, 1) & 0xF6u) != 0xF0u) {
        return frame;
    }
    const auto rate = static_cast<std::uint8_t>((byteAt(bytes, 2) >> 2) & 0x0Fu);
    const std::uint32_t length = ((static_cast<std::uint32_t>(byteAt(bytes, 3)) & 3u) << 11) |
                                 (static_cast<std::uint32_t>(byteAt(bytes, 4)) << 3) |
                                 (static_cast<std::uint32_t>(byteAt(bytes, 5)) >> 5);
    // With protection_absent clear, a CRC follows the seven header bytes.
    const std::uint32_t header = (byteAt(bytes, 1) & 1u) != 0 ? 7u : 9u;
    if (rate > 12 || length <= header) {
        return frame; // indices 13 and 14 are reserved and 15 is escaped, which ADTS cannot carry
    }
    frame.bytes = length;
    frame.rate = rate;
    return frame;
}

/// A frame header is believed when the header where its frame ends agrees with it, or when the
/// bytes end before that: sniff answers from what it was given.
[[nodiscard]] bool looksLikeMp3(std::span<const std::byte> bytes) noexcept {
    const MpegFrame first = mpegFrame(bytes);
    if (first.bytes == 0) {
        return false;
    }
    if (bytes.size() < static_cast<std::size_t>(first.bytes) + 4) {
        return true;
    }
    const MpegFrame next = mpegFrame(bytes.subspan(first.bytes));
    return next.bytes != 0 && next.version == first.version && next.rate == first.rate;
}

[[nodiscard]] bool looksLikeAdts(std::span<const std::byte> bytes) noexcept {
    const AdtsFrame first = adtsFrame(bytes);
    if (first.bytes == 0) {
        return false;
    }
    if (bytes.size() < static_cast<std::size_t>(first.bytes) + 7) {
        return true;
    }
    const AdtsFrame next = adtsFrame(bytes.subspan(first.bytes));
    return next.bytes != 0 && next.rate == first.rate;
}

/// The ASF header object's GUID, {75B22630-668E-11CF-A6D9-00AA0062CE6C}, as a file stores it: its
/// first three fields little-endian.
constexpr std::uint8_t kAsfHeader[16] = {0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
                                         0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C};

std::atomic<std::uint64_t> gSystemEntries{0};

} // namespace

std::uint64_t id3TagBytes(std::span<const std::byte> bytes) noexcept {
    if (bytes.size() < 10 || byteAt(bytes, 0) != 'I' || byteAt(bytes, 1) != 'D' || byteAt(bytes, 2) != '3') {
        return 0;
    }
    const std::uint8_t major = byteAt(bytes, 3);
    if (major < 2 || major > 4 || byteAt(bytes, 4) == 0xFF) {
        return 0; // versions 2.2 to 2.4; a revision of 0xFF is forbidden
    }
    // The size is "syncsafe": 28 bits in four bytes of seven, so no byte of it looks like a sync.
    std::uint64_t size = 0;
    for (std::size_t i = 6; i < 10; ++i) {
        if ((byteAt(bytes, i) & 0x80u) != 0) {
            return 0;
        }
        size = (size << 7) | byteAt(bytes, i);
    }
    const bool footer = major == 4 && (byteAt(bytes, 5) & 0x10u) != 0;
    return 10u + size + (footer ? 10u : 0u);
}

Container afterId3Tag(std::span<const std::byte> bytes) noexcept {
    if (bytes.size() >= 4 && byteAt(bytes, 0) == 'f' && byteAt(bytes, 1) == 'L' && byteAt(bytes, 2) == 'a' &&
        byteAt(bytes, 3) == 'C') {
        return Container::Flac;
    }
    return looksLikeAdts(bytes) ? Container::Adts : Container::Mp3;
}

void countSystemEntry() noexcept { gSystemEntries.fetch_add(1, std::memory_order_relaxed); }

std::uint64_t systemEntries() noexcept { return gSystemEntries.load(std::memory_order_relaxed); }

} // namespace detail

Container sniff(std::span<const std::byte> bytes) noexcept {
    if (bytes.size() < 12) {
        return Container::Unknown;
    }
    detail::Cursor c(bytes);
    std::uint32_t first = 0;
    std::uint32_t size = 0;
    std::uint32_t kind = 0;
    if (!c.tag(first) || !c.u32le(size) || !c.tag(kind)) {
        return Container::Unknown;
    }
    if ((first == detail::fourcc("RIFF") || first == detail::fourcc("RF64")) && kind == detail::fourcc("WAVE")) {
        return Container::Wave;
    }
    if (first == detail::fourcc("FORM") && (kind == detail::fourcc("AIFF") || kind == detail::fourcc("AIFC"))) {
        return Container::Aiff;
    }
    if (first == detail::fourcc("fLaC")) {
        return Container::Flac;
    }
    if (bytes.size() >= sizeof(detail::kAsfHeader) &&
        std::memcmp(bytes.data(), detail::kAsfHeader, sizeof(detail::kAsfHeader)) == 0) {
        return Container::Asf;
    }
    // An ISO base media file opens with its file-type box: a big-endian size, `ftyp`, a major brand,
    // a minor version and whole four-byte brands after them.
    detail::Cursor box(bytes);
    std::uint32_t boxSize = 0;
    std::uint32_t boxType = 0;
    if (box.u32be(boxSize) && box.tag(boxType) && boxType == detail::fourcc("ftyp") && boxSize >= 16 &&
        boxSize % 4 == 0) {
        return Container::Mpeg4;
    }
    if (const std::uint64_t tag = detail::id3TagBytes(bytes); tag > 0) {
        return tag < bytes.size() ? detail::afterId3Tag(bytes.subspan(static_cast<std::size_t>(tag)))
                                  : Container::Mp3;
    }
    if (detail::looksLikeMp3(bytes)) {
        return Container::Mp3;
    }
    if (detail::looksLikeAdts(bytes)) {
        return Container::Adts;
    }
    return Container::Unknown;
}

base::Result<Info> inspect(std::span<const std::byte> bytes) {
    switch (sniff(bytes)) {
    case Container::Wave: {
        auto layout = detail::readWaveHeader(bytes);
        KEEL_TRY(layout);
        return layout.value().info;
    }
    case Container::Aiff: {
        auto layout = detail::readAiffHeader(bytes);
        KEEL_TRY(layout);
        return layout.value().info;
    }
    case Container::Flac:
        return detail::readFlacInfo(bytes);
    case Container::Mp3:
    case Container::Adts:
    case Container::Mpeg4:
    case Container::Asf:
        return unsupported(kFromAFile);
    case Container::Unknown:
        break;
    }
    return unsupported("not an audio container Keel reads");
}

namespace {

/// What the header asked for, against what the caller allows. Checked before anything is allocated.
[[nodiscard]] base::Status checkLimits(const Info& info, const Limits& limits) noexcept {
    if (info.channels == 0 || info.sampleRate <= 0.0) {
        return base::baseError(base::BaseError::Corrupt, "audio file with no channels or no rate");
    }
    if (info.channels > limits.maxChannels) {
        return capacity("audio file with more channels than allowed");
    }
    if (info.frames > limits.maxFrames || info.frames > kFrameCeiling) {
        return capacity("audio file longer than allowed");
    }
    if (info.frames > limits.maxSamples / info.channels) {
        return capacity("audio file with more samples than allowed");
    }
    return {};
}

} // namespace

base::Result<Clip> decode(const base::NonRealtime& nrt, std::span<const std::byte> bytes, const Limits& limits) {
    const Container container = sniff(bytes);
    if (container == Container::Flac) {
        return detail::decodeFlac(nrt, bytes, limits);
    }
    if (needsSystemCodecs(container)) {
        // Never handed to the operating system from memory: that keeps the fuzzer, which calls this
        // on arbitrary bytes, out of codecs that are not Keel's to fuzz.
        return unsupported(kFromAFile);
    }
    base::Result<Layout> read = container == Container::Wave  ? detail::readWaveHeader(bytes)
                                : container == Container::Aiff ? detail::readAiffHeader(bytes)
                                                               : base::Result<Layout>(unsupported("not an audio container Keel reads"));
    KEEL_TRY(read);
    const Layout& layout = read.value();
    KEEL_TRY(checkLimits(layout.info, limits));

    Clip clip;
    clip.sampleRate = layout.info.sampleRate;
    clip.source = layout.info;
    const auto frames = static_cast<std::uint32_t>(layout.info.frames);
    clip.samples = audio::Buffer<float>(nrt, layout.info.channels, frames);
    if (frames > 0 && !clip.samples.valid()) {
        return base::baseError(base::BaseError::OutOfMemory, "no room for the decoded audio");
    }
    clip.samples.clear();
    detail::convertSamples(layout, clip.samples.view());
    return clip;
}

namespace {

/// How much of a file is read to tell what it is: every magic, and an ID3v2 tag unless it carries
/// a large picture, in which case the bytes where the tag ends are read on their own.
constexpr std::size_t kHeadBytes = std::size_t{64} << 10;

/// A file opened for reading: its size checked against the caller's cap, its first bytes read and
/// sniffed. The rest is read only for the containers Keel parses itself.
struct OpenFile {
    base::File file;
    std::uint64_t size = 0;
    std::vector<std::byte> bytes; ///< the head, and after readRest the whole file
    Container container = Container::Unknown;
};

/// Reads until `out` is full or the file ends: how many bytes that was.
[[nodiscard]] base::Result<std::size_t> readFully(base::File& file, std::span<std::byte> out) {
    std::size_t total = 0;
    while (total < out.size()) {
        auto got = file.read(out.subspan(total));
        KEEL_TRY(got);
        if (got.value() == 0) {
            break;
        }
        total += got.value();
    }
    return total;
}

/// Opens a file, refusing one longer than the caller allows before anything is read.
[[nodiscard]] base::Result<OpenFile> openFile(const base::NonRealtime& nrt, const char* path,
                                              std::uint64_t maxBytes) {
    OpenFile open;
    KEEL_TRY(open.file.open(nrt, path, base::File::Mode::Read));
    auto size = open.file.size();
    KEEL_TRY(size);
    if (size.value() > maxBytes) {
        return capacity("audio file larger than allowed");
    }
    open.size = size.value();
    open.bytes.resize(static_cast<std::size_t>(std::min<std::uint64_t>(open.size, kHeadBytes)));
    auto got = readFully(open.file, open.bytes);
    KEEL_TRY(got);
    open.bytes.resize(got.value());
    open.container = sniff(open.bytes);
    // An ID3v2 tag that runs past the head: what the stream after it begins with decides the kind.
    const std::uint64_t tag = detail::id3TagBytes(open.bytes);
    if (open.container == Container::Mp3 && tag > 0 && tag + 16 > open.bytes.size() && tag < open.size) {
        std::array<std::byte, 16> after{};
        KEEL_TRY(open.file.seek(tag));
        auto read = readFully(open.file, after);
        KEEL_TRY(read);
        open.container = detail::afterId3Tag(std::span<const std::byte>(after).first(read.value()));
    }
    return open;
}

/// Reads the rest of an opened file after its head, for the parsers that want all of it.
[[nodiscard]] base::Status readRest(OpenFile& open) {
    const std::size_t head = open.bytes.size();
    open.bytes.resize(static_cast<std::size_t>(open.size));
    KEEL_TRY(open.file.seek(head));
    auto got = readFully(open.file, std::span<std::byte>(open.bytes).subspan(head));
    KEEL_TRY(got);
    open.bytes.resize(head + got.value());
    return {};
}

} // namespace

base::Result<Info> inspectFile(const base::NonRealtime& nrt, const char* path) {
    // A header is small, but the file still has to be read to find its chunks; the default cap
    // keeps a wrong path from pulling in something enormous.
    auto open = openFile(nrt, path, Limits{}.maxFileBytes);
    KEEL_TRY(open);
    if (needsSystemCodecs(open.value().container)) {
        open.value().file.close();
        return detail::inspectWithSystem(nrt, path, open.value().container);
    }
    KEEL_TRY(readRest(open.value()));
    return inspect(open.value().bytes);
}

base::Result<Clip> decodeFile(const base::NonRealtime& nrt, const char* path, const Limits& limits) {
    auto open = openFile(nrt, path, limits.maxFileBytes);
    KEEL_TRY(open);
    if (needsSystemCodecs(open.value().container)) {
        open.value().file.close();
        return detail::decodeWithSystem(nrt, path, open.value().container, limits);
    }
    KEEL_TRY(readRest(open.value()));
    return decode(nrt, open.value().bytes, limits);
}

} // namespace keel::audiofile
