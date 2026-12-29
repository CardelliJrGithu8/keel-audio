#include <keel/bench/bench.hpp>
#include <keel/rt/denormals.hpp>
#include <keel/sampler/stream_sampler.hpp>

#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

using namespace keel;
namespace {
struct Wave {
    std::filesystem::path path;
    std::string name;
    bool ready = false;
    explicit Wave(const base::NonRealtime& nrt) {
        path = std::filesystem::temp_directory_path() /
               ("keel-pitch-bench-" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".wav");
        name = path.string();
        std::vector<std::byte> data;
        auto le = [&](uint64_t v, uint32_t n) {
            for (uint32_t i = 0; i < n; ++i) {
                data.push_back(static_cast<std::byte>((v >> (i * 8)) & 255));
            }
        };
        auto tag = [&](const char* s) {
            for (uint32_t i = 0; i < 4; ++i) {
                le(static_cast<uint8_t>(s[i]), 1);
            }
        };
        tag("RIFF");
        le(36 + 128 * 4, 4);
        tag("WAVE");
        tag("fmt ");
        le(16, 4);
        le(3, 2);
        le(1, 2);
        le(48000, 4);
        le(192000, 4);
        le(4, 2);
        le(32, 2);
        tag("data");
        le(128 * 4, 4);
        for (uint32_t i = 0; i < 128; ++i) {
            le(std::bit_cast<uint32_t>(static_cast<float>(.1 * std::sin(.17 * i))), 4);
        }
        ready = base::writeFile(nrt, name.c_str(), data).ok();
    }
    ~Wave() {
        std::error_code error;
        std::filesystem::remove(path, error);
    }
};
void measure(bench::State& state, uint32_t voices, bool pitched, uint32_t crossfade = 0) {
    base::NonRealtime nrt;
    rt::DenormalGuard denormals;
    Wave file(nrt);
    if (!file.ready) {
        return;
    }
    sampler::Config cfg;
    cfg.voices = voices;
    cfg.sampleRate = pitched ? 44100 : 48000;
    cfg.enableRateConversion = pitched;
    cfg.attackFrames = 0;
    cfg.cache.pages = 1;
    cfg.cache.reader.maxReadFrames = 128;
    const sampler::Region region{60, 0, 128, true, 1, pitched ? 2u : 1u, 1, crossfade};
    sampler::StreamSampler player;
    if (!player.prepare(nrt, file.name.c_str(), cfg, {&region, 1})) {
        return;
    }
    audio::Buffer<float> output(nrt, 1, 512);
    std::array<events::Event, 8> events{};
    for (uint32_t v = 0; v < voices; ++v) {
        events[v] = events::Event::makeNoteOn(0, {static_cast<int32_t>(v), 0, 0, 60}, 1);
    }
    if (player.process(output.view(0), {events.data(), voices}).error.isSet()) {
        return;
    }
    (void)player.prefetch();
    (void)player.service(nrt, 1);
    state.setFrames(512).setSampleRate(cfg.sampleRate);
    state.measure([&]() noexcept {
        const auto result = player.process(output.view());
        bench::doNotOptimize(result.missingVoiceFrames);
        const auto view = output.view();
        for (float value : view.channel(0)) {
            bench::doNotOptimize(value);
        }
    });
}
} // namespace
KEEL_BENCH(sampler_native_mono_1_voice) {
    measure(state, 1, false);
}
KEEL_BENCH(sampler_native_mono_8_voices) {
    measure(state, 8, false);
}
KEEL_BENCH(sampler_pitched_mono_1_voice) {
    measure(state, 1, true);
}
KEEL_BENCH(sampler_pitched_mono_8_voices) {
    measure(state, 8, true);
}
KEEL_BENCH(sampler_crossfade_native_mono_1_voice) {
    measure(state, 1, false, 32);
}
KEEL_BENCH(sampler_crossfade_native_mono_8_voices) {
    measure(state, 8, false, 32);
}
KEEL_BENCH(sampler_crossfade_pitched_mono_1_voice) {
    measure(state, 1, true, 32);
}
KEEL_BENCH(sampler_crossfade_pitched_mono_8_voices) {
    measure(state, 8, true, 32);
}
