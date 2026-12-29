// Same-frame linked decisions: timing, channel relations, partitions, lifecycle and RT safety.
#include <keel/base/assert.hpp>
#include <keel/spectral/stft.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

using namespace keel;

namespace {

using Signal = std::vector<std::vector<float>>;
using Channels = std::span<const std::span<dsp::Complex>>;

spectral::StftConfig geometry(uint32_t channels = 2, uint32_t size = 1024, uint32_t hop = 256) {
    spectral::StftConfig config;
    config.channels = channels;
    config.fftSize = size;
    config.hop = hop;
    return config;
}

Signal noise(uint32_t channels, std::size_t length) {
    Signal signal(channels, std::vector<float>(length));
    for (uint32_t c = 0; c < channels; ++c) {
        uint32_t seed = 41u + c * 2u;
        for (float& sample : signal[c]) {
            seed = seed * 1664525u + 1013904223u;
            sample = static_cast<float>(seed >> 8) / 16777216.0f - 0.5f;
        }
    }
    return signal;
}

// Scratch pointers are made off-thread; zero-length calls deliberately pass null pointer arrays.
Signal run(spectral::Stft& stft, Signal signal, std::span<const uint32_t> plan,
           spectral::LinkedFrameHandler handler = {}, bool legacy = false, bool alternate = false) {
    std::vector<const float*> in(signal.size());
    std::vector<float*> out(signal.size());
    std::size_t at = 0;
    std::size_t cycle = 0;
    while (at < signal[0].size()) {
        const uint32_t frames = static_cast<uint32_t>(
            std::min<std::size_t>(plan[cycle % plan.size()], signal[0].size() - at));
        for (std::size_t c = 0; c < signal.size(); ++c) {
            in[c] = signal[c].data() + at;
            out[c] = signal[c].data() + at;
        }
        if (legacy || (alternate && cycle % 2 == 0)) {
            stft.process(in.data(), out.data(), frames, {});
        } else {
            stft.processLinked(frames == 0 ? nullptr : in.data(), frames == 0 ? nullptr : out.data(), frames, handler);
        }
        at += frames;
        ++cycle;
    }
    return signal;
}

// One bounded history per frequency bin, shared by all channels and advanced ONCE per frame.
// The gain depends on every channel's current power, including a silent peer's contribution.
struct SharedMask {
    std::vector<float> history;
    uint64_t calls = 0;
    bool shapeOk = true;
    uint32_t channelCount = 0;
    bool ignorePeers = false; // inverse control for the peer-influence relation

    explicit SharedMask(const spectral::StftConfig& config)
        : history(config.fftSize / 2 + 1, 0.0f), channelCount(config.channels) {}

    static void process(void* context, Channels channels) noexcept KEEL_RT {
        auto& self = *static_cast<SharedMask*>(context);
        self.shapeOk &= channels.size() == self.channelCount;
        for (const auto bins : channels) {
            self.shapeOk &= bins.size() == self.history.size();
        }
        ++self.calls;
        for (std::size_t k = 0; k < self.history.size(); ++k) {
            double power = 0.0;
            const std::size_t count = self.ignorePeers ? 1 : channels.size();
            for (std::size_t c = 0; c < count; ++c) {
                const dsp::Complex bin = channels[c][k];
                power += static_cast<double>(bin.re) * static_cast<double>(bin.re) + static_cast<double>(bin.im) * static_cast<double>(bin.im);
            }
            const float level = static_cast<float>(power / (power + 8.0));
            self.history[k] = 0.75f * self.history[k] + 0.25f * level;
            const float gain = 0.25f + 0.75f * self.history[k];
            for (const auto bins : channels) {
                bins[k].re *= gain;
                bins[k].im *= gain;
            }
        }
    }

    spectral::LinkedFrameHandler handler() noexcept { return {&process, this}; }
};

struct CopyPeer {
    uint64_t calls = 0;
    bool shapeOk = true;
    static void process(void* context, Channels channels) noexcept KEEL_RT {
        auto& self = *static_cast<CopyPeer*>(context);
        ++self.calls;
        self.shapeOk &= channels.size() >= 2 && channels[0].size() == channels[1].size();
        if (channels.size() >= 2) {
            for (std::size_t k = 0; k < channels[0].size(); ++k) {
                channels[0][k] = channels[1][k];
            }
        }
    }
    spectral::LinkedFrameHandler handler() noexcept { return {&process, this}; }
};

std::vector<std::vector<uint32_t>> plans(uint32_t hop) {
    std::vector<uint32_t> random(127);
    uint32_t seed = 17;
    for (auto& frames : random) {
        seed = seed * 1664525u + 1013904223u;
        frames = (seed >> 8) % 4097;
    }
    return {{1}, {hop}, {300}, {1000}, {4096}, {65536}, {0, 3, 0, 129, 511, 2}, random};
}

// This opaque call must compile inside an annotated concrete consumer; processLinked's effect
// declaration (and its callback type) cannot depend on inlining its implementation in the product.
void opaqueLinked(spectral::Stft& stft, const float* const* in, float* const* out, uint32_t frames,
                  spectral::LinkedFrameHandler handler) noexcept KEEL_RT {
    stft.processLinked(in, out, frames, handler);
}

} // namespace

KEEL_TEST(spectral_linked_identity_matches_legacy_latency_and_alternating_paths) {
    const base::NonRealtime nrt;
    for (const auto config : {geometry(1, 64, 16), geometry(2), geometry(3, 2048, 512)}) {
        const Signal input = noise(config.channels, 8192);
        spectral::Stft legacy;
        KEEL_REQUIRE(legacy.configure(nrt, config).ok());
        const std::array<uint32_t, 1> one = {1};
        const Signal expected = run(legacy, input, one, {}, true);
        for (const auto& plan : plans(config.hop)) {
            spectral::Stft linked;
            KEEL_REQUIRE(linked.configure(nrt, config).ok());
            const Signal output = run(linked, input, plan);
            KEEL_CHECK(output == expected);
            KEEL_CHECK_EQ(linked.latency(), config.fftSize - 1);
            KEEL_CHECK_EQ(linked.framesProcessed(), legacy.framesProcessed());
            linked.reset();
            KEEL_CHECK(run(linked, input, plan, {}, false, true) == expected);
        }
        for (uint32_t c = 0; c < config.channels; ++c) {
            for (uint32_t i = 0; i < config.fftSize - 1; ++i) {
                KEEL_CHECK_EQ(expected[c][i], 0.0f);
            }
            for (std::size_t i = config.fftSize - 1; i < input[c].size(); ++i) {
                KEEL_CHECK_NEAR(expected[c][i], input[c][i - (config.fftSize - 1)], 2e-6f);
            }
        }
    }
}

KEEL_TEST(spectral_linked_shared_mask_is_identical_under_every_partition) {
    const base::NonRealtime nrt;
    for (const auto config : {geometry(2, 64, 16), geometry(2), geometry(3, 2048, 512)}) {
        const Signal input = noise(config.channels, 8192);
        Signal expected;
        for (const auto& plan : plans(config.hop)) {
            spectral::Stft stft;
            SharedMask mask(config);
            KEEL_REQUIRE(stft.configure(nrt, config).ok());
            const Signal output = run(stft, input, plan, mask.handler());
            if (expected.empty()) {
                expected = output;
            }
            KEEL_CHECK(output == expected);
            KEEL_CHECK(mask.shapeOk);
            KEEL_CHECK_EQ(mask.calls, uint64_t{8192 / config.hop});
            KEEL_CHECK_EQ(stft.framesProcessed(), mask.calls * config.channels);
        }
    }
}

KEEL_TEST(spectral_linked_callback_sees_current_peer_before_any_synthesis) {
    const base::NonRealtime nrt;
    const auto config = geometry(3);
    Signal input = noise(3, 8192);
    std::fill(input[0].begin(), input[0].end(), 0.0f);
    spectral::Stft identity;
    KEEL_REQUIRE(identity.configure(nrt, config).ok());
    const std::array<uint32_t, 1> one = {1};
    // Use the legacy identity as an independent oracle. Using processLinked on both sides
    // would let a missing peer corrupt the reference and the candidate identically.
    const Signal expected = run(identity, input, one, {}, true);
    for (const auto& plan : plans(config.hop)) {
        spectral::Stft stft;
        CopyPeer copy;
        KEEL_REQUIRE(stft.configure(nrt, config).ok());
        const Signal output = run(stft, input, plan, copy.handler());
        KEEL_CHECK(output[0] == expected[1]); // current frame, not prior frame or unanalysed scratch
        KEEL_CHECK(output[1] == expected[1]);
        KEEL_CHECK(output[2] == expected[2]);
        KEEL_CHECK(copy.shapeOk);
        KEEL_CHECK_EQ(copy.calls, uint64_t{32});
    }
}

KEEL_TEST(spectral_linked_shared_mask_preserves_channel_relations_and_uses_peer) {
    const base::NonRealtime nrt;
    const auto config = geometry();
    const std::array<uint32_t, 1> block = {1000};
    auto masked = [&](Signal input, bool ignorePeers = false) {
        spectral::Stft stft;
        SharedMask mask(config);
        mask.ignorePeers = ignorePeers;
        if (!stft.configure(nrt, config).ok()) {
            return Signal{};
        }
        return run(stft, std::move(input), block, mask.handler());
    };
    Signal input = noise(2, 8192);
    const Signal distinct = masked(input);
    KEEL_REQUIRE(!distinct.empty());
    std::swap(input[0], input[1]);
    const Signal swapped = masked(input);
    KEEL_CHECK(distinct[0] == swapped[1]);
    KEEL_CHECK(distinct[1] == swapped[0]);
    input[1] = input[0];
    const Signal dualMono = masked(input);
    KEEL_CHECK(dualMono[0] == dualMono[1]);
    for (auto& sample : input[1]) {
        sample = -sample;
    }
    const Signal antiPhase = masked(input);
    for (std::size_t i = 0; i < antiPhase[0].size(); ++i) {
        KEEL_CHECK_EQ(antiPhase[0][i], -antiPhase[1][i]);
    }
    input = noise(2, 8192);
    Signal silentPeer = input;
    std::fill(silentPeer[1].begin(), silentPeer[1].end(), 0.0f);
    KEEL_CHECK(masked(input)[0] != masked(silentPeer)[0]);
    // A channel-only implementation passes partition/dual-mono checks. This relation must
    // distinguish it, proving the test demands a real same-frame cross-channel decision.
    KEEL_CHECK(masked(input, true)[0] == masked(silentPeer, true)[0]);
}

KEEL_TEST(spectral_linked_copies_and_moves_own_views_after_source_destruction) {
    const base::NonRealtime nrt;
    const auto config = geometry();
    const std::array<uint32_t, 1> block = {777}; // ends between analysis frames
    const Signal prefix = noise(2, 777);
    const Signal suffix = noise(2, 8192);
    spectral::Stft reference;
    CopyPeer referenceCopy;
    KEEL_REQUIRE(reference.configure(nrt, config).ok());
    static_cast<void>(run(reference, prefix, block, referenceCopy.handler()));
    const Signal expected = run(reference, suffix, block, referenceCopy.handler());
    for (uint32_t mode = 0; mode < 4; ++mode) {
        auto source = std::make_unique<spectral::Stft>();
        CopyPeer copy;
        KEEL_REQUIRE(source->configure(nrt, config).ok());
        static_cast<void>(run(*source, prefix, block, copy.handler()));
        spectral::Stft target;
        if (mode == 0) {
            spectral::Stft constructed(*source);
            target = std::move(constructed);
        } else if (mode == 1) {
            KEEL_REQUIRE(target.configure(nrt, geometry(3, 64, 16)).ok());
            target = *source;
        } else if (mode == 2) {
            spectral::Stft constructed(std::move(*source));
            target = std::move(constructed);
        } else {
            target = std::move(*source);
        }
        // Reconfigure and release the original buffers, then destroy the original object.
        KEEL_REQUIRE(source->configure(nrt, geometry(3, 64, 16)).ok());
        source.reset();
        const Signal output = run(target, suffix, block, copy.handler());
        KEEL_CHECK(output == expected);
        KEEL_CHECK_EQ(target.framesProcessed(), reference.framesProcessed());
    }
}

KEEL_TEST(spectral_linked_reset_reconfigure_and_distinct_buffers) {
    const base::NonRealtime nrt;
    spectral::Stft stft;
    const std::array<uint32_t, 1> block = {1000};
    for (const auto config : {geometry(3), geometry(1, 64, 16), geometry(2, 2048, 512)}) {
        KEEL_REQUIRE(stft.configure(nrt, config).ok());
        const Signal input = noise(config.channels, 8192);
        const Signal expected = run(stft, input, block);
        stft.reset();
        KEEL_CHECK_EQ(stft.framesProcessed(), uint64_t{0});
        Signal output(config.channels, std::vector<float>(8192, 7.0f));
        std::vector<const float*> in(config.channels);
        std::vector<float*> out(config.channels);
        for (uint32_t c = 0; c < config.channels; ++c) {
            in[c] = input[c].data();
            out[c] = output[c].data();
        }
        stft.processLinked(in.data(), out.data(), 8192, {});
        KEEL_CHECK(output == expected);
    }
}

namespace {
uint32_t preconditions = 0;
void recordPrecondition(const char*, const char*, const char*, int) noexcept KEEL_RT { ++preconditions; }
} // namespace

KEEL_TEST(spectral_linked_refusal_is_inert_and_recovery_builds_new_views) {
    const base::NonRealtime nrt;
    spectral::Stft stft;
    const auto config = geometry();
    const std::array<uint32_t, 1> block = {1000};
    CopyPeer copy;
    KEEL_REQUIRE(stft.configure(nrt, config).ok());
    static_cast<void>(run(stft, noise(2, 8192), block, copy.handler()));
    const uint64_t count = stft.framesProcessed();
    auto invalid = config;
    invalid.hop = 3;
    KEEL_CHECK(!stft.configure(nrt, invalid).ok());
    std::array<float, 16> output;
    output.fill(7.0f);
    float* out[2] = {output.data(), output.data()}; // no dereference on refusal
    preconditions = 0;
    const auto previousHandler = base::assertHandler();
    base::setAssertHandler(&recordPrecondition);
    stft.processLinked(nullptr, out, 16, copy.handler());
    base::setAssertHandler(previousHandler);
    KEEL_CHECK_EQ(preconditions, KEEL_CHECKS_ENABLED ? 1u : 0u);
    KEEL_CHECK_EQ(stft.framesProcessed(), count);
    KEEL_CHECK_EQ(copy.calls, uint64_t{32});
    for (const auto sample : output) {
        KEEL_CHECK_EQ(sample, 7.0f);
    }
    KEEL_REQUIRE(stft.configure(nrt, geometry(3, 64, 16)).ok());
    copy.calls = 0;
    const Signal result = run(stft, noise(3, 8192), block, copy.handler());
    KEEL_CHECK(result[0] == result[1]);
    KEEL_CHECK(copy.shapeOk);
    KEEL_CHECK_EQ(copy.calls, uint64_t{512});
}

KEEL_TEST(spectral_linked_opaque_callback_and_reset_are_realtime_safe) {
    const base::NonRealtime nrt;
    const auto config = geometry(3);
    spectral::Stft stft;
    SharedMask mask(config);
    KEEL_REQUIRE(stft.configure(nrt, config).ok());
    Signal signal = noise(3, 4096);
    const float* in[3] = {signal[0].data(), signal[1].data(), signal[2].data()};
    float* out[3] = {signal[0].data(), signal[1].data(), signal[2].data()};
    KEEL_CHECK_REALTIME_SAFE("linked frames, shared mask and reset", [&]() noexcept {
        opaqueLinked(stft, nullptr, nullptr, 0, mask.handler());
        opaqueLinked(stft, in, out, 4096, mask.handler());
        stft.reset();
        opaqueLinked(stft, in, out, 4096, mask.handler());
    });
    KEEL_CHECK(mask.shapeOk);
    KEEL_CHECK_EQ(mask.calls, uint64_t{32});
    KEEL_CHECK_EQ(stft.framesProcessed(), uint64_t{48});
}
