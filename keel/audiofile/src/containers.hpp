#pragma once

#include <keel/audiofile/reader.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

// What the container parsers agree on. Each one reads a header into a Layout, which says where the
// samples are and how to read one; the shared sample conversion then turns them into float. FLAC is
// the exception: it is decoded by the vendored library in one go, so it has no Layout. So are the
// compressed containers, which the operating system decodes from a file (src/windows, src/posix).

namespace keel::audiofile::detail {

/// How one sample is spelled in a file's data block.
enum class Coding : std::uint8_t {
    PcmSigned,   ///< two's complement, 16, 24 or 32 bit
    PcmUnsigned, ///< 8-bit WAVE, biased by 128
    Float32,
    Float64,
};

/// Where a container's samples are and how to read them: enough to turn the bytes into float
/// without looking at the container again.
struct Layout {
    Info info;
    std::span<const std::byte> samples; ///< the data block, already bounds-checked
    Coding coding = Coding::PcmSigned;
    std::uint32_t bytesPerSample = 0;
    bool littleEndian = true;
};

/// Reads a RIFF/WAVE or RF64 header. Errors: Unsupported, Corrupt.
[[nodiscard]] base::Result<Layout> readWaveHeader(std::span<const std::byte> bytes);
/// Reads a FORM/AIFF or FORM/AIFC header. Errors: Unsupported, Corrupt.
[[nodiscard]] base::Result<Layout> readAiffHeader(std::span<const std::byte> bytes);

/// De-interleaves a layout's samples into `out`, which the caller sized from `layout.info`.
void convertSamples(const Layout& layout, audio::View<float> out) noexcept;

/// FLAC, through the vendored decoder.
[[nodiscard]] base::Result<Info> readFlacInfo(std::span<const std::byte> bytes);
[[nodiscard]] base::Result<Clip> decodeFlac(const base::NonRealtime& nrt, std::span<const std::byte> bytes,
                                            const Limits& limits);

/// The bytes an ID3v2 tag at the start of `bytes` takes, its header and any footer included, or
/// zero when they do not begin with one. Reads the ten-byte header and nothing else.
[[nodiscard]] std::uint64_t id3TagBytes(std::span<const std::byte> bytes) noexcept;
/// Which stream begins with `bytes`, the first bytes after an ID3v2 tag: FLAC, ADTS, or else MP3,
/// which is what such a tag is written in front of and whose decoder finds its first frame itself.
[[nodiscard]] Container afterId3Tag(std::span<const std::byte> bytes) noexcept;

/// A compressed container, read by the operating system from the file at `path` (UTF-8), which
/// sniff found to be `container`. Media Foundation on Windows (src/windows); Unsupported elsewhere
/// (src/posix). The caller has already checked the file's size against its limits.
[[nodiscard]] base::Result<Info> inspectWithSystem(const base::NonRealtime& nrt, const char* path,
                                                   Container container);
[[nodiscard]] base::Result<Clip> decodeWithSystem(const base::NonRealtime& nrt, const char* path,
                                                  Container container, const Limits& limits);

/// Every entry into the system decoder is counted, so that a test can show the in-memory entry
/// points never make one, which is what keeps the fuzzer out of the operating system's codecs.
void countSystemEntry() noexcept;
[[nodiscard]] std::uint64_t systemEntries() noexcept;

/// For tests: the system decoder loads its libraries under these names instead of the real ones
/// until it is called again with nulls, which restores them. A name that does not exist stands in
/// for a Windows without Media Foundation, and a library without its entry points for one whose
/// Media Foundation is incomplete. Not for concurrent use: call it while nothing decodes. Does
/// nothing where there is no system decoder.
void replaceSystemCodecLibraries(const wchar_t* platform, const wchar_t* reader) noexcept;

} // namespace keel::audiofile::detail
