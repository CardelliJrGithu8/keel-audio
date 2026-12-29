#include <keel/audiofile/wave_stream.hpp>

#include <bit>
#include <cstdint>
#include <vector>

// External find_package consumer: exercise installed public headers and compiled reader/cache.
int main(int argc, char** argv) {
    if (argc != 2) { return 1; }
    keel::base::NonRealtime nrt;
    std::vector<std::byte> bytes;
    auto le = [&](uint64_t value, unsigned count) {
        for (unsigned i = 0; i < count; ++i) { bytes.push_back(static_cast<std::byte>((value >> (8 * i)) & 255)); }
    };
    auto tag = [&](const char* text) { for (int i = 0; i < 4; ++i) { le(static_cast<uint8_t>(text[i]), 1); } };
    constexpr uint32_t frames = 97;
    tag("RIFF"); le(36 + frames * 8, 4); tag("WAVE");
    tag("fmt "); le(16, 4); le(3, 2); le(2, 2); le(48000, 4); le(384000, 4); le(8, 2); le(32, 2);
    tag("data"); le(frames * 8, 4);
    for (uint32_t f = 0; f < frames; ++f) {
        le(std::bit_cast<uint32_t>(static_cast<float>(f) / 128), 4);
        le(std::bit_cast<uint32_t>(-static_cast<float>(f) / 128), 4);
    }
    if (!keel::base::writeFile(nrt, argv[1], bytes).ok()) { return 2; }
    {
        keel::audiofile::WaveReader reader;
        if (!reader.open(nrt, argv[1]).ok() || reader.info().frames != frames) { return 3; }
        keel::audiofile::WavePageCache cache;
        keel::audiofile::WaveCacheConfig config;
        config.pages = 3;
        config.reader.maxReadFrames = 4;
        if (!cache.prepare(nrt, argv[1], config).ok()) { return 4; }
        keel::audio::Buffer<float> output(nrt, 2, 7);
        if (cache.read(0, output.view()).missingFrames != 7) { return 5; }
        (void)cache.service(nrt, 3);
        // Forward, reverse and discontinuous reads; preload before rendering to avoid disk timing.
        for (uint32_t step = 0; step < 200; ++step) {
            const uint32_t first = (step * 61) % frames;
            const uint32_t end = first + 7 < frames ? first + 7 : frames;
            for (uint32_t page = first / 4; page <= (end - 1) / 4; ++page) {
                if (!cache.request(page * 4)) { return 6; }
            }
            (void)cache.service(nrt, 3);
            const auto result = cache.read(first, output.view());
            if (result.error.isSet() || result.missingFrames != 0 || result.copiedFrames != end - first) { return 7; }
            for (uint32_t f = 0; f < 7; ++f) {
                const float expected = first + f < frames ? static_cast<float>(first + f) / 128 : 0;
                if (output.view().at(0, f) != expected || output.view().at(1, f) != -expected) { return 8; }
            }
        }
    }
    return keel::base::removeFile(nrt, argv[1]).ok() ? 0 : 9;
}
