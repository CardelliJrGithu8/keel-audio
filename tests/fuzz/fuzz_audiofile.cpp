// Fuzz target: the audio-file readers (WAVE and AIFF, which Keel parses itself, and FLAC, which it
// decodes with a vendored library) on arbitrary bytes. The header is inspected first, because that
// path allocates nothing and must survive anything on its own; then a decode runs under limits
// small enough that a lying header cannot ask for gigabytes.
#include <keel/audiofile/reader.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace keel;
    static const base::NonRealtime nrt;
    const std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(data), size);
    static_cast<void>(audiofile::sniff(bytes));
    static_cast<void>(audiofile::inspect(bytes));
    audiofile::Limits limits;
    limits.maxChannels = 8;
    limits.maxFrames = 1u << 20;
    limits.maxSamples = 1u << 22;
    static_cast<void>(audiofile::decode(nrt, bytes, limits));
    return 0;
}
