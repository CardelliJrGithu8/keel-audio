#include <keel/render/audio_file.hpp>
#include <keel/sampler/stream_sampler.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

int main(int argc, char** argv) {
    uint32_t block = 512;
    uint32_t crossfade = 0;
    if (argc < 3 || argc > 5) {
        std::fprintf(stderr, "usage: keel-pitched-sampler INPUT.wav NEW-OUTPUT.wav [block:1..512] "
                             "[crossfade-source-frames]\n");
        return 2;
    }
    if (argc >= 4) {
        const char* end = argv[3] + std::strlen(argv[3]);
        const auto parsed = std::from_chars(argv[3], end, block);
        if (parsed.ec != std::errc{} || parsed.ptr != end || block == 0 || block > 512) {
            return 2;
        }
    }
    if (argc == 5) {
        const char* end = argv[4] + std::strlen(argv[4]);
        const auto parsed = std::from_chars(argv[4], end, crossfade);
        if (parsed.ec != std::errc{} || parsed.ptr != end) {
            return 2;
        }
    }
    std::error_code error;
    if (std::filesystem::exists(argv[2], error) || error) {
        std::fprintf(stderr, "output must be a new file\n");
        return 3;
    }
    keel::base::NonRealtime nrt;
    keel::audiofile::WaveReader reader;
    const auto opened = reader.open(nrt, argv[1]);
    if (!opened) {
        std::fprintf(stderr, "%s\n", opened.error().message);
        return 4;
    }
    const auto info = reader.info();
    if (info.frames == 0 || info.channels > 2 || info.sampleRate < 8000 || info.sampleRate > 192000) {
        return 4;
    }
    constexpr uint32_t rate = 44100;
    keel::sampler::Config cfg;
    cfg.enableRateConversion = true;
    cfg.sampleRate = rate;
    cfg.voices = 4;
    cfg.attackFrames = 44;
    cfg.releaseFrames = 441;
    cfg.cache.pages = 2;
    cfg.cache.reader.maxReadFrames = 1024;
    std::array<keel::sampler::Region, 3> regions{};
    const int16_t keys[] = {60, 64, 67};
    for (uint32_t i = 0; i < regions.size(); ++i) {
        const double semitones = keys[i] - 60;
        regions[i] = {keys[i],     0,
                      info.frames, true,
                      .5f,         static_cast<uint32_t>(std::lround(std::exp2(semitones / 12) * 16384)),
                      16384,       crossfade};
    }
    keel::sampler::StreamSampler player;
    const auto prepared = player.prepare(nrt, argv[1], cfg, regions);
    if (!prepared) {
        std::fprintf(stderr, "%s\n", prepared.error().message);
        return 4;
    }
    std::array<keel::events::Event, 6> score{};
    for (uint32_t i = 0; i < 3; ++i) {
        const keel::events::NoteId note{static_cast<int32_t>(i), 0, 0, keys[i]};
        score[i * 2] = keel::events::Event::makeNoteOn(i * rate, note, 1);
        score[i * 2 + 1] = keel::events::Event::makeNoteOff(i * rate + rate * 3 / 4, note);
    }
    keel::render::AudioFile output;
    output.sampleRate = rate;
    output.resize(info.channels, rate * 3);
    auto pointers = output.channelPointers();
    size_t next = 0;
    for (uint32_t at = 0; at < rate * 3;) {
        const auto count = std::min(block, rate * 3 - at);
        std::array<keel::events::Event, 6> local{};
        uint32_t events = 0;
        while (next < score.size() && score[next].frame < at + count) {
            local[events] = score[next++];
            local[events++].frame -= at;
        }
        const auto result =
            player.processOffline(nrt, {pointers.data(), info.channels, count, at}, {local.data(), events});
        if (result.error.isSet() || result.missingSourceFrames != 0 || result.missingVoiceFrames != 0) {
            std::fprintf(stderr, "pitched render failed: %s\n", result.error.message);
            return 5;
        }
        at += count;
    }
    for (const auto& channel : output.channels) {
        for (float value : channel) {
            if (!std::isfinite(value)) {
                return 5;
            }
        }
    }
    std::string message;
    if (!keel::render::writeWav(argv[2], output, keel::render::WavFormat::Float32, message)) {
        std::fprintf(stderr, "%s\n", message.c_str());
        return 6;
    }
    std::printf("Rendered C/E/G at 44100 Hz from %.0f Hz; pitches %u/16384, %u/16384, %u/16384; crossfade %u "
                "source frames; buffers %llu bytes\n",
                info.sampleRate, regions[0].pitchNumerator, regions[1].pitchNumerator,
                regions[2].pitchNumerator, crossfade, static_cast<unsigned long long>(player.bufferBytes()));
    return 0;
}
