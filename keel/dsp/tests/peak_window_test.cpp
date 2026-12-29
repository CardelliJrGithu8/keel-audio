#include <keel/dsp/peak_window.hpp>
#include <keel/dsp/rng.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

using namespace keel;

namespace {

using Mode = dsp::PeakWindowMode;

// The definition, evaluated literally: the extremum of the magnitudes of the covered most recent
// samples, where coverage grows by one per tick up to the length and shrinks with the length.
template <class Sample>
struct Reference {
    Mode mode = Mode::Maximum;
    std::uint32_t capacity = 1;
    std::uint32_t length = 1;
    std::uint32_t covered = 0;
    std::vector<Sample> history;

    Sample tick(Sample x) {
        Sample magnitude = std::fabs(x);
        if (!(magnitude <= std::numeric_limits<Sample>::max())) {
            magnitude = std::numeric_limits<Sample>::infinity();
        }
        history.push_back(magnitude);
        covered = std::min(covered + 1, length);
        return value();
    }

    [[nodiscard]] Sample value() const {
        if (covered == 0) {
            return mode == Mode::Maximum ? Sample{0} : std::numeric_limits<Sample>::infinity();
        }
        const auto end = history.end();
        const auto begin = end - static_cast<std::ptrdiff_t>(covered);
        return mode == Mode::Maximum ? *std::max_element(begin, end) : *std::min_element(begin, end);
    }

    void setLength(std::uint32_t requested) {
        length = std::clamp<std::uint32_t>(requested, 1, capacity);
        covered = std::min(covered, length);
    }

    void reset() {
        covered = 0;
        history.clear();
    }
};

// Segments of noise, rising and falling ramps (the wedge's best and worst cases), ties, zeros,
// alternating signs and, when asked, non-finite samples.
template <class Sample>
std::vector<Sample> structuredSignal(std::size_t frames, std::uint64_t seed, bool nonFinite) {
    dsp::Pcg32 rng(seed, 3);
    std::vector<Sample> signal;
    signal.reserve(frames);
    while (signal.size() < frames) {
        const std::uint32_t kind = rng.next() % (nonFinite ? 7u : 6u);
        const std::uint32_t run = 1 + rng.next() % 300;
        const auto start = static_cast<Sample>(rng.unit());
        for (std::uint32_t i = 0; i < run && signal.size() < frames; ++i) {
            const auto step = static_cast<Sample>(i) / static_cast<Sample>(run);
            Sample value{0};
            switch (kind) {
            case 0:
                value = static_cast<Sample>(2.0f * rng.unit() - 1.0f);
                break;
            case 1:
                value = start + step;
                break;
            case 2:
                value = start + Sample{1} - step;
                break;
            case 3:
                value = start;
                break;
            case 4:
                value = Sample{0};
                break;
            case 5:
                value = (i & 1u) != 0 ? -start : start;
                break;
            default:
                value = (i % 3) == 0 ? std::numeric_limits<Sample>::quiet_NaN()
                                     : ((i % 3) == 1 ? -std::numeric_limits<Sample>::infinity() : start);
                break;
            }
            signal.push_back(value);
        }
    }
    return signal;
}

template <class Sample>
void compareWithReference(testing::Context& ctx, std::uint32_t capacity, Mode mode, std::uint64_t seed,
                          bool nonFinite) {
    const base::NonRealtime nrt;
    dsp::PeakWindow<Sample> window;
    KEEL_REQUIRE(window.prepare(nrt, {capacity, mode}));
    Reference<Sample> reference;
    reference.mode = mode;
    reference.capacity = capacity;
    reference.length = capacity;
    const std::vector<Sample> signal = structuredSignal<Sample>(40000, seed, nonFinite);
    dsp::Pcg32 events(seed, 9);
    std::size_t mismatches = 0;
    std::uint32_t mostQueued = 0;
    for (const Sample x : signal) {
        const std::uint32_t roll = events.next() % 4000;
        if (roll < 20) {
            const std::uint32_t length = events.next() % (capacity + 4); // includes 0 and beyond capacity
            window.setLength(length);
            reference.setLength(length);
        } else if (roll == 20) {
            window.reset();
            reference.reset();
        }
        const Sample got = window.tick(x);
        const Sample expected = reference.tick(x);
        mismatches +=
            (got == expected && window.value() == expected && window.covered() == reference.covered &&
             window.length() == reference.length && window.queued() <= window.covered())
                ? 0u
                : 1u;
        mostQueued = std::max(mostQueued, window.queued());
    }
    KEEL_CHECK_EQ(mismatches, std::size_t{0});
    KEEL_CHECK(mostQueued <= capacity);
}

void realtimeWindow(dsp::PeakWindow<float>& window, const float* input, float* output, std::uint32_t frames,
                    std::uint32_t length) noexcept KEEL_RT {
    window.setLength(length);
    window.process(input, output, frames);
    static_cast<void>(window.tick(input[0]));
    static_cast<void>(window.value());
}

void realtimeReset(dsp::PeakWindow<double>& window) noexcept KEEL_RT {
    window.reset();
}

} // namespace

KEEL_TEST(dsp_peak_window_matches_a_brute_force_reference_through_length_changes_and_resets) {
    std::uint64_t seed = 1;
    for (const std::uint32_t capacity : {1u, 2u, 3u, 16u, 97u, 1000u}) {
        for (const Mode mode : {Mode::Maximum, Mode::Minimum}) {
            compareWithReference<float>(ctx, capacity, mode, seed++, false);
            compareWithReference<double>(ctx, capacity, mode, seed++, false);
        }
    }
}

KEEL_TEST(dsp_peak_window_non_finite_samples_read_as_infinity_and_leave_with_the_window) {
    std::uint64_t seed = 100;
    for (const std::uint32_t capacity : {1u, 5u, 64u}) {
        for (const Mode mode : {Mode::Maximum, Mode::Minimum}) {
            compareWithReference<float>(ctx, capacity, mode, seed++, true);
            compareWithReference<double>(ctx, capacity, mode, seed++, true);
        }
    }
    const base::NonRealtime nrt;
    dsp::PeakWindow<float> window;
    KEEL_REQUIRE(window.prepare(nrt, {4, Mode::Maximum}));
    KEEL_CHECK_EQ(window.tick(0.5f), 0.5f);
    KEEL_CHECK(std::isinf(window.tick(std::numeric_limits<float>::quiet_NaN())));
    for (int i = 0; i < 3; ++i) {
        KEEL_CHECK(std::isinf(window.tick(0.25f)));
    }
    KEEL_CHECK_EQ(window.tick(0.25f), 0.25f); // the NaN has left the four-sample window
}

KEEL_TEST(dsp_peak_window_lengthening_grows_the_coverage_and_shortening_drops_the_oldest_at_once) {
    const base::NonRealtime nrt;
    dsp::PeakWindow<float> window;
    KEEL_REQUIRE(window.prepare(nrt, {8, Mode::Maximum}));
    KEEL_CHECK_EQ(window.length(), 8u);
    KEEL_CHECK_EQ(window.value(), 0.0f); // empty
    window.setLength(3);
    for (const float x : {0.9f, 0.1f, 0.2f, 0.3f}) {
        static_cast<void>(window.tick(x));
    }
    KEEL_CHECK_EQ(window.value(), 0.3f); // 0.9 left the three-sample window
    window.setLength(6);
    KEEL_CHECK_EQ(window.covered(), 3u);
    KEEL_CHECK_EQ(window.tick(0.05f), 0.3f); // covers 0.2 0.3 0.05 plus 0.1; 0.9 cannot return
    KEEL_CHECK_EQ(window.covered(), 4u);
    window.setLength(1);
    KEEL_CHECK_EQ(window.value(), 0.05f);
    KEEL_CHECK_EQ(window.queued(), 1u);

    dsp::PeakWindow<double> minimum;
    KEEL_REQUIRE(minimum.prepare(nrt, {4, Mode::Minimum}));
    KEEL_CHECK(std::isinf(minimum.value()));
    KEEL_CHECK_EQ(minimum.tick(-0.5), 0.5);
    KEEL_CHECK_EQ(minimum.tick(0.75), 0.5);
    KEEL_CHECK_EQ(minimum.tick(-0.0), 0.0);
    KEEL_CHECK(!std::signbit(minimum.value()));
    minimum.reset();
    KEEL_CHECK(std::isinf(minimum.value()));
    KEEL_CHECK_EQ(minimum.covered(), 0u);
    KEEL_CHECK_EQ(minimum.length(), 4u);
}

KEEL_TEST(dsp_peak_window_block_runs_equal_single_ticks_in_place_and_for_every_partition) {
    const base::NonRealtime nrt;
    const std::vector<float> signal = structuredSignal<float>(20000, 77, false);
    for (const Mode mode : {Mode::Maximum, Mode::Minimum}) {
        dsp::PeakWindow<float> window;
        KEEL_REQUIRE(window.prepare(nrt, {480, mode}));
        std::vector<float> reference(signal.size());
        for (std::size_t i = 0; i < signal.size(); ++i) {
            reference[i] = window.tick(signal[i]);
        }
        const std::vector<std::vector<std::uint32_t>> plans{
            {1}, {512}, {7, 0, 64, 1, 333}, {31, 33}, {479, 481}, {4096}, {0, 3}, {100, 1, 2, 3, 700}};
        std::size_t identical = 0;
        for (const std::vector<std::uint32_t>& plan : plans) {
            window.reset();
            std::vector<float> output = signal; // in place
            std::size_t frame = 0;
            std::size_t block = 0;
            while (frame < output.size()) {
                const auto frames = static_cast<std::uint32_t>(
                    std::min<std::size_t>(plan[block++ % plan.size()], output.size() - frame));
                window.process(output.data() + frame, output.data() + frame, frames);
                frame += frames;
            }
            identical += output == reference ? 1u : 0u;
        }
        KEEL_CHECK_EQ(identical, plans.size());
    }
}

KEEL_TEST(dsp_peak_window_prepare_validates_and_a_failure_keeps_the_window) {
    const base::NonRealtime nrt;
    dsp::PeakWindow<float> window;
    KEEL_CHECK(!window.prepared());
    KEEL_CHECK(!window.prepare(nrt, {0, Mode::Maximum}));
    KEEL_CHECK(!window.prepare(nrt, {dsp::PeakWindow<float>::kMaxCapacity + 1, Mode::Maximum}));
    KEEL_CHECK(!window.prepare(nrt, {16, static_cast<Mode>(2)}));
    KEEL_CHECK(!window.prepared());
    KEEL_REQUIRE(window.prepare(nrt, {16, Mode::Maximum}));
    window.setLength(5);
    static_cast<void>(window.tick(0.75f));
    static_cast<void>(window.tick(0.25f));
    KEEL_CHECK(!window.prepare(nrt, {0, Mode::Minimum}));
    KEEL_CHECK_EQ(window.capacity(), 16u);
    KEEL_CHECK_EQ(window.length(), 5u);
    KEEL_CHECK_EQ(window.covered(), 2u);
    KEEL_CHECK(window.mode() == Mode::Maximum);
    KEEL_CHECK_EQ(window.value(), 0.75f);
    KEEL_REQUIRE(window.prepare(nrt, {dsp::PeakWindow<float>::kMaxCapacity, Mode::Minimum}));
    KEEL_CHECK_EQ(window.length(), dsp::PeakWindow<float>::kMaxCapacity);
    KEEL_CHECK(std::isinf(window.value()));
}

KEEL_TEST(dsp_peak_window_processing_is_realtime_safe) {
    if (!testing::RealtimeProbe::allocationDetectionAvailable()) {
        KEEL_SKIP("allocation interposition requires Guarded");
    }
    const base::NonRealtime nrt;
    dsp::PeakWindow<float> window;
    dsp::PeakWindow<double> other;
    KEEL_REQUIRE(window.prepare(nrt, {4800, Mode::Minimum}));
    KEEL_REQUIRE(other.prepare(nrt, {64, Mode::Maximum}));
    const std::vector<float> signal = structuredSignal<float>(512, 5, true);
    std::array<float, 512> output{};
    KEEL_CHECK_REALTIME_SAFE("PeakWindow reset, length changes and process", [&]() noexcept {
        realtimeReset(other);
        for (std::uint32_t block = 0; block < 64; ++block) {
            realtimeWindow(window, signal.data(), output.data(), 512, 1 + (block * 997) % 4800);
        }
    });
    KEEL_CHECK(output[511] >= 0.0f);
}
