#include <keel/sampler/stream_sampler.hpp>
#include <keel/render/audio_file.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

// A small external SDK consumer, not a DAW plug-in. All disk access happens in offline code.
// The score plays a whole-file one-shot at 0 s, then a loop from the second half at 1 s,
// releasing both at 2 s. No transposition. Optional block size demonstrates partition invariance.
int main(int argc, char** argv) {
    if (argc < 3 || argc > 4) {
        std::fprintf(stderr, "usage: keel-stream-sampler INPUT.wav NEW-OUTPUT.wav [block-frames:1..512]\n");
        return 2;
    }
    uint32_t blockFrames = 512;
    if (argc == 4) {
        const char* end = argv[3] + std::strlen(argv[3]);
        const auto parsed = std::from_chars(argv[3], end, blockFrames);
        if (parsed.ec != std::errc{} || parsed.ptr != end || blockFrames == 0 || blockFrames > 512) { return 2; }
    }
    std::error_code error;
    if (std::filesystem::exists(argv[2], error) || error) {
        std::fprintf(stderr, "output must be a new file\n");
        return 3;
    }
    keel::base::NonRealtime nrt;
    keel::audiofile::WaveReader reader;
    const auto opened = reader.open(nrt, argv[1]);
    if (!opened.ok()) { std::fprintf(stderr, "%s\n", opened.error().message); return 4; }
    const auto info = reader.info();
    if (info.channels > 2 || info.frames == 0 || info.sampleRate < 8000 || info.sampleRate > 192000) {
        std::fprintf(stderr, "example needs a nonempty mono/stereo WAVE at 8..192 kHz\n");
        return 4;
    }
    const auto rate = static_cast<uint32_t>(info.sampleRate);
    keel::sampler::Config config;
    config.sampleRate = info.sampleRate;
    config.voices = 4;
    config.maxBlockFrames = 512;
    config.cache.pages = 2;
    config.cache.reader.maxReadFrames = 1024;
    config.attackFrames = rate / 1000; // 1 ms
    config.releaseFrames = rate / 100; // 10 ms
    const uint64_t begin = info.frames / 2;
    const keel::sampler::Region regions[] = {{60, 0, 0, false, 0.5f},
        {61, begin, begin + std::min<uint64_t>(info.frames - begin, rate / 4), true, 0.5f}};
    keel::sampler::StreamSampler player;
    const auto prepared = player.prepare(nrt, argv[1], config, regions);
    if (!prepared.ok()) { std::fprintf(stderr, "%s\n", prepared.error().message); return 4; }
    const keel::events::Event score[] = {
        keel::events::Event::makeNoteOn(0, {1, 0, 0, 60}, 1),
        keel::events::Event::makeNoteOn(rate, {2, 0, 0, 61}, 1),
        keel::events::Event::makeNoteOff(rate * 2, {})};
    keel::render::AudioFile render;
    render.sampleRate = info.sampleRate;
    render.resize(info.channels, rate * 3);
    auto pointers = render.channelPointers();
    size_t next = 0;
    for (uint32_t first = 0; first < rate * 3;) {
        const uint32_t count = std::min(blockFrames, rate * 3 - first);
        std::array<keel::events::Event, 3> local{};
        uint32_t eventCount = 0;
        while (next < std::size(score) && score[next].frame < first + count) {
            local[eventCount] = score[next++]; local[eventCount++].frame -= first;
        }
        const auto result = player.processOffline(nrt, {pointers.data(), info.channels, count, first},
                                                   {local.data(), eventCount});
        if (result.error.isSet() || result.missingVoiceFrames != 0) {
            std::fprintf(stderr, "offline render failed: %s\n", result.error.message); return 5;
        }
        first += count;
    }
    for (const auto& channel : render.channels) {
        for (float sample : channel) { if (!std::isfinite(sample)) { std::fprintf(stderr, "non-finite source/output\n"); return 5; } }
    }
    std::string message;
    if (!keel::render::writeWav(argv[2], render, keel::render::WavFormat::Float32, message)) {
        std::fprintf(stderr, "%s\n", message.c_str()); return 6;
    }
    std::printf("Rendered %u frames at %.0f Hz; sampler buffers %llu bytes; no missing voice-frames\n",
                rate * 3, info.sampleRate, static_cast<unsigned long long>(player.bufferBytes()));
    return 0;
}
