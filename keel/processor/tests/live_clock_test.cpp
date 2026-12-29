// The live clock (docs/adr/0053-live-clock.md, Virtual Theremin's ask, its KEEL_AUDIT.md §5.2): the line, the
// filter that draws it through the blocks' start times, and what the Instance promises about Block::live -
// present for blocks processed live, counting the instance's own stream, absent offline and under prefetch,
// and fixed exactly for harnesses, under which a stream placed by it renders the same under every block plan.

#include <keel/base/clock.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/live_clock.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

using namespace keel;
using namespace keel::processor;
using keel::base::NonRealtime;
using keel::processor::testing::GainModel;
using keel::processor::testing::Host;

namespace {

constexpr double kRate = 48000.0;
constexpr double kNominal = 1.0e9 / kRate;

/// A deterministic source of uniform numbers in [0, 1), so every run sees the same jitter.
struct Lcg {
    std::uint64_t state;
    double next() {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<double>(state >> 11) * (1.0 / 9007199254740992.0);
    }
};

/// How the filtered line sat against the true block starts, after it settled.
struct Residuals {
    double mean = 0.0;   ///< the line's constant offset: the callbacks' mean lateness, which is harmless
    double spread = 0.0; ///< the standard deviation around that offset: what reaches a placement
    double low = 0.0;
    double high = 0.0;
    double slopePpm = 0.0; ///< the last slope against the true one, in parts per million
    std::uint32_t epochs = 0;
};

/// Feeds `seconds` of blocks to a filter: block k starts at the true time of its first frame plus the
/// jitter `late(k)`, with sizes from `size(k)`. Residuals are taken after `settle` seconds.
template <class Late, class Size>
Residuals follow(double truePeriod, double seconds, double settle, Late late, Size size) {
    LiveClockFilter filter;
    filter.configure(kRate);
    const double origin = 3.0e12; // a clock that has been up for 50 minutes
    std::uint64_t frame = 0;
    std::vector<double> residuals;
    LiveClock clock{};
    for (std::uint64_t k = 0; static_cast<double>(frame) < seconds * kRate; ++k) {
        const double truth = origin + static_cast<double>(frame) * truePeriod;
        clock = filter.update(frame, static_cast<std::uint64_t>(truth + late(k)));
        if (static_cast<double>(frame) >= settle * kRate) {
            residuals.push_back(static_cast<double>(clock.nanosAt(frame)) - truth);
        }
        frame += size(k);
    }
    Residuals r;
    double sum = 0.0;
    for (const double x : residuals) {
        sum += x;
    }
    r.mean = sum / static_cast<double>(residuals.size());
    double square = 0.0;
    r.low = residuals.front();
    r.high = residuals.front();
    for (const double x : residuals) {
        square += (x - r.mean) * (x - r.mean);
        r.low = std::min(r.low, x);
        r.high = std::max(r.high, x);
    }
    r.spread = std::sqrt(square / static_cast<double>(residuals.size()));
    r.slopePpm = (clock.nanosPerFrame / truePeriod - 1.0) * 1.0e6;
    r.epochs = clock.epoch;
    return r;
}

} // namespace

KEEL_TEST(processor_live_clock_maps_stream_frames_and_times_both_ways) {
    LiveClock line;
    line.frame = 1000;
    line.anchorFrame = 4800;
    line.anchorNanos = 5'000'000'000;
    line.nanosPerFrame = kNominal;
    KEEL_CHECK_NEAR(line.frameAt(5'000'000'000), 4800.0, 1e-9);
    KEEL_CHECK_NEAR(line.frameAt(6'000'000'000), 52800.0, 1e-6);  // a second later
    KEEL_CHECK_NEAR(line.frameAt(4'900'000'000), 0.0, 1e-6);      // before the anchor too
    KEEL_CHECK_EQ(line.nanosAt(52800), std::int64_t{6'000'000'000});
    KEEL_CHECK_EQ(line.nanosAt(0), std::int64_t{4'900'000'000});
    double worst = 0.0;
    for (std::uint64_t f = 0; f < 2'000'000; f += 977) {
        worst = std::max(worst, std::fabs(line.frameAt(line.nanosAt(f)) - static_cast<double>(f)));
    }
    KEEL_CHECK(worst < 1.0e-4); // a nanosecond's rounding is 0.000048 of a frame
}

// What the filter is for: Windows wakes the audio callback late by a varying amount, and a model that placed
// a camera's frames by the raw block starts would carry that jitter into what it plays. Late by 0 to 1.5 ms,
// uniformly, and one block in 97 by a further 8 ms; 64-frame blocks at 48 kHz for 20 seconds.
KEEL_TEST(processor_live_clock_filter_takes_the_callbacks_jitter_out_of_the_line) {
    Lcg random{12345};
    const auto late = [&](std::uint64_t k) { return 1.5e6 * random.next() + (k % 97 == 50 ? 8.0e6 : 0.0); };
    const Residuals r = follow(kNominal, 20.0, 3.0, late, [](std::uint64_t) { return 64u; });
    const double rawSpread = 1.5e6 / std::sqrt(12.0); // the uniform part's alone
    std::printf("    raw jitter %.0f us RMS (and 8 ms outliers); the line: offset %.0f us, spread %.1f us RMS, range %.1f to %.1f us, "
                "slope %+.2f ppm, %u epoch\n",
                rawSpread / 1e3, r.mean / 1e3, r.spread / 1e3, r.low / 1e3, r.high / 1e3, r.slopePpm, r.epochs);
    // What a 30 to 60 frames a second control stream needs is the line steady to well under a millisecond:
    // the camera's own frame interval is 17 to 33 ms, and a 7 Hz vibrato moved 1 ms is 2.5 degrees late.
    KEEL_CHECK_EQ(r.epochs, 1u);               // no outlier restarted it
    KEEL_CHECK(r.spread < 0.2 * rawSpread);     // a 1 Hz loop updated 750 times a second: about 0.09 expected
    KEEL_CHECK(r.high - r.low < 0.5e6);         // half a millisecond end to end, against 9.5 ms of raw range
    KEEL_CHECK(std::fabs(r.slopePpm) < 100.0);  // the slope wanders with the jitter; the line's spread is what matters
}

// The audio device's crystal and the machine's are separate: 200 ppm apart is a bad pair, not an
// impossible one (SYNTHESIS §L). A second-order loop follows a constant drift with no lasting error.
KEEL_TEST(processor_live_clock_filter_follows_a_device_clock_that_drifts_against_the_machines) {
    const double truePeriod = kNominal * (1.0 + 200.0e-6);
    const Residuals r = follow(truePeriod, 20.0, 8.0, [](std::uint64_t) { return 0.0; }, [](std::uint64_t) { return 128u; });
    std::printf("    200 ppm fast: slope %+.3f ppm off, the line within %.2f to %.2f us of the true starts\n", r.slopePpm,
                r.low / 1e3, r.high / 1e3);
    KEEL_CHECK(std::fabs(r.slopePpm) < 1.0);
    KEEL_CHECK(std::fabs(r.low) < 5.0e3 && std::fabs(r.high) < 5.0e3);
}

// Hosts that vary their block sizes (FL Studio, a host that splits blocks at automation): any size from 1 to
// 2048 frames, each block late by up to a millisecond. Long blocks give the loop few, heavy updates, so the
// line is noisier than under regular blocks; it must still stay well inside a millisecond.
KEEL_TEST(processor_live_clock_filter_takes_blocks_of_any_size) {
    Lcg random{777};
    Lcg sizes{4242};
    const auto late = [&](std::uint64_t) { return 1.0e6 * random.next(); };
    const auto size = [&](std::uint64_t) { return 1u + static_cast<std::uint32_t>(sizes.next() * 2048.0); };
    const Residuals r = follow(kNominal, 30.0, 5.0, late, size);
    const double rawSpread = 1.0e6 / std::sqrt(12.0);
    std::printf("    blocks of 1 to 2048 frames: raw %.0f us RMS; the line: spread %.1f us RMS, range %.1f to %.1f us, slope %+.2f ppm, "
                "%u epoch\n",
                rawSpread / 1e3, r.spread / 1e3, r.low / 1e3, r.high / 1e3, r.slopePpm, r.epochs);
    KEEL_CHECK_EQ(r.epochs, 1u);
    KEEL_CHECK(r.spread < 0.5 * rawSpread);
    KEEL_CHECK(r.high - r.low < 1.0e6);
    KEEL_CHECK(std::fabs(r.slopePpm) < 1000.0);
}

KEEL_TEST(processor_live_clock_filter_restarts_after_a_gap_and_keeps_its_slope) {
    LiveClockFilter filter;
    filter.configure(kRate);
    const double drift = 1.0 + 100.0e-6;
    const double origin = 1.0e12;
    std::uint64_t frame = 0;
    for (; frame < 5 * 48000; frame += 256) {
        static_cast<void>(filter.update(frame, static_cast<std::uint64_t>(origin + static_cast<double>(frame) * kNominal * drift)));
    }
    const LiveClock settled = filter.clock();
    KEEL_CHECK_EQ(settled.epoch, 1u);
    KEEL_CHECK_EQ(settled.epochFrame, 0u);
    // A block 5 ms late is jitter, not a gap. On timing this clean it is far outside what the loop has been
    // seeing, so it bends the slope by little.
    const double lateStart = origin + static_cast<double>(frame) * kNominal * drift + 5.0e6;
    const LiveClock late = filter.update(frame, static_cast<std::uint64_t>(lateStart));
    KEEL_CHECK_EQ(late.epoch, 1u);
    const double bent = (late.nanosPerFrame / settled.nanosPerFrame - 1.0) * 1e6;
    KEEL_CHECK(std::fabs(bent) < 10.0);
    frame += 256;
    // The host stops calling for a second: the line starts again at the block that comes after.
    const double resumed = origin + static_cast<double>(frame) * kNominal * drift + 1.0e9;
    const LiveClock after = filter.update(frame, static_cast<std::uint64_t>(resumed));
    KEEL_CHECK_EQ(after.epoch, 2u);
    KEEL_CHECK_EQ(after.epochFrame, frame);
    KEEL_CHECK_EQ(after.anchorFrame, frame);
    KEEL_CHECK_EQ(after.anchorNanos, static_cast<std::int64_t>(resumed + 0.5));
    KEEL_CHECK_NEAR(after.nanosPerFrame, late.nanosPerFrame, 1e-9); // the clocks' ratio survives the gap
    // An asked-for restart (activation, reset, a stretch rendered offline) does the same.
    filter.restart();
    KEEL_CHECK_EQ(filter.update(frame + 256, static_cast<std::uint64_t>(resumed + 256.0 * kNominal)).epoch, 3u);
    std::printf("    a block 5 ms late bent the slope by %+.2f ppm; the slope kept across the gap: %+.1f ppm against nominal\n", bent,
                (after.nanosPerFrame / kNominal - 1.0) * 1e6);
}

namespace {

/// A GainModel that notes what every block said about the live clock.
class LiveWatch : public GainModel {
public:
    struct Seen {
        bool present = false;
        LiveClock clock{};
        base::SamplePosition position = 0;
    };

    [[nodiscard]] base::Status configure(const Configure& configure) {
        seen.reserve(256);
        return GainModel::configure(configure);
    }
    [[nodiscard]] ProcessStatus process(Block& block) noexcept {
        if (seen.size() < seen.capacity()) {
            seen.push_back(Seen{block.live != nullptr, block.live != nullptr ? *block.live : LiveClock{}, block.position});
        }
        return GainModel::process(block);
    }

    std::vector<Seen> seen;
};

/// One frame of a live stream, as Virtual Theremin's link carries one: captured, then published later.
struct StreamFrame {
    std::int64_t captureNanos = 0;
    std::int64_t publishNanos = 0;
    float value = 0.0f;
};

/// A model that plays a live stream the way ADR-0053 says to: at each block it takes the frames published by
/// the block's start, places each at frameAt(capture + delay) and plays a straight line between the places,
/// one value per stream frame, on every output channel. It counts the frames it ever needed and did not have.
class StreamFollower : public GainModel {
public:
    static constexpr std::int64_t kDelayNanos = 150'000'000;

    [[nodiscard]] base::Status configure(const Configure& configure) {
        points_.reserve(1024);
        return GainModel::configure(configure);
    }

    [[nodiscard]] ProcessStatus process(Block& block) noexcept {
        audio::View<float> out = block.outputs[0].audio;
        if (block.live == nullptr || stream_ == nullptr) {
            for (std::uint32_t c = 0; c < out.numChannels(); ++c) {
                for (Frames f = 0; f < block.frames; ++f) {
                    out.data(c)[f] = 0.0f;
                }
            }
            return ProcessStatus::Continue;
        }
        const LiveClock& live = *block.live;
        const std::int64_t now = live.nanosAt(live.frame);
        while (next_ < stream_->size() && (*stream_)[next_].publishNanos <= now && points_.size() < points_.capacity()) {
            const StreamFrame& frame = (*stream_)[next_++];
            points_.push_back(Point{live.frameAt(frame.captureNanos + kDelayNanos), frame.value});
        }
        for (Frames f = 0; f < block.frames; ++f) {
            const double at = static_cast<double>(live.frame + f);
            while (segment_ + 1 < points_.size() && points_[segment_ + 1].at <= at) {
                ++segment_;
            }
            float value = 0.0f;
            if (!points_.empty() && at >= points_[segment_].at) {
                if (segment_ + 1 < points_.size()) {
                    const Point& a = points_[segment_];
                    const Point& b = points_[segment_ + 1];
                    value = a.value + (b.value - a.value) * static_cast<float>((at - a.at) / (b.at - a.at));
                } else {
                    value = points_[segment_].value;
                    // Holding the last place before the stream has ended: a frame it needed was not there yet.
                    missing_ += next_ < stream_->size() ? 1u : 0u;
                }
            }
            for (std::uint32_t c = 0; c < out.numChannels(); ++c) {
                out.data(c)[f] = value;
            }
        }
        return ProcessStatus::Continue;
    }

    void follow(const std::vector<StreamFrame>* stream) noexcept { stream_ = stream; }
    [[nodiscard]] std::uint64_t missing() const noexcept { return missing_; }

private:
    struct Point {
        double at = 0.0;
        float value = 0.0f;
    };
    const std::vector<StreamFrame>* stream_ = nullptr;
    std::vector<Point> points_;
    std::size_t next_ = 0;
    std::size_t segment_ = 0;
    std::uint64_t missing_ = 0;
};

constexpr Frames kMax = 2048;

/// A camera's stream: 30 frames a second, each captured up to 3 ms off its slot and published 15 to 45 ms
/// later, its value a 7 Hz vibrato on a slow glide, starting a quarter of a second into the line.
std::vector<StreamFrame> cameraStream(std::int64_t origin, double seconds) {
    Lcg random{99};
    std::vector<StreamFrame> frames;
    for (int i = 0; i < static_cast<int>(seconds * 30.0); ++i) {
        const double slot = 0.25 + static_cast<double>(i) / 30.0;
        StreamFrame frame;
        frame.captureNanos = origin + static_cast<std::int64_t>((slot + 0.006 * (random.next() - 0.5)) * 1.0e9);
        frame.publishNanos = frame.captureNanos + static_cast<std::int64_t>((0.015 + 0.030 * random.next()) * 1.0e9);
        frame.value = static_cast<float>(0.3 + 0.1 * slot + 0.05 * std::sin(6.283185307179586 * 7.0 * slot));
        frames.push_back(frame);
    }
    return frames;
}

/// Renders `total` frames of the stream through a StreamFollower in blocks from `plan`, under a fixed line.
std::vector<float> renderStream(const std::vector<StreamFrame>& stream, const LiveClock& line, Frames total,
                                const std::vector<Frames>& plan, std::uint64_t& missing) {
    const NonRealtime nrt;
    Host host(nrt, Instance::create<StreamFollower>(nrt, nullHostLink()));
    const bool configured = host.configure(kRate, kMax).ok();
    KEEL_ASSERT(configured);
    static_cast<void>(configured);
    host.instance().fixLiveClock(line);
    StreamFollower* model = host.instance().modelAs<StreamFollower>();
    model->follow(&stream);
    std::vector<float> rendered;
    rendered.reserve(total);
    Frames done = 0;
    for (std::size_t i = 0; done < total; ++i) {
        const Frames frames = std::min<Frames>(plan[i % plan.size()], total - done);
        static_cast<void>(host.process(frames, static_cast<base::SamplePosition>(done)));
        for (Frames f = 0; f < frames; ++f) {
            rendered.push_back(host.output().data(0)[f]);
        }
        done += frames;
    }
    missing = model->missing();
    return rendered;
}

} // namespace

// Block::live follows the instance's own stream: Block::position jumps at a locate and the stream does not.
// It is there for blocks processed live and absent offline and under prefetch, and every restart - after
// those blocks, a reset, a reactivation - is a new epoch on the block where it happens.
KEEL_TEST(processor_block_live_counts_the_stream_and_is_absent_offline_and_prefetched) {
    const NonRealtime nrt;
    Host host(nrt, Instance::create<LiveWatch>(nrt, nullHostLink()));
    KEEL_REQUIRE(host.configure(kRate, 256).ok());
    LiveWatch* model = host.instance().modelAs<LiveWatch>();
    KEEL_REQUIRE(model != nullptr);
    // The clock read around each block: a line that restarts at a block is anchored on the time that
    // block's scope started, which lies between the two readings.
    std::int64_t around[8][2] = {};
    std::size_t index = 0;
    const auto run = [&](Frames frames, base::SamplePosition position, std::uint32_t flags = FlagSteadyTime) {
        around[index][0] = static_cast<std::int64_t>(base::monotonicNanos());
        static_cast<void>(host.process(frames, position, flags));
        around[index][1] = static_cast<std::int64_t>(base::monotonicNanos());
        ++index;
    };
    run(64, 1000);
    run(64, 1064);
    run(128, 0); // a locate to the start of the song
    run(64, 128, FlagSteadyTime | FlagOffline);
    run(64, 192, FlagSteadyTime | FlagPrefetch);
    run(32, 256);
    host.instance().reset();
    run(32, 288);
    KEEL_REQUIRE(host.reactivate(kRate, 256).ok());
    run(16, 5000);

    const std::vector<LiveWatch::Seen>& seen = model->seen;
    KEEL_REQUIRE_EQ(seen.size(), 8u);
    for (const std::size_t restart : {std::size_t{0}, std::size_t{5}, std::size_t{6}, std::size_t{7}}) {
        KEEL_CHECK(seen[restart].clock.anchorNanos >= around[restart][0]);
        KEEL_CHECK(seen[restart].clock.anchorNanos <= around[restart][1]);
    }
    const std::uint64_t expectFrames[] = {0, 64, 128, 0, 0, 384, 416, 0};
    const bool expectPresent[] = {true, true, true, false, false, true, true, true};
    for (std::size_t i = 0; i < seen.size(); ++i) {
        KEEL_CHECK_EQ(seen[i].present, expectPresent[i]);
        if (seen[i].present) {
            KEEL_CHECK_EQ(seen[i].clock.frame, expectFrames[i]);
        }
    }
    const std::uint32_t first = seen[0].clock.epoch;
    KEEL_CHECK_EQ(seen[1].clock.epoch, first);
    KEEL_CHECK_EQ(seen[2].clock.epoch, first);     // the locate moved the position, not the line
    KEEL_CHECK_EQ(seen[5].clock.epoch, first + 1); // after the offline and prefetched blocks
    KEEL_CHECK_EQ(seen[5].clock.epochFrame, 384u);
    KEEL_CHECK_EQ(seen[6].clock.epoch, first + 2); // after the reset
    KEEL_CHECK_EQ(seen[7].clock.epoch, first + 3); // after the reactivation, whose stream starts again
    KEEL_CHECK_EQ(seen[7].clock.epochFrame, 0u);
    KEEL_CHECK(seen[1].clock.nanosPerFrame > 0.99 * kNominal && seen[1].clock.nanosPerFrame < 1.01 * kNominal);
}

// The acceptance Virtual Theremin asked for, in miniature: a camera's stream with known capture times, placed
// by a fixed line and played per sample, renders bit-identically under every block plan - fixed blocks of
// 64 and of 2048, and random blocks from 0 to 2048 frames. The delay covers publication (45 ms), a frame
// interval (40 ms at worst here) and the longest block (43 ms), so no frame is ever needed before it exists.
KEEL_TEST(processor_a_stream_placed_by_a_fixed_live_clock_renders_identically_under_every_block_plan) {
    const std::int64_t origin = 7'000'000'000'000;
    const std::vector<StreamFrame> stream = cameraStream(origin, 3.0);
    LiveClock line;
    line.anchorFrame = 0;
    line.anchorNanos = origin;
    line.nanosPerFrame = kNominal * (1.0 + 37.0e-6); // a device clock a little fast against the machine's
    const Frames total = static_cast<Frames>(3.5 * kRate);
    Lcg random{2026};
    std::vector<Frames> randomPlan;
    for (int i = 0; i < 4000; ++i) {
        const double u = random.next();
        randomPlan.push_back(u < 0.05 ? 0 : static_cast<Frames>(1 + random.next() * 2047.0));
    }
    std::uint64_t missing64 = 0;
    std::uint64_t missingLong = 0;
    std::uint64_t missingRandom = 0;
    const std::vector<float> fixed64 = renderStream(stream, line, total, {64}, missing64);
    const std::vector<float> fixedLong = renderStream(stream, line, total, {kMax}, missingLong);
    const std::vector<float> varied = renderStream(stream, line, total, randomPlan, missingRandom);
    KEEL_REQUIRE_EQ(fixed64.size(), static_cast<std::size_t>(total));
    std::size_t differLong = 0;
    std::size_t differRandom = 0;
    for (std::size_t i = 0; i < fixed64.size(); ++i) {
        differLong += fixed64[i] != fixedLong[i] ? 1u : 0u;
        differRandom += fixed64[i] != varied[i] ? 1u : 0u;
    }
    float peak = 0.0f;
    for (const float x : fixed64) {
        peak = std::max(peak, x);
    }
    std::printf("    %zu frames: %zu differ with blocks of 2048, %zu with random blocks; frames needed before they existed: %llu, %llu, %llu; "
                "peak %.3f\n",
                fixed64.size(), differLong, differRandom, static_cast<unsigned long long>(missing64),
                static_cast<unsigned long long>(missingLong), static_cast<unsigned long long>(missingRandom), static_cast<double>(peak));
    KEEL_CHECK_EQ(differLong, 0u);
    KEEL_CHECK_EQ(differRandom, 0u);
    KEEL_CHECK_EQ(missing64 + missingLong + missingRandom, 0u);
    KEEL_CHECK(peak > 0.3f); // the stream was played, not silence compared with silence
}

// A fixed line is given whatever a block's flags say - a harness renders offline - and unfixing it gives
// the filtered line back.
KEEL_TEST(processor_a_fixed_live_clock_is_given_whatever_the_flags_and_unfixing_gives_the_live_line_back) {
    const NonRealtime nrt;
    Host host(nrt, Instance::create<LiveWatch>(nrt, nullHostLink()));
    KEEL_REQUIRE(host.configure(kRate, 256).ok());
    LiveClock line;
    line.anchorFrame = 10;
    line.anchorNanos = 123'456'789;
    line.nanosPerFrame = kNominal;
    line.epoch = 77;
    host.instance().fixLiveClock(line);
    static_cast<void>(host.process(64, 0, FlagSteadyTime | FlagOffline));
    static_cast<void>(host.process(64, 64));
    host.instance().unfixLiveClock();
    static_cast<void>(host.process(64, 128, FlagSteadyTime | FlagOffline));
    static_cast<void>(host.process(64, 192));
    const std::vector<LiveWatch::Seen>& seen = host.instance().modelAs<LiveWatch>()->seen;
    KEEL_REQUIRE_EQ(seen.size(), 4u);
    KEEL_CHECK(seen[0].present && seen[1].present);
    KEEL_CHECK_EQ(seen[0].clock.anchorNanos, line.anchorNanos);
    KEEL_CHECK_EQ(seen[1].clock.anchorFrame, line.anchorFrame); // the anchor never moves
    KEEL_CHECK_EQ(seen[1].clock.frame, 64u);                    // only the block's frame does
    KEEL_CHECK_EQ(seen[1].clock.epoch, 77u);
    KEEL_CHECK_FALSE(seen[2].present);
    KEEL_CHECK(seen[3].present);
    KEEL_CHECK(seen[3].clock.epoch != 77u);
}
