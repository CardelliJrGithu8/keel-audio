// The offline block loop over an Instance: block plans, events and automation placement,
// zero-length calls, start positions, aliasing, transport, preconditions, realtime safety.

#include <keel/base/rt_guard.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/render/examples/noise_model.hpp>
#include <keel/render/renderer.hpp>
#include <keel/testing/test.hpp>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace keel;
using keel::base::NonRealtime;
using keel::processor::testing::GainModel;
using keel::render::AudioFile;
using keel::render::BlockPlan;
using keel::render::RenderOptions;
using keel::render::RenderStats;
using keel::render::Timeline;

namespace {

constexpr double kRate = 48000.0;
constexpr base::Frames kMax = 256;

/// Records what every block delivered: positions, frame counts, event frames, transport positions.
class ProbeModel : public processor::ModelBase {
public:
    [[nodiscard]] static const params::Table& table() {
        static const params::Table kTable = params::Table::Builder().build();
        return kTable;
    }
    [[nodiscard]] static const processor::Spec& spec() {
        static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo()};
        static constexpr processor::BusSpec kBuses[] = {
            processor::BusSpec{"in", processor::BusDirection::Input, processor::BusKind::Main,
                               std::span<const audio::ChannelLayout>(kLayouts), false, processor::BusSpec::kNoPair},
            processor::BusSpec{"out", processor::BusDirection::Output, processor::BusKind::Main,
                               std::span<const audio::ChannelLayout>(kLayouts), false, 0},
        };
        static const processor::Spec kSpec = [] {
            processor::Spec spec;
            spec.id = "org.keel.test.probe";
            spec.name = "Probe";
            spec.buses = std::span<const processor::BusSpec>(kBuses);
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"probe", 1};
            return spec;
        }();
        return kSpec;
    }
    struct Record {
        base::SamplePosition position;
        base::Frames frames;
        std::vector<base::Frames> eventFrames;
        std::vector<std::int16_t> keys;
        bool hadTransport;
        base::SamplePosition transportPosition;
    };
    explicit ProbeModel(std::vector<Record>* records) noexcept : records_(records) {}

    [[nodiscard]] base::Status configure(const processor::Configure&) { return base::Status::success(); }
    [[nodiscard]] processor::ProcessStatus process(processor::Block& block) noexcept {
        Record record{block.position, block.frames, {}, {}, block.transport != nullptr,
                      block.transport != nullptr ? block.transport->samplePosition : 0};
        if (block.eventsIn != nullptr) {
            for (const events::Event& event : *block.eventsIn) {
                record.eventFrames.push_back(event.frame);
                record.keys.push_back(event.noteId() != nullptr ? event.noteId()->key : std::int16_t{-1});
            }
        }
        records_->push_back(record); // test-only model: it allocates on purpose, so its tests skip the RT check
        return processor::ProcessStatus::Continue;
    }

private:
    std::vector<Record>* records_;
};

static_assert(processor::Model<ProbeModel>);

/// Records what Block::live said in every block (docs/adr/0053-live-clock.md).
class LiveProbe : public processor::ModelBase {
public:
    struct Seen {
        bool present = false;
        std::uint64_t frame = 0;
        std::int64_t anchorNanos = 0;
        base::Frames frames = 0;
    };
    [[nodiscard]] static const processor::Spec& spec() { return ProbeModel::spec(); }
    explicit LiveProbe(std::vector<Seen>* seen) noexcept : seen_(seen) {}

    [[nodiscard]] base::Status configure(const processor::Configure&) { return base::Status::success(); }
    [[nodiscard]] processor::ProcessStatus process(processor::Block& block) noexcept {
        const processor::LiveClock* live = block.live;
        // A test-only model: it allocates on purpose, so its tests skip the RT check.
        seen_->push_back(Seen{live != nullptr, live != nullptr ? live->frame : 0, live != nullptr ? live->anchorNanos : 0, block.frames});
        return processor::ProcessStatus::Continue;
    }

private:
    std::vector<Seen>* seen_;
};

static_assert(processor::Model<LiveProbe>);

/// A model with a worker thread of its own, as UnReal Reverb's realtime mode has: each process() hands its worker
/// `workerAllocations` allocations and waits until they are made, so that they fall inside the call, and makes
/// `ownAllocations` of its own. Test-only: it allocates on purpose, so its renders turn the realtime check off.
class WorkerModel : public processor::ModelBase {
public:
    [[nodiscard]] static const processor::Spec& spec() { return ProbeModel::spec(); }

    WorkerModel(int workerAllocations, int ownAllocations)
        : workerAllocations_(workerAllocations), ownAllocations_(ownAllocations), worker_([this] { run(); }) {}
    ~WorkerModel() {
        stop_.store(true, std::memory_order_release);
        worker_.join();
    }
    WorkerModel(const WorkerModel&) = delete;
    WorkerModel& operator=(const WorkerModel&) = delete;

    [[nodiscard]] base::Status configure(const processor::Configure&) { return base::Status::success(); }
    [[nodiscard]] processor::ProcessStatus process(processor::Block& block) noexcept {
        for (int i = 0; i < ownAllocations_; ++i) {
            own_ = std::make_unique<int>(i);
        }
        if (workerAllocations_ > 0) {
            request_.store(workerAllocations_, std::memory_order_release);
            // Bounded: a worker that never answers shows in the count, not as a hang.
            for (long spin = 0; spin < 200000000L && request_.load(std::memory_order_acquire) != 0; ++spin) {
            }
        }
        if (!block.inputs.empty() && !block.outputs.empty()) {
            const audio::View<const float> in = block.inputs[0].audio;
            const audio::View<float> out = block.outputs[0].audio;
            const std::uint32_t channels = in.numChannels() < out.numChannels() ? in.numChannels() : out.numChannels();
            for (std::uint32_t c = 0; c < channels; ++c) {
                for (base::Frames f = 0; f < block.frames; ++f) {
                    out.at(c, f) = in.at(c, f);
                }
            }
        }
        return processor::ProcessStatus::Continue;
    }

private:
    void run() {
        while (!stop_.load(std::memory_order_acquire)) {
            const int asked = request_.load(std::memory_order_acquire);
            if (asked > 0) {
                for (int i = 0; i < asked; ++i) {
                    kept_ = std::make_unique<int>(i);
                }
                request_.store(0, std::memory_order_release);
            } else {
                std::this_thread::yield();
            }
        }
    }

    int workerAllocations_;
    int ownAllocations_;
    std::atomic<int> request_{0};
    std::atomic<bool> stop_{false};
    std::unique_ptr<int> own_;
    std::unique_ptr<int> kept_;
    std::thread worker_; // last, so that everything it reads exists before it starts
};

static_assert(processor::Model<WorkerModel>);

struct Rig {
    NonRealtime nrt;
    processor::HostLink link;
    std::unique_ptr<processor::Instance> instance;
    processor::BusConfig buses[2];

    template <class M, class... Args>
    explicit Rig(std::type_identity<M>, Args&&... args) : instance(processor::Instance::create<M>(nrt, link, std::forward<Args>(args)...)) {
        buses[0] = processor::BusConfig{audio::ChannelLayout::stereo(), true};
        buses[1] = processor::BusConfig{audio::ChannelLayout::stereo(), true};
        processor::Configure configure;
        configure.sampleRate = kRate;
        configure.maxFrames = kMax;
        configure.buses = std::span<const processor::BusConfig>(buses, M::spec().buses.size());
        configure.mode = processor::RenderMode::Offline;
        configure.nrt = &nrt;
        static_cast<void>(instance->configure(configure));
        static_cast<void>(instance->activate());
    }
};

AudioFile ramp(std::uint32_t channels, std::int64_t frames) {
    AudioFile audio;
    audio.sampleRate = kRate;
    audio.resize(channels, frames);
    for (std::uint32_t c = 0; c < channels; ++c) {
        for (std::int64_t f = 0; f < frames; ++f) {
            audio.channels[c][static_cast<std::size_t>(f)] = 0.001f * static_cast<float>(f) + static_cast<float>(c);
        }
    }
    return audio;
}

std::size_t firstDifference(const AudioFile& a, const AudioFile& b) {
    if (a.numChannels() != b.numChannels() || a.numFrames() != b.numFrames()) {
        return 0;
    }
    for (std::uint32_t c = 0; c < a.numChannels(); ++c) {
        for (std::int64_t f = 0; f < a.numFrames(); ++f) {
            if (a.at(c, f) != b.at(c, f)) {
                return static_cast<std::size_t>(f) + 1;
            }
        }
    }
    return static_cast<std::size_t>(a.numFrames()) + 1;
}

} // namespace

// RenderOptions::liveClock (docs/adr/0053-live-clock.md): an offline render gives no block a live line, as
// offline must, unless the render fixes one; then every block has it, zero-length ones included, with one
// anchor throughout and the block's own frame on the instance's stream. The next render without it is
// offline again.
KEEL_TEST(render_a_fixed_live_clock_reaches_every_block_of_that_render_and_no_other) {
    std::vector<LiveProbe::Seen> seen;
    Rig rig(std::type_identity<LiveProbe>{}, &seen);
    const AudioFile input = ramp(2, 1000);
    RenderOptions options;
    options.realtimeCheck = false;
    processor::LiveClock line;
    line.anchorNanos = 42'000'000;
    line.nanosPerFrame = 1.0e9 / kRate;
    options.liveClock = line;
    Timeline timeline;
    AudioFile output;
    RenderStats stats;
    std::string error;
    KEEL_REQUIRE(render::render(*rig.instance, BlockPlan::sequence({0, 100, 7, kMax}), timeline, options, input, 0, output, stats, error));
    KEEL_REQUIRE(!seen.empty());
    std::uint64_t frame = 0;
    bool consecutive = true;
    bool anchored = true;
    for (const LiveProbe::Seen& s : seen) {
        KEEL_CHECK(s.present);
        consecutive = consecutive && s.frame == frame;
        anchored = anchored && s.anchorNanos == line.anchorNanos;
        frame += s.frames;
    }
    KEEL_CHECK(consecutive);
    KEEL_CHECK(anchored);
    KEEL_CHECK_EQ(frame, 1000u);

    seen.clear();
    options.liveClock.reset();
    KEEL_REQUIRE(render::render(*rig.instance, BlockPlan::fixed(kMax), timeline, options, input, 0, output, stats, error));
    KEEL_REQUIRE(!seen.empty());
    for (const LiveProbe::Seen& s : seen) {
        KEEL_CHECK_FALSE(s.present); // offline, and nothing fixed: no line
    }
}

KEEL_TEST(render_gain_passes_input_through_under_every_plan_without_allocating) {
    const AudioFile input = ramp(2, 3000);
    const std::vector<BlockPlan> plans{BlockPlan::fixed(kMax), BlockPlan::sequence({0, 100, 0, 7, kMax}),
                                       BlockPlan::random(1, kMax, 3), BlockPlan::pathological(kMax)};
    for (const BlockPlan& plan : plans) {
        Rig rig(std::type_identity<GainModel>{});
        Timeline timeline;
        RenderOptions options;
        AudioFile output;
        RenderStats stats;
        std::string error;
        KEEL_REQUIRE(render::render(*rig.instance, plan, timeline, options, input, 0, output, stats, error));
        KEEL_CHECK_EQ(firstDifference(output, input), static_cast<std::size_t>(input.numFrames()) + 1);
        KEEL_CHECK_EQ(stats.rtViolations, 0u);
        if (base::guard::isCompiledIn()) {
            KEEL_CHECK_EQ(stats.allocations, 0u);
        }
        KEEL_CHECK(stats.blocks.count > 0);
        KEEL_CHECK(stats.blocks.smallest >= 1);
        KEEL_CHECK(stats.blocks.largest <= kMax);
        KEEL_CHECK_NEAR(stats.peak, input.at(1, 2999), 1e-6f);
        KEEL_CHECK_EQ(stats.nonFiniteSamples, 0);
        KEEL_CHECK_EQ(stats.statusCounts[0], static_cast<std::uint64_t>(stats.blocks.count + stats.zeroLengthCalls));
    }
}

// UnReal Reverb, 2026-09-28: its Guarded gate read 450 "allocations in process()" and no realtime violation, because
// its realtime mode's worker allocated while process() ran and the count was every thread's. The count is the calling
// thread's own now: a worker's allocations read 0, and the model's own read exactly what it made.
KEEL_TEST(render_counts_the_allocations_of_the_thread_that_calls_process_alone) {
    if (!base::guard::isCompiledIn()) {
        std::printf("    the allocation interposition is not in this build: nothing is counted\n");
        ctx.pass();
        return;
    }
    const AudioFile input = ramp(2, 1024);
    const auto renderWith = [&](int worker, int own, RenderStats& stats) {
        Rig rig(std::type_identity<WorkerModel>{}, worker, own);
        Timeline timeline;
        RenderOptions options;
        options.realtimeCheck = false; // the model allocates on purpose
        AudioFile output;
        std::string error;
        return render::render(*rig.instance, BlockPlan::fixed(kMax), timeline, options, input, 0, output, stats, error);
    };
    RenderStats workerOnly;
    RenderStats ownOnly;
    RenderStats both;
    KEEL_REQUIRE(renderWith(5, 0, workerOnly));
    KEEL_REQUIRE(renderWith(0, 3, ownOnly));
    KEEL_REQUIRE(renderWith(5, 3, both));
    const auto calls = [](const RenderStats& stats) {
        return static_cast<std::uint64_t>(stats.blocks.count) + static_cast<std::uint64_t>(stats.zeroLengthCalls);
    };
    std::printf("    %llu calls each; a worker making 5 a call: %llu; the model making 3 a call: %llu; both: %llu\n",
                static_cast<unsigned long long>(calls(workerOnly)), static_cast<unsigned long long>(workerOnly.allocations),
                static_cast<unsigned long long>(ownOnly.allocations), static_cast<unsigned long long>(both.allocations));
    KEEL_CHECK(calls(workerOnly) > 0u);
    KEEL_CHECK_EQ(workerOnly.allocations, 0u);
    KEEL_CHECK_EQ(ownOnly.allocations, 3u * calls(ownOnly));
    KEEL_CHECK_EQ(both.allocations, 3u * calls(both));
}

KEEL_TEST(render_automation_and_notes_arrive_at_absolute_times_whatever_the_plan) {
    const AudioFile input = ramp(2, 2048);
    const std::uint32_t gain = GainModel::table().indexOf(GainModel::kGainId).value();
    const std::vector<BlockPlan> plans{BlockPlan::fixed(kMax), BlockPlan::fixed(1), BlockPlan::sequence({13, 0, 5, 128, 77}),
                                       BlockPlan::random(1, kMax, 11)};
    AudioFile reference;
    for (std::size_t p = 0; p < plans.size(); ++p) {
        Rig rig(std::type_identity<GainModel>{});
        Timeline timeline;
        // The gain is unsmoothed, so each point steps it at its own frame (ADR-0007, amended 2026-10-09;
        // until then at the tick at or after it, 1024 and 1504 at interval 32).
        timeline.point(1000, gain, 2.0f);
        timeline.point(1500, gain, 0.5f);
        timeline.noteOn(700, 60);
        timeline.noteOff(900, 60);
        timeline.sort();
        RenderOptions options;
        AudioFile output;
        RenderStats stats;
        std::string error;
        KEEL_REQUIRE(render::render(*rig.instance, plans[p], timeline, options, input, 0, output, stats, error));
        KEEL_CHECK_EQ(output.at(0, 999), input.at(0, 999));
        KEEL_CHECK_NEAR(output.at(0, 1000), input.at(0, 1000) * 2.0f, 1e-6f);
        KEEL_CHECK_NEAR(output.at(0, 1499), input.at(0, 1499) * 2.0f, 1e-6f);
        KEEL_CHECK_NEAR(output.at(0, 1500), input.at(0, 1500) * 0.5f, 1e-6f);
        KEEL_CHECK_EQ(stats.droppedAutomation, 0u);
        KEEL_CHECK_EQ(stats.droppedEvents, 0u);
        if (p == 0) {
            reference = output;
        } else {
            KEEL_CHECK_EQ(firstDifference(output, reference), static_cast<std::size_t>(input.numFrames()) + 1);
        }
        KEEL_CHECK_EQ(rig.instance->values().get(gain), 0.5f); // host values are authoritative
    }
}

namespace {

struct LastHostValue final : params::Listener {
    float plain = -1.0f;
    int heard = 0;
    void parameterChanged(std::uint32_t, float value, params::EditSource source) override {
        if (source == params::EditSource::Host) {
            plain = value;
            ++heard;
        }
    }
};

} // namespace

// RenderOptions::publishSnapshots was deprecated on 2026-10-03 and stays for one release (docs/SDK.md §5):
// the instance publishes after every block now, so this test sets it only to show that it changes nothing.
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
KEEL_TEST(render_leaves_control_the_hosts_last_value_whatever_the_deprecated_option_says) {
    // processor::Instance publishes the parameter snapshot after every block (ADR-0007, amended
    // 2026-10-03), so a render with the default options leaves Control what the timeline last set,
    // and the deprecated option, which used to add a publication of its own, changes neither the
    // audio nor what Control hears.
    const AudioFile input = ramp(2, 2048);
    const std::uint32_t gain = GainModel::table().indexOf(GainModel::kGainId).value();
    AudioFile outputs[2];
    for (int asked = 0; asked < 2; ++asked) {
        Rig rig(std::type_identity<GainModel>{});
        LastHostValue listener;
        rig.instance->bridge().addListener(&listener);
        Timeline timeline;
        timeline.point(1000, gain, 2.0f);
        timeline.point(1500, gain, 0.5f);
        timeline.sort();
        RenderOptions options;
        options.publishSnapshots = asked == 1;
        RenderStats stats;
        std::string error;
        KEEL_REQUIRE(render::render(*rig.instance, BlockPlan::fixed(kMax), timeline, options, input, 0, outputs[asked], stats, error));
        const bool fresh = rig.instance->bridge().poll();
        const std::uint64_t block = rig.instance->bridge().latestSnapshot().block;
        std::printf("    publishSnapshots %s: poll() %s, Control heard %d host value(s), the last %.3f; snapshot of block %llu "
                    "after %lld blocks\n",
                    asked == 1 ? "true " : "false", fresh ? "true" : "false", listener.heard, static_cast<double>(listener.plain),
                    static_cast<unsigned long long>(block), static_cast<long long>(stats.blocks.count));
        KEEL_CHECK(fresh);
        KEEL_CHECK_EQ(listener.heard, 1); // the newest snapshot only: polled once, after the render
        KEEL_CHECK_EQ(listener.plain, 0.5f);
        KEEL_CHECK_EQ(block, static_cast<std::uint64_t>(stats.blocks.count));
        rig.instance->bridge().removeListener(&listener);
    }
    KEEL_CHECK_EQ(firstDifference(outputs[0], outputs[1]), static_cast<std::size_t>(input.numFrames()) + 1);
}
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

KEEL_TEST(render_probe_sees_block_relative_events_positions_and_transport) {
    std::vector<ProbeModel::Record> records;
    Rig rig(std::type_identity<ProbeModel>{}, &records);
    Timeline timeline;
    timeline.noteOn(5, 60);     // before the start position: delivered at frame 0 of the first block
    timeline.noteOn(40, 61);    // frame 3 of the first block (positions start at 37)
    timeline.noteOn(300, 62);   // third block of 100: positions 237..336, frame 63
    timeline.noteOff(1000, 62); // beyond the end: never delivered
    events::Transport transport;
    transport.hasTempo = true;
    transport.hasPosition = true;
    transport.playing = true;
    transport.bpm = 120.0;
    transport.samplePosition = 1000;
    timeline.transport = transport;
    timeline.sort();

    const AudioFile input = ramp(2, 500);
    RenderOptions options;
    options.realtimeCheck = false; // the probe allocates while recording
    options.startPosition = 37;
    AudioFile output;
    RenderStats stats;
    std::string error;
    KEEL_REQUIRE(render::render(*rig.instance, BlockPlan::fixed(100), timeline, options, input, 0, output, stats, error));
    KEEL_REQUIRE_EQ(records.size(), 5u);
    KEEL_CHECK_EQ(records[0].position, 37);
    KEEL_CHECK_EQ(records[0].frames, 100u);
    KEEL_REQUIRE_EQ(records[0].eventFrames.size(), 2u);
    KEEL_CHECK_EQ(records[0].eventFrames[0], 0u);
    KEEL_CHECK_EQ(records[0].keys[0], 60);
    KEEL_CHECK_EQ(records[0].eventFrames[1], 3u);
    KEEL_CHECK_EQ(records[0].keys[1], 61);
    KEEL_CHECK_EQ(records[1].eventFrames.size(), 0u);
    KEEL_REQUIRE_EQ(records[2].eventFrames.size(), 1u);
    KEEL_CHECK_EQ(records[2].position, 237);
    KEEL_CHECK_EQ(records[2].eventFrames[0], 63u);
    KEEL_CHECK_EQ(records[2].keys[0], 62);
    KEEL_CHECK_EQ(records[4].eventFrames.size(), 0u);
    for (std::size_t b = 0; b < records.size(); ++b) {
        KEEL_CHECK(records[b].hadTransport);
        KEEL_CHECK_EQ(records[b].transportPosition, 1000 + static_cast<base::SamplePosition>(b) * 100);
    }
    KEEL_CHECK_EQ(stats.droppedEvents, 0u);
}

KEEL_TEST(render_zero_length_calls_and_start_positions_do_not_change_the_output) {
    const AudioFile input = ramp(2, 1500);
    AudioFile reference;
    {
        Rig rig(std::type_identity<GainModel>{});
        Timeline timeline;
        RenderOptions options;
        RenderStats stats;
        std::string error;
        KEEL_REQUIRE(render::render(*rig.instance, BlockPlan::fixed(kMax), timeline, options, input, 0, reference, stats, error));
        KEEL_CHECK_EQ(stats.zeroLengthCalls, 0);
    }
    {
        Rig rig(std::type_identity<GainModel>{});
        Timeline timeline;
        RenderOptions options;
        options.zeroLengthEvery = 2;
        options.startPosition = 37;
        AudioFile output;
        RenderStats stats;
        std::string error;
        KEEL_REQUIRE(render::render(*rig.instance, BlockPlan::fixed(kMax), timeline, options, input, 0, output, stats, error));
        KEEL_CHECK(stats.zeroLengthCalls > 0);
        KEEL_CHECK_EQ(stats.zeroLengthCalls, (stats.blocks.count + 1) / 2);
        KEEL_CHECK_EQ(firstDifference(output, reference), static_cast<std::size_t>(input.numFrames()) + 1);
    }
}

KEEL_TEST(render_start_position_shifts_a_position_hashed_model) {
    using keel::render::examples::NoiseModel;
    AudioFile fromZero;
    AudioFile fromThirtySeven;
    {
        Rig rig(std::type_identity<NoiseModel>{});
        Timeline timeline;
        RenderOptions options;
        RenderStats stats;
        std::string error;
        KEEL_REQUIRE(render::render(*rig.instance, BlockPlan::fixed(kMax), timeline, options, AudioFile{}, 1000, fromZero, stats, error));
        KEEL_CHECK_EQ(fromZero.numChannels(), 2u);
        KEEL_CHECK_EQ(fromZero.numFrames(), 1000);
        KEEL_CHECK(stats.rms > 0.1);
    }
    {
        Rig rig(std::type_identity<NoiseModel>{});
        Timeline timeline;
        RenderOptions options;
        options.startPosition = 37;
        RenderStats stats;
        std::string error;
        KEEL_REQUIRE(render::render(*rig.instance, BlockPlan::sequence({5, 100, 1}), timeline, options, AudioFile{}, 1000, fromThirtySeven, stats, error));
    }
    bool shifted = true;
    for (std::int64_t f = 0; f + 37 < 1000; ++f) {
        if (fromThirtySeven.at(0, f) != fromZero.at(0, f + 37) || fromThirtySeven.at(1, f) != fromZero.at(1, f + 37)) {
            shifted = false;
        }
    }
    KEEL_CHECK(shifted);
}

KEEL_TEST(render_in_place_aliases_only_when_the_model_allows_it) {
    const AudioFile input = ramp(2, 700);
    const std::uint32_t gain = GainModel::table().indexOf(GainModel::kGainId).value();
    {
        Rig rig(std::type_identity<GainModel>{});
        rig.instance->values().set(gain, 2.0f);
        Timeline timeline;
        RenderOptions options;
        options.inPlace = true;
        AudioFile output;
        RenderStats stats;
        std::string error;
        KEEL_REQUIRE(render::render(*rig.instance, BlockPlan::fixed(100), timeline, options, input, 0, output, stats, error));
        KEEL_CHECK(stats.aliased);
        bool doubled = true;
        for (std::int64_t f = 0; f < 700; ++f) {
            if (output.at(1, f) != input.at(1, f) * 2.0f) {
                doubled = false;
            }
        }
        KEEL_CHECK(doubled);
    }
    {
        using keel::render::examples::NoiseModel;
        Rig rig(std::type_identity<NoiseModel>{});
        Timeline timeline;
        RenderOptions options;
        options.inPlace = true;
        AudioFile output;
        RenderStats stats;
        std::string error;
        KEEL_REQUIRE(render::render(*rig.instance, BlockPlan::fixed(100), timeline, options, AudioFile{}, 300, output, stats, error));
        KEEL_CHECK_FALSE(stats.aliased);
    }
}

KEEL_TEST(render_preconditions_are_reported_before_the_instance_runs) {
    const AudioFile input = ramp(2, 100);
    Timeline timeline;
    RenderOptions options;
    AudioFile output;
    RenderStats stats;
    std::string error;

    Rig rig(std::type_identity<GainModel>{});
    rig.instance->deactivate();
    KEEL_CHECK_FALSE(render::render(*rig.instance, BlockPlan::fixed(kMax), timeline, options, input, 0, output, stats, error));
    KEEL_CHECK(!error.empty());
    KEEL_CHECK(rig.instance->activate().ok());

    KEEL_CHECK_FALSE(render::render(*rig.instance, BlockPlan::fixed(kMax), timeline, options, ramp(3, 100), 0, output, stats, error));
    KEEL_CHECK_FALSE(render::render(*rig.instance, BlockPlan::fixed(kMax + 1), timeline, options, input, 0, output, stats, error));

    Timeline unsorted;
    unsorted.point(500, 0, 1.0f);
    unsorted.point(100, 0, 1.0f);
    KEEL_CHECK_FALSE(render::render(*rig.instance, BlockPlan::fixed(kMax), unsorted, options, input, 0, output, stats, error));
    unsorted.sort();
    KEEL_CHECK(unsorted.isSorted());
    KEEL_CHECK(render::render(*rig.instance, BlockPlan::fixed(kMax), unsorted, options, input, 0, output, stats, error));

    options.measure = true;
    KEEL_CHECK(render::render(*rig.instance, BlockPlan::fixed(50), timeline, options, input, 0, output, stats, error));
    KEEL_CHECK(stats.blocks.p50Micros >= 0.0);
    KEEL_CHECK(stats.blocks.worstIndex >= 0);
    KEEL_CHECK(render::describe(stats).find("blocks:") != std::string::npos);
}

// keel-render's own percentile is index ceil(0.99 n) - 1, so up to 99 blocks p99 is the worst block,
// and below 299 blocks the times are not even 95 % likely to include one above the true 99th percentile.
// The default `keel profile` (188 blocks) is always in that range, so the report must say so.
KEEL_TEST(render_marks_an_underpowered_p99) {
    Rig rig(std::type_identity<GainModel>{});
    Timeline timeline;
    RenderOptions options;
    options.measure = true;
    AudioFile output;
    RenderStats stats;
    std::string error;
    // 99 blocks of 50 frames: whatever the times, the p99 is the largest of them.
    KEEL_REQUIRE(render::render(*rig.instance, BlockPlan::fixed(50), timeline, options, AudioFile{}, 99 * 50, output, stats, error));
    KEEL_REQUIRE_EQ(stats.blocks.count, std::int64_t{99});
    KEEL_CHECK_EQ(stats.blocks.p99Micros, stats.blocks.worstMicros);
    KEEL_CHECK(stats.blocks.p99Underpowered());
    const std::string short99 = render::describe(stats);
    KEEL_CHECK(short99.find(" us*, worst") != std::string::npos);
    KEEL_CHECK(short99.find("* p99 from 99 blocks, fewer than 299: too few to be 95 % likely to "
                            "contain a block above the true 99th percentile") != std::string::npos);
    KEEL_CHECK(short99.find("below 100 blocks it is the worst block") != std::string::npos);

    // The clause's boundary: at 100 blocks the index is ceil(99.0) - 1 = 98, no longer the last, so
    // the mark stays and the worst-block clause goes.
    RenderStats hundred;
    hundred.blocks.count = 100;
    hundred.blocks.worstIndex = 5;
    const std::string text100 = render::describe(hundred);
    KEEL_CHECK(text100.find(" us*, worst") != std::string::npos);
    KEEL_CHECK(text100.find("* p99 from 100 blocks, fewer than 299") != std::string::npos);
    KEEL_CHECK(text100.find("worst block\n") == std::string::npos);

    // The documented default profile's count: marked, and no longer necessarily the worst block.
    RenderStats profile;
    profile.blocks.count = 188;
    profile.blocks.worstIndex = 17;
    const std::string text188 = render::describe(profile);
    KEEL_CHECK(profile.blocks.p99Underpowered());
    KEEL_CHECK(text188.find(" us*, worst") != std::string::npos);
    KEEL_CHECK(text188.find("* p99 from 188 blocks, fewer than 299") != std::string::npos);
    KEEL_CHECK(text188.find("worst block\n") == std::string::npos);

    // At the floor the mark goes, and nothing claims the value is certified.
    RenderStats enough;
    enough.blocks.count = render::kP99TailBlocks;
    enough.blocks.worstIndex = 3;
    KEEL_CHECK_FALSE(enough.blocks.p99Underpowered());
    const std::string text299 = render::describe(enough);
    KEEL_CHECK(text299.find('*') == std::string::npos);
    KEEL_CHECK(text299.find(" us, worst") != std::string::npos);
    KEEL_CHECK_EQ(render::kP99TailBlocks, std::int64_t{299});
    KEEL_CHECK_EQ(render::kP99TailBlocks, static_cast<std::int64_t>(std::ceil(std::log(0.05) / std::log(0.99))));
}
