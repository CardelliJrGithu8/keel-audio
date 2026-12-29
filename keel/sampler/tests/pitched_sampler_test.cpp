#include <keel/dsp/rate_converter.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/sampler/stream_sampler.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <numbers>
#include <numeric>
#include <string>
#include <vector>

using namespace keel;
namespace {
struct PitchFile {
    std::filesystem::path path;
    std::string name;
    bool written = false;
    static constexpr uint32_t kFrames = 48000;
    static float sample(uint64_t frame, uint32_t channel) {
        const double omega = 2 * std::numbers::pi * (channel == 0 ? 220 : 330) / 48000;
        return static_cast<float>(.4 * std::sin(omega * static_cast<double>(frame)));
    }
    explicit PitchFile(const base::NonRealtime& nrt) {
        static std::atomic<unsigned> serial{0};
        path = std::filesystem::temp_directory_path() /
               ("keel-pitch-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                "-" + std::to_string(serial.fetch_add(1)) + ".wav");
        name = path.string();
        std::vector<std::byte> bytes;
        auto le = [&](uint64_t value, unsigned count) {
            for (unsigned i = 0; i < count; ++i) {
                bytes.push_back(static_cast<std::byte>((value >> (i * 8)) & 255));
            }
        };
        auto tag = [&](const char* text) {
            for (uint32_t i = 0; i < 4; ++i) {
                le(static_cast<uint8_t>(text[i]), 1);
            }
        };
        tag("RIFF");
        le(36 + kFrames * 8, 4);
        tag("WAVE");
        tag("fmt ");
        le(16, 4);
        le(3, 2);
        le(2, 2);
        le(48000, 4);
        le(384000, 4);
        le(8, 2);
        le(32, 2);
        tag("data");
        le(kFrames * 8, 4);
        for (uint32_t f = 0; f < kFrames; ++f) {
            for (uint32_t c = 0; c < 2; ++c) {
                le(std::bit_cast<uint32_t>(sample(f, c)), 4);
            }
        }
        written = base::writeFile(nrt, name.c_str(), bytes).ok();
    }
    ~PitchFile() {
        std::error_code error;
        std::filesystem::remove(path, error);
    }
};
sampler::Config pitchConfig(uint32_t frames = 257) {
    sampler::Config cfg;
    cfg.enableRateConversion = true;
    cfg.sampleRate = 44100;
    cfg.voices = 4;
    cfg.attackFrames = 0;
    cfg.releaseFrames = 0;
    cfg.maxBlockFrames = frames;
    cfg.cache.pages = 1;
    cfg.cache.reader.maxReadFrames = 17;
    return cfg;
}
events::Event start(uint32_t frame = 0, int16_t key = 60, int32_t id = 1, float velocity = 1) {
    return events::Event::makeNoteOn(frame, {id, 0, 0, key}, velocity);
}

// Resident source reconstruction, independent of sampler cursors/cache/rendering. The SRC class
// already has direct-formula and dense response tests. This checks its integration with regions.
std::vector<float> reference(const sampler::Region& region, uint32_t rate, uint32_t count, uint32_t channel,
                             uint64_t anchor = UINT64_MAX, uint64_t missingPrefix = 0,
                             uint64_t absentBegin = UINT64_MAX, uint64_t absentEnd = UINT64_MAX) {
    if (anchor == UINT64_MAX) {
        anchor = region.begin;
    }
    const uint64_t in = uint64_t{48000} * region.pitchNumerator,
                   out = uint64_t{rate} * region.pitchDenominator;
    const uint64_t divisor = std::gcd(in, out);
    base::NonRealtime nrt;
    dsp::RateConversionPlan plan;
    if (!plan.prepare(nrt, static_cast<uint32_t>(in / divisor), static_cast<uint32_t>(out / divisor))) {
        return {};
    }
    const uint64_t length =
        region.loop ? (uint64_t{count} * in / out + plan.lookaheadInputFrames() + 2) : region.end - anchor;
    std::vector<float> source(static_cast<size_t>(length));
    uint64_t frame = anchor;
    const auto sample = [&](uint64_t fileFrame) {
        return fileFrame >= absentBegin && fileFrame < absentEnd ? 0 : PitchFile::sample(fileFrame, channel);
    };
    for (uint64_t i = 0; i < length; ++i) {
        float value = sample(frame);
        if (region.loopCrossfadeFrames != 0 && frame >= region.end - region.loopCrossfadeFrames) {
            const uint64_t headOffset = frame - region.end + region.loopCrossfadeFrames;
            const float alpha = static_cast<float>(headOffset + 1) / static_cast<float>(region.loopCrossfadeFrames);
            value = (1 - alpha) * value + alpha * sample(region.begin + headOffset);
        }
        source[static_cast<size_t>(i)] = i < missingPrefix ? 0 : value;
        if (++frame == region.end && region.loop) {
            frame = region.begin + region.loopCrossfadeFrames;
        }
    }
    if (in == out) {
        source.resize(count);
        return source;
    }
    dsp::RateConverter<float> converter;
    if (!converter.prepare(nrt, plan)) {
        return {};
    }
    std::vector<float> output;
    std::array<float, 512> buffer{};
    size_t used = 0;
    while (used < source.size()) {
        const auto r =
            converter.process({source.data() + used, std::min<size_t>(512, source.size() - used)}, buffer);
        if (r.error.isSet() || (!r.consumed && !r.produced)) {
            return {};
        }
        used += r.consumed;
        output.insert(output.end(), buffer.begin(), buffer.begin() + r.produced);
    }
    for (;;) {
        const auto r = converter.flush(buffer);
        if (r.error.isSet()) {
            return {};
        }
        output.insert(output.end(), buffer.begin(), buffer.begin() + r.produced);
        if (r.finished) {
            break;
        }
        if (!r.produced) {
            return {};
        }
    }
    output.resize(count, 0);
    return output;
}

KEEL_TEST(sampler_crossfade_resident_reference_replays_and_seek_cursors) {
    base::NonRealtime nrt;
    PitchFile file(nrt);
    KEEL_REQUIRE(file.written);
    const sampler::Region regions[] = {{60, 17, 90, true, 1, 1, 1, 19},
                                       {60, 1000, 1053, true, 1, 2, 1, 26},
                                       {60, 3000, 3002, true, 1, 1, 8, 1},
                                       {60, 8000, 9003, true, 1, 8, 1, 400}};
    for (const auto& region : regions) {
        const uint32_t rate = region.begin == 1000 ? 44100 : 48000;
        for (uint64_t anchor : {region.begin, region.end - 1}) {
            const std::array expected{reference(region, rate, 1031, 0, anchor),
                                      reference(region, rate, 1031, 1, anchor)};
            std::vector<float> first;
            for (uint32_t block : {257u, 1u, 31u}) {
                auto cfg = pitchConfig();
                cfg.sampleRate = rate;
                sampler::StreamSampler player;
                KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg, {&region, 1}));
                audio::Buffer<float> output(nrt, 2, 259);
                const auto on = start();
                KEEL_REQUIRE(!player.process(output.view(0), {&on, 1}).error.isSet());
                KEEL_REQUIRE(player.seekVoice(0, anchor));
                std::vector<float> actual;
                for (uint32_t at = 0; at < 1031;) {
                    const uint32_t count = std::min(block, 1031 - at);
                    output.view().at(0, 0) = 123;
                    output.view().at(1, count + 1) = -123;
                    const auto r = player.processOffline(nrt, output.view().slice(1, count));
                    KEEL_REQUIRE(!r.error.isSet());
                    KEEL_CHECK_EQ(r.missingVoiceFrames, 0u);
                    KEEL_CHECK_EQ(r.missingSourceFrames, 0u);
                    KEEL_CHECK_EQ(output.view().at(0, 0), 123.0f);
                    KEEL_CHECK_EQ(output.view().at(1, count + 1), -123.0f);
                    for (uint32_t f = 0; f < count; ++f) {
                        for (uint32_t c = 0; c < 2; ++c) {
                            KEEL_CHECK_EQ(output.view().at(c, f + 1), expected[c][at + f]);
                            actual.push_back(output.view().at(c, f + 1));
                        }
                    }
                    at += count;
                }
                if (first.empty()) {
                    first = actual;
                } else {
                    KEEL_CHECK(first == actual);
                }
                const uint64_t in = uint64_t{48000} * region.pitchNumerator;
                const uint64_t out = uint64_t{rate} * region.pitchDenominator;
                const uint64_t divisor = std::gcd(in, out);
                const uint64_t elapsed = uint64_t{1031} * in / out;
                const uint64_t period = region.end - region.begin - region.loopCrossfadeFrames;
                const uint64_t position = elapsed < region.end - anchor
                                              ? anchor + elapsed
                                              : region.begin + region.loopCrossfadeFrames +
                                                    (elapsed - (region.end - anchor)) % period;
                KEEL_CHECK_EQ(player.voice(0).sourceFrame, position);
                KEEL_CHECK_EQ(player.voice(0).sourceFraction, 1031 * (in / divisor) % (out / divisor));
            }
        }
    }
}

KEEL_TEST(sampler_crossfade_starvation_counts_branch_union_and_prefetches_head) {
    base::NonRealtime nrt;
    PitchFile file(nrt);
    KEEL_REQUIRE(file.written);
    const sampler::Region region{60, 0, 96, true, 1, 1, 1, 16};
    for (uint32_t warm = 0; warm < 4; ++warm) {
        auto cfg = pitchConfig(16);
        cfg.sampleRate = 48000;
        cfg.cache.reader.maxReadFrames = 16;
        cfg.cache.pages = warm == 2 ? 1 : 4;
        sampler::StreamSampler player;
        KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg, {&region, 1}));
        audio::Buffer<float> output(nrt, 2, 16);
        const auto on = start();
        KEEL_REQUIRE(!player.process(output.view(0), {&on, 1}).error.isSet());
        if (warm != 0) {
            (void)player.service(nrt, 4);
        }
        KEEL_REQUIRE(player.seekVoice(0, 80));
        if (warm >= 2) {
            (void)player.service(nrt, 4);
        }
        sampler::RenderResult r;
        KEEL_CHECK_REALTIME_SAFE("crossfade partial cache",
                                 [&]() noexcept { r = player.process(output.view()); });
        KEEL_REQUIRE(!r.error.isSet());
        KEEL_CHECK_EQ(r.missingSourceFrames, warm == 0 ? 32u : (warm == 3 ? 0u : 16u));
        KEEL_CHECK_EQ(r.missingVoiceFrames, warm == 3 ? 0u : 16u);
        KEEL_CHECK_EQ(player.voice(0).sourceFrame, 16u);
        for (uint32_t f = 0; f < 16; ++f) {
            const float alpha = static_cast<float>(f + 1) / 16;
            for (uint32_t c = 0; c < 2; ++c) {
                const float tail = warm >= 2 ? PitchFile::sample(80 + f, c) : 0;
                const float head = warm == 1 || warm == 3 ? PitchFile::sample(f, c) : 0;
                KEEL_CHECK_EQ(output.view().at(c, f), (1 - alpha) * tail + alpha * head);
            }
        }
    }
    auto cfg = pitchConfig(8);
    cfg.sampleRate = 48000;
    cfg.cache.reader.maxReadFrames = 16;
    cfg.cache.pages = 4;
    const sampler::Region longer{60, 0, 192, true, 1, 1, 1, 64};
    sampler::StreamSampler player;
    KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg, {&longer, 1}));
    audio::Buffer<float> output(nrt, 2, 8);
    const auto on = start();
    KEEL_REQUIRE(!player.process(output.view(0), {&on, 1}).error.isSet());
    (void)player.service(nrt, 4);
    KEEL_REQUIRE(player.seekVoice(0, 144));
    bool accepted = false;
    KEEL_CHECK_REALTIME_SAFE("crossfade head prefetch", [&]() noexcept { accepted = player.prefetch(); });
    KEEL_REQUIRE(accepted);
    KEEL_CHECK_EQ(player.service(nrt, 4), 2u); // main page 144 and secondary page 16
    const auto r = player.process(output.view());
    KEEL_REQUIRE(!r.error.isSet());
    KEEL_CHECK_EQ(r.missingSourceFrames, 0u);
    const auto expected = reference(longer, 48000, 8, 0, 144);
    for (uint32_t f = 0; f < 8; ++f) {
        KEEL_CHECK_EQ(output.view().at(0, f), expected[f]);
    }
}

KEEL_TEST(sampler_crossfade_pitched_missing_branch_enters_filter_history) {
    base::NonRealtime nrt;
    PitchFile file(nrt);
    KEEL_REQUIRE(file.written);
    auto cfg = pitchConfig(256);
    cfg.sampleRate = 48000;
    cfg.cache.pages = 4;
    cfg.cache.reader.maxReadFrames = 16;
    const sampler::Region region{60, 0, 64, true, 1, 2, 1, 16};
    sampler::StreamSampler player;
    KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg, {&region, 1}));
    audio::Buffer<float> output(nrt, 2, 256);
    const auto on = start();
    KEEL_REQUIRE(!player.process(output.view(0), {&on, 1}).error.isSet());
    (void)player.service(nrt, 1);
    // Load pages 16 and 32, leaving page 48 absent throughout the render.
    KEEL_REQUIRE(player.seekVoice(0, 16));
    (void)player.service(nrt, 1);
    KEEL_REQUIRE(player.seekVoice(0, 32));
    (void)player.service(nrt, 1);
    KEEL_REQUIRE(player.seekVoice(0, 0));
    sampler::RenderResult r;
    KEEL_CHECK_REALTIME_SAFE("pitched crossfade starvation",
                             [&]() noexcept { r = player.process(output.view()); });
    KEEL_REQUIRE(!r.error.isSet());
    KEEL_CHECK_EQ(r.missingVoiceFrames, 256u);
    // 703 virtual source frames: first 64 and thirteen 48-frame periods plus 15.
    KEEL_CHECK_EQ(r.missingSourceFrames, 224u);
    for (uint32_t c = 0; c < 2; ++c) {
        const auto expected = reference(region, 48000, 256, c, 0, 0, 48, 64);
        for (uint32_t f = 0; f < 256; ++f) {
            KEEL_CHECK_EQ(output.view().at(c, f), expected[f]);
        }
    }
    (void)player.service(nrt, 4);
    KEEL_REQUIRE(player.seekVoice(0, 63));
    const auto recovered = player.process(output.view());
    KEEL_CHECK_EQ(recovered.missingSourceFrames, 0u);
    KEEL_CHECK_EQ(recovered.missingVoiceFrames, 0u);
    const auto expected = reference(region, 48000, 256, 0, 63);
    for (uint32_t f = 0; f < 256; ++f) {
        KEEL_CHECK_EQ(output.view().at(0, f), expected[f]);
    }
}

KEEL_TEST(sampler_crossfade_seam_reduction_and_transactional_budgets) {
    base::NonRealtime nrt;
    PitchFile file(nrt);
    KEEL_REQUIRE(file.written);
    auto cfg = pitchConfig(256);
    cfg.sampleRate = 48000;
    sampler::Region region{60, 0, 164, true, 1, 1, 1, 32};
    sampler::StreamSampler player, hard;
    KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg, {&region, 1}));
    auto plain = region;
    plain.loopCrossfadeFrames = 0;
    KEEL_REQUIRE(hard.prepare(nrt, file.name.c_str(), cfg, {&plain, 1}));
    const auto extra = player.bufferBytes() - hard.bufferBytes();
    const uint64_t channelTable = base::alignUp(sizeof(float*) * 2, audio::Buffer<float>::kAlignment);
    KEEL_CHECK_EQ(extra, channelTable + 256 * 2 * sizeof(float));
    cfg.maxScratchBytes = channelTable + 256 * 2 * sizeof(float) + extra;
    KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg, {&region, 1}));
    audio::Buffer<float> smooth(nrt, 2, 256), abrupt(nrt, 2, 256);
    const auto on = start();
    KEEL_REQUIRE(!player.processOffline(nrt, smooth.view(), {&on, 1}).error.isSet());
    KEEL_REQUIRE(!hard.processOffline(nrt, abrupt.view(), {&on, 1}).error.isSet());
    // This selected mismatched sine seam has a large hard jump. Bound the whole transition,
    // including its entrance and exit, rather than checking only the now-adjacent wrap samples.
    float largest = 0;
    for (uint32_t f = 132; f <= 164; ++f) {
        largest = std::max(largest, std::abs(smooth.view().at(0, f) - smooth.view().at(0, f - 1)));
    }
    const float hardJump = std::abs(abrupt.view().at(0, 164) - abrupt.view().at(0, 163));
    KEEL_CHECK(hardJump > .39f);
    KEEL_CHECK(largest < .04f);
    KEEL_CHECK(largest < hardJump / 10);
    const auto bytes = player.bufferBytes();
    const auto cursor = player.voice(0).sourceFrame;
    --cfg.maxScratchBytes;
    KEEL_CHECK(!player.prepare(nrt, file.name.c_str(), cfg, {&region, 1}));
    ++cfg.maxScratchBytes;
    for (uint32_t length : {83u, UINT32_MAX}) {
        auto invalid = region;
        invalid.loopCrossfadeFrames = length;
        KEEL_CHECK(!player.prepare(nrt, file.name.c_str(), cfg, {&invalid, 1}));
    }
    region.loop = false;
    KEEL_CHECK(!player.prepare(nrt, file.name.c_str(), cfg, {&region, 1}));
    KEEL_CHECK_EQ(player.bufferBytes(), bytes);
    KEEL_CHECK_EQ(player.voice(0).sourceFrame, cursor);
    KEEL_CHECK_EQ(player.activeVoices(), 1u);
}
} // namespace

KEEL_TEST(sampler_pitched_regions_match_resident_src_and_block_replays) {
    base::NonRealtime nrt;
    PitchFile file(nrt);
    KEEL_REQUIRE(file.written);
    const sampler::Region regions[] = {{60, 17, 701, false, 1, 2, 1},
                                       {61, 1000, 1053, true, 1, 1, 2},
                                       {62, 3000, 3001, true, 1, 3, 2},
                                       {63, 15000, 15011, false, 1, 1, 8},
                                       {64, 8000, 9003, false, 1, 8, 1}};
    for (const auto& region : regions) {
        auto cfg = pitchConfig();
        cfg.sampleRate = region.key >= 63 ? 48000 : 44100;
        std::array<std::vector<float>, 2> expected{
            reference(region, static_cast<uint32_t>(cfg.sampleRate), 769, 0),
            reference(region, static_cast<uint32_t>(cfg.sampleRate), 769, 1)};
        std::vector<float> whole;
        for (uint32_t block : {257u, 1u, 7u, 31u}) {
            sampler::StreamSampler player;
            KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg, {&region, 1}));
            const auto bytes = player.bufferBytes();
            audio::Buffer<float> output(nrt, 2, 259);
            const auto on = start(0, region.key);
            KEEL_REQUIRE(!player.processOffline(nrt, output.view(0), {&on, 1}).error.isSet());
            std::vector<float> actual;
            for (uint32_t at = 0; at < 769;) {
                const uint32_t count = std::min(block, 769 - at);
                const auto r = player.processOffline(nrt, output.view().slice(1, count));
                KEEL_REQUIRE(!r.error.isSet());
                KEEL_CHECK_EQ(r.missingVoiceFrames, 0u);
                KEEL_CHECK_EQ(r.missingSourceFrames, 0u);
                for (uint32_t f = 0; f < count; ++f) {
                    for (uint32_t c = 0; c < 2; ++c) {
                        const float value = output.view().at(c, f + 1);
                        KEEL_CHECK_EQ(value, expected[c][at + f]);
                        actual.push_back(value);
                    }
                }
                at += count;
            }
            KEEL_CHECK_EQ(player.activeVoices(), region.loop ? 1u : 0u);
            KEEL_CHECK_EQ(player.bufferBytes(), bytes);
            if (whole.empty()) {
                whole = actual;
            } else {
                KEEL_CHECK(whole == actual);
            }
        }
    }
}

KEEL_TEST(sampler_pitched_envelopes_and_events_use_output_frames) {
    base::NonRealtime nrt;
    PitchFile file(nrt);
    KEEL_REQUIRE(file.written);
    for (uint32_t overlap : {0u, 5u}) {
        const sampler::Region regions[] = {{60, 4000, 4013, true, .5f, 2, 1, overlap},
                                           {61, 1000, 1013, true, 1, 1, 2, overlap}};
        const auto a = reference(regions[0], 44100, 60, 0), b = reference(regions[1], 44100, 60, 0);
        const std::array score{
            start(3, 60, 1, .5f), start(7, 61, 2, .25f), events::Event::makeNoteOff(9, {1, 0, 0, 60}),
            events::Event::makeNoteOff(11, {1, 0, 0, 60}), events::Event::makeNoteChoke(35, {2, 0, 0, 61})};
        for (uint32_t block : {64u, 1u, 7u}) {
            auto cfg = pitchConfig(64);
            cfg.attackFrames = 8;
            cfg.releaseFrames = 4;
            sampler::StreamSampler player;
            KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg, regions));
            audio::Buffer<float> output(nrt, 2, 64);
            size_t next = 0;
            for (uint32_t at = 0; at < 64;) {
                const uint32_t count = std::min(block, 64 - at);
                std::vector<events::Event> local;
                while (next < score.size() && score[next].frame < at + count) {
                    auto e = score[next++];
                    e.frame -= at;
                    local.push_back(e);
                }
                const auto r = player.processOffline(nrt, output.view(count), local);
                KEEL_REQUIRE(!r.error.isSet());
                for (uint32_t f = 0; f < count; ++f) {
                    const uint32_t time = at + f;
                    float expected = 0;
                    if (time >= 3 && time < 13) {
                        const float envelope = time < 9 ? static_cast<float>(time - 3) / 8
                                                        : .75f * static_cast<float>(13 - time) / 4;
                        expected += a[time - 3] * (.25f * envelope);
                    }
                    if (time >= 7 && time < 35) {
                        expected += b[time - 7] * (.25f * static_cast<float>(std::min(time - 7, 8u)) / 8);
                    }
                    KEEL_CHECK_EQ(output.view().at(0, f), expected);
                }
                at += count;
            }
            KEEL_CHECK_EQ(player.activeVoices(), 0u);
        }
    }
}

KEEL_TEST(sampler_pitched_starvation_history_seek_and_realtime_recovery) {
    base::NonRealtime nrt;
    PitchFile file(nrt);
    KEEL_REQUIRE(file.written);
    auto cfg = pitchConfig(256);
    cfg.sampleRate = 48000;
    cfg.cache.pages = 4;
    cfg.cache.reader.maxReadFrames = 32;
    const sampler::Region region{60, 0, 64, true, 1, 2, 1};
    sampler::StreamSampler player;
    KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg, {&region, 1}));
    audio::Buffer<float> output(nrt, 2, 256);
    const auto on = start();
    const auto cold = player.process(output.view(8), {&on, 1});
    KEEL_REQUIRE(!cold.error.isSet());
    KEEL_CHECK_EQ(cold.missingSourceFrames, 207u);
    KEEL_CHECK_EQ(cold.missingVoiceFrames, 8u);
    KEEL_CHECK_EQ(player.voice(0).sourceFrame, 16u);
    const auto tail = output.view(8);
    for (float value : tail.channel(0)) {
        KEEL_CHECK_EQ(value, 0.0f);
    }
    (void)player.service(nrt, 4);
    sampler::RenderResult recovered;
    KEEL_CHECK_REALTIME_SAFE("pitched sampler recovery",
                             [&]() noexcept { recovered = player.process(output.view()); });
    KEEL_REQUIRE(!recovered.error.isSet());
    KEEL_CHECK_EQ(recovered.missingSourceFrames, 0u);
    KEEL_CHECK_EQ(recovered.missingVoiceFrames, 192u);
    const auto expected = reference(region, 48000, 264, 0, 0, 207);
    for (uint32_t f = 0; f < 256; ++f) {
        KEEL_CHECK_EQ(output.view().at(0, f), expected[f + 8]);
    }
    bool seek = false;
    KEEL_CHECK_REALTIME_SAFE("pitched sampler seek", [&]() noexcept { seek = player.seekVoice(0, 63); });
    KEEL_CHECK(seek);
    KEEL_CHECK_EQ(player.voice(0).sourceFrame, 63u);
    KEEL_CHECK_EQ(player.voice(0).sourceFraction, 0u);
    const auto sought = player.process(output.view(31));
    KEEL_REQUIRE(!sought.error.isSet());
    KEEL_CHECK_EQ(sought.missingVoiceFrames, 0u);
    const auto seekReference = reference(region, 48000, 31, 0, 63);
    for (uint32_t f = 0; f < 31; ++f) {
        KEEL_CHECK_EQ(output.view().at(0, f), seekReference[f]);
    }
    KEEL_CHECK_EQ(player.voice(0).sourceFrame, 61u);
    KEEL_CHECK(!player.seekVoice(0, 64));
}

KEEL_TEST(sampler_pitched_preparation_budgets_dedup_and_native_compatibility) {
    base::NonRealtime nrt;
    PitchFile file(nrt);
    KEEL_REQUIRE(file.written);
    auto cfg = pitchConfig();
    cfg.sampleRate = 48000;
    sampler::Region region{60, 100, 300, true, 1, 2, 1};
    sampler::StreamSampler player;
    KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg, {&region, 1}));
    const auto bytes = player.bufferBytes();
    const sampler::Region shared[] = {region, {61, 2000, 2100, true, 1, 4, 2}};
    KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg, shared));
    KEEL_CHECK_EQ(player.bufferBytes(), bytes);
    auto low = cfg;
    low.maxRateTableBytes = 1;
    KEEL_CHECK(!player.prepare(nrt, file.name.c_str(), low, {&region, 1}));
    low = cfg;
    low.maxRateStateBytes = 1;
    KEEL_CHECK(!player.prepare(nrt, file.name.c_str(), low, {&region, 1}));
    low = cfg;
    low.maxScratchBytes = 1;
    KEEL_CHECK(!player.prepare(nrt, file.name.c_str(), low, {&region, 1}));
    low = cfg;
    low.sampleRate = 44100.5;
    KEEL_CHECK(!player.prepare(nrt, file.name.c_str(), low, {&region, 1}));
    low = cfg;
    low.enableRateConversion = false;
    KEEL_CHECK(!player.prepare(nrt, file.name.c_str(), low, {&region, 1}));
    for (uint32_t numerator : {0u, 9u, 65537u}) {
        auto bad = region;
        bad.pitchNumerator = numerator;
        KEEL_CHECK(!player.prepare(nrt, file.name.c_str(), cfg, {&bad, 1}));
    }
    KEEL_CHECK_EQ(player.bufferBytes(), bytes);
    region.pitchNumerator = 1;
    sampler::StreamSampler native, opted;
    auto nativeCfg = cfg;
    nativeCfg.enableRateConversion = false;
    KEEL_REQUIRE(native.prepare(nrt, file.name.c_str(), nativeCfg, {&region, 1}));
    KEEL_REQUIRE(opted.prepare(nrt, file.name.c_str(), cfg, {&region, 1}));
    KEEL_CHECK_EQ(native.bufferBytes(), opted.bufferBytes());
    audio::Buffer<float> a(nrt, 2, 257), b(nrt, 2, 257);
    const auto on = start();
    KEEL_REQUIRE(!native.processOffline(nrt, a.view(), {&on, 1}).error.isSet());
    KEEL_REQUIRE(!opted.processOffline(nrt, b.view(), {&on, 1}).error.isSet());
    for (uint32_t f = 0; f < 257; ++f) {
        KEEL_CHECK_EQ(a.view().at(0, f), b.view().at(0, f));
    }
}

KEEL_TEST(
    sampler_pitched_a_taken_slot_fades_and_the_new_note_starts_at_the_same_frame_under_every_block_plan) {
    // The steal fade through the rate converter: the voice that fades and the note that follows are
    // both resampled, and the note starts on its own first input frame at the output frame the fade
    // ends on, wherever the host cut the block.
    base::NonRealtime nrt;
    PitchFile file(nrt);
    KEEL_REQUIRE(file.written);
    const sampler::Region regions[] = {{60, 4000, 4013, true, .5f, 2, 1}, {61, 1000, 1013, true, 1, 1, 2}};
    const auto a = reference(regions[0], 44100, 64, 0), b = reference(regions[1], 44100, 64, 0);
    const std::array score{start(3, 60, 1, .5f), start(13, 61, 2, .25f)};
    std::vector<float> first;
    for (uint32_t block : {64u, 1u, 7u, 19u}) {
        auto cfg = pitchConfig(64);
        cfg.voices = 1;
        cfg.attackFrames = 8;
        cfg.stealFadeFrames = 6;
        sampler::StreamSampler player;
        KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg, regions));
        audio::Buffer<float> output(nrt, 2, 64);
        std::vector<float> rendered;
        size_t next = 0;
        for (uint32_t at = 0; at < 64;) {
            const uint32_t count = std::min(block, 64 - at);
            std::vector<events::Event> local;
            while (next < score.size() && score[next].frame < at + count) {
                auto e = score[next++];
                e.frame -= at;
                local.push_back(e);
            }
            const auto r = player.processOffline(nrt, output.view(count), local);
            KEEL_REQUIRE(!r.error.isSet());
            for (uint32_t f = 0; f < count; ++f) {
                const uint32_t time = at + f;
                float expected = 0;
                if (time >= 3 && time < 13) { // the attack: full from the eighth frame
                    expected = a[time - 3] * (.25f * (static_cast<float>(std::min(time - 3, 8u)) / 8));
                } else if (time >= 13 && time < 19) { // taken at 13: six frames down from .25
                    expected = a[time - 3] * ((.25f * 1.0f) * (static_cast<float>(19 - time) / 6));
                } else if (time >= 19) { // the new note, from its own first frame
                    expected = b[time - 19] * (.25f * (static_cast<float>(std::min(time - 19, 8u)) / 8));
                }
                KEEL_CHECK_EQ(output.view().at(0, f), expected);
                rendered.push_back(output.view().at(0, f));
                rendered.push_back(output.view().at(1, f));
            }
            at += count;
        }
        KEEL_CHECK_EQ(player.activeVoices(), 1u);
        if (first.empty()) {
            first = rendered;
        } else {
            KEEL_CHECK(first == rendered);
        }
    }
}

KEEL_TEST(sampler_pitched_retrigger_steal_phase_and_move) {
    base::NonRealtime nrt;
    PitchFile file(nrt);
    KEEL_REQUIRE(file.written);
    auto cfg = pitchConfig();
    cfg.voices = 1;
    const sampler::Region regions[] = {{60, 17, 84, true, 1, 2, 1}, {61, 700, 701, true, 1, 1, 2}};
    sampler::StreamSampler player;
    KEEL_REQUIRE(player.prepare(nrt, file.name.c_str(), cfg, regions));
    audio::Buffer<float> output(nrt, 2, 257);
    const auto on = start();
    KEEL_REQUIRE(!player.processOffline(nrt, output.view(7), {&on, 1}).error.isSet());
    KEEL_CHECK_EQ(player.voice(0).sourceFrame, 17u + 7u * 320u / 147u);
    KEEL_CHECK_EQ(player.voice(0).sourceFraction, 7u * 320u % 147u);
    KEEL_CHECK_EQ(player.voice(0).sourceDivisor, 147u);
    sampler::StreamSampler moved(std::move(player));
    const auto newNote = start(0, 61, 2);
    KEEL_REQUIRE(!moved.processOffline(nrt, output.view(), {&newNote, 1}).error.isSet());
    KEEL_CHECK_EQ(moved.steals(), 1u);
    const auto expected = reference(regions[1], 44100, 257, 0);
    for (uint32_t f = 0; f < 257; ++f) {
        KEEL_CHECK_EQ(output.view().at(0, f), expected[f]);
    }
    KEEL_REQUIRE(!moved.processOffline(nrt, output.view(0), {&on, 1}).error.isSet());
    KEEL_CHECK_EQ(moved.voice(0).sourceFrame, 17u);
    KEEL_CHECK_EQ(moved.voice(0).sourceFraction, 0u);
    moved.reset();
    KEEL_CHECK_EQ(moved.activeVoices(), 0u);
}

namespace {
class PitchedModel : public processor::testing::GainModel {
public:
    explicit PitchedModel(std::string name, uint32_t crossfade)
        : name_(std::move(name)), crossfade_(crossfade) {}
    base::Status configure(const processor::Configure& configuration) {
        auto cfg = pitchConfig(configuration.maxFrames);
        cfg.sampleRate = configuration.sampleRate;
        cfg.cache.pages = 4;
        cfg.cache.reader.maxReadFrames = 64;
        const sampler::Region region{60, 0, 73, true, 1, 2, 1, crossfade_};
        return player.prepare(*configuration.nrt, name_.c_str(), cfg, {&region, 1});
    }
    void reset() noexcept { player.reset(); }
    processor::ProcessStatus process(processor::Block& block) noexcept {
        const auto result =
            player.process(block.outputs[0].audio,
                           block.eventsIn ? block.eventsIn->events() : std::span<const events::Event>{});
        (void)player.prefetch();
        return result.error.isSet() ? processor::ProcessStatus::Error : processor::ProcessStatus::Continue;
    }
    sampler::StreamSampler player;

private:
    std::string name_;
    uint32_t crossfade_ = 0;
};
} // namespace

KEEL_TEST(sampler_pitched_processor_callback_reads_only_prepared_pages) {
    base::NonRealtime nrt;
    PitchFile file(nrt);
    KEEL_REQUIRE(file.written);
    for (uint32_t crossfade : {0u, 17u}) {
        processor::HostLink link;
        processor::testing::Host host(
            nrt, processor::Instance::create<PitchedModel>(nrt, link, file.name, crossfade), 16);
        KEEL_REQUIRE(host.configure(44100, 257));
        auto& player = host.instance().modelAs<PitchedModel>()->player;
        const auto on = start();
        KEEL_REQUIRE(!player.process(host.output().slice(0, 0), {&on, 1}).error.isSet());
        KEEL_REQUIRE(player.prefetch());
        (void)player.service(nrt, 4);
        processor::ProcessStatus status{};
        KEEL_CHECK_REALTIME_SAFE("pitched sampler through Instance",
                                 [&]() noexcept { status = host.process(257, 0); });
        KEEL_CHECK(status != processor::ProcessStatus::Error);
        const sampler::Region region{60, 0, 73, true, 1, 2, 1, crossfade};
        for (uint32_t c = 0; c < 2; ++c) {
            const auto expected = reference(region, 44100, 257, c);
            for (uint32_t f = 0; f < 257; ++f) {
                KEEL_CHECK_EQ(host.output().at(c, f), expected[f]);
            }
        }
    }
}
