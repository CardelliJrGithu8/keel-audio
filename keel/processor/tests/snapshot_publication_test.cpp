// Who publishes the parameter snapshot (ADR-0007, amended 2026-10-03): processor::Instance, once
// after every block it processes - whatever the model answers - and once after every flush it runs
// once configured. Control hears it in ValueStore::poll and nowhere else. Until that date nothing in
// Instance published, so host automation that reached a plug-in only through its audio thread moved
// the store and never an editor (Chaos Engine, Codex's review of 2026-10-02). NOTHING HERE PUBLISHES
// BY HAND, which is what hid the gap.

#include <keel/params/pipeline.hpp>
#include <keel/params/spec.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/history.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/rt/scope.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace keel;
using namespace keel::processor;
using keel::processor::testing::Host;

namespace {

constexpr double kRate = 48000.0;
constexpr Frames kMax = 64;

/// One plain parameter and one that glides (10 ms linear), output = input * glide, and the status
/// the test chooses.
class StatusModel : public ModelBase {
public:
    static constexpr params::Id kLevelId = params::Id::of("status.level");
    static constexpr params::Id kGlideId = params::Id::of("status.glide");

    [[nodiscard]] static const params::Table& table() {
        static const params::Table kTable = [] {
            params::Table::Builder builder;
            builder.group("Status");
            builder.add(params::Spec{.id = kLevelId,
                                     .name = "Level",
                                     .shortName = "Level",
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 1.0f),
                                     .defaultPlain = 0.5f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable});
            builder.add(params::Spec{.id = kGlideId,
                                     .name = "Glide",
                                     .shortName = "Glide",
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 1.0f),
                                     .defaultPlain = 0.5f,
                                     .smoothing = {params::Smoothing::Linear, 0.01f},
                                     .flags = params::Automatable});
            return builder.build();
        }();
        return kTable;
    }

    [[nodiscard]] static const Spec& spec() {
        static constexpr audio::ChannelLayout kLayouts[] = {audio::ChannelLayout::stereo()};
        static constexpr BusSpec kBuses[] = {
            BusSpec{"in", BusDirection::Input, BusKind::Main, std::span<const audio::ChannelLayout>(kLayouts), false,
                    BusSpec::kNoPair},
            BusSpec{"out", BusDirection::Output, BusKind::Main, std::span<const audio::ChannelLayout>(kLayouts), false, 0},
        };
        static const Spec kSpec = [] {
            Spec spec;
            spec.id = "org.keel.testing.status";
            spec.name = "Keel Status";
            spec.vendor = "Keel";
            spec.version = Version{1, 0, 0};
            spec.categories = CategoryAudioEffect;
            spec.buses = std::span<const BusSpec>(kBuses);
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"status", 1};
            spec.controlInterval = 32;
            return spec;
        }();
        return kSpec;
    }

    [[nodiscard]] base::Status configure(const Configure& configure) {
        static_cast<void>(configure);
        glideIndex_ = table().indexOf(kGlideId).value_or(1);
        return base::Status::success();
    }

    [[nodiscard]] ProcessStatus process(Block& block) noexcept {
        ++blocks;
        const params::Lane glide = block.lane(glideIndex_);
        const audio::View<const float> in = block.inputs[0].audio;
        audio::View<float> out = block.outputs[0].audio;
        for (std::uint32_t c = 0; c < out.numChannels() && c < in.numChannels(); ++c) {
            for (Frames f = 0; f < block.frames; ++f) {
                out.data(c)[f] = in.data(c)[f] * glide.at(f);
            }
        }
        return status;
    }

    void flush(const events::Stream& in, events::Stream& out) noexcept {
        static_cast<void>(in);
        static_cast<void>(out);
        ++flushes;
    }

    ProcessStatus status = ProcessStatus::Continue;
    std::uint32_t blocks = 0;
    std::uint32_t flushes = 0;

private:
    std::uint32_t glideIndex_ = 1;
};

static_assert(Model<StatusModel>);

/// Every notification a listener received.
struct Recorder final : params::Listener {
    struct Entry {
        std::uint32_t param;
        float plain;
        params::EditSource source;
    };
    std::vector<Entry> entries;
    void parameterChanged(std::uint32_t param, float plain, params::EditSource source) override {
        entries.push_back(Entry{param, plain, source});
    }
};

/// A host around a StatusModel, its input held at 1 so the output is the glide's lane.
struct Rig {
    base::NonRealtime nrt;
    HostLink link;
    Host host{nrt, Instance::create<StatusModel>(nrt, link)};
    std::uint32_t level = host.instance().parameters().indexOf(StatusModel::kLevelId).value_or(99);
    std::uint32_t glide = host.instance().parameters().indexOf(StatusModel::kGlideId).value_or(99);
    Recorder recorder;

    [[nodiscard]] bool ready() {
        if (level == 99u || glide == 99u || !host.configure(kRate, kMax).ok()) {
            return false;
        }
        const audio::View<float> in = host.input();
        for (std::uint32_t c = 0; c < in.numChannels(); ++c) {
            for (Frames f = 0; f < in.numFrames(); ++f) {
                in.data(c)[f] = 1.0f;
            }
        }
        host.instance().bridge().addListener(&recorder);
        return true;
    }
    ~Rig() { host.instance().bridge().removeListener(&recorder); }
    [[nodiscard]] StatusModel& model() { return *host.instance().modelAs<StatusModel>(); }
    [[nodiscard]] params::ValueStore& store() { return host.instance().values(); }
    /// What Control does on its timer: poll(), which tells the listeners about the newest snapshot,
    /// then that snapshot, copied so that a later read cannot move it under the caller. Reading
    /// latestSnapshot() first would consume it, and poll() would then find nothing new.
    struct Polled {
        bool fresh = false;
        params::Snapshot snapshot;
    };
    [[nodiscard]] Polled poll() {
        Polled polled;
        polled.fresh = store().poll();
        polled.snapshot = store().latestSnapshot();
        return polled;
    }
    /// Instance::flush with no events, inside the realtime scope an adapter's audio thread would hold.
    void flush() {
        rt::RealtimeScope scope(host.threadContext());
        host.instance().flush(host.eventsIn(), host.eventsOut());
    }
};

} // namespace

KEEL_TEST(processor_instance_publishes_a_block_whatever_its_model_answers) {
    // The render applied the host's point to the store before the model said anything about its
    // output, so no answer may keep it from Control.
    const ProcessStatus statuses[] = {ProcessStatus::Continue, ProcessStatus::Tail, ProcessStatus::Sleep, ProcessStatus::Error};
    const char* const names[] = {"Continue", "Tail", "Sleep", "Error"};
    for (std::size_t i = 0; i < 4; ++i) {
        Rig rig;
        KEEL_REQUIRE(rig.ready());
        rig.model().status = statuses[i];
        const float value = 0.2f * static_cast<float>(i + 1); // never the default, 0.5
        rig.host.pushAutomation(0, rig.level, value);
        const ProcessStatus answered = rig.host.process(kMax, 0);
        const Rig::Polled polled = rig.poll();
        const bool heard = !rig.recorder.entries.empty();
        std::printf("    the model answers %-8s: poll() %s, %zu notification(s), the first %.3f, from the host: %s\n", names[i],
                    polled.fresh ? "true" : "false", rig.recorder.entries.size(),
                    heard ? static_cast<double>(rig.recorder.entries[0].plain) : -1.0,
                    heard && rig.recorder.entries[0].source == params::EditSource::Host ? "yes" : "no");
        KEEL_CHECK(answered == statuses[i]);
        KEEL_CHECK(polled.fresh);
        KEEL_REQUIRE_EQ(rig.recorder.entries.size(), std::size_t{1});
        KEEL_CHECK_EQ(rig.recorder.entries[0].param, rig.level);
        KEEL_CHECK_EQ(rig.recorder.entries[0].plain, value);
        KEEL_CHECK(rig.recorder.entries[0].source == params::EditSource::Host);
        KEEL_CHECK_EQ(polled.snapshot.block, std::uint64_t{1});
    }
}

KEEL_TEST(processor_instance_publishes_nothing_for_a_block_it_refuses) {
    // Never configured: there is no pipeline, so process() and flush() refuse and publish nothing.
    {
        const base::NonRealtime nrt;
        HostLink link;
        Host host(nrt, Instance::create<StatusModel>(nrt, link));
        const ProcessStatus status = host.process(kMax, 0);
        host.instance().flush(host.eventsIn(), host.eventsOut());
        KEEL_CHECK(status == ProcessStatus::Error);
        KEEL_CHECK_FALSE(host.instance().values().hasNewSnapshot());
        KEEL_CHECK_FALSE(host.instance().bridge().poll());
    }
    // Configured, then deactivated: process() refuses before the render, so the host's point is not
    // applied and nothing is published; the store keeps its value.
    Rig rig;
    KEEL_REQUIRE(rig.ready());
    rig.host.instance().deactivate();
    rig.host.pushAutomation(0, rig.level, 0.9f);
    const ProcessStatus status = rig.host.process(kMax, 0);
    std::printf("    a block refused while inactive: Error %s, new snapshot %s, the store holds %.3f, %zu notification(s)\n",
                status == ProcessStatus::Error ? "yes" : "no", rig.store().hasNewSnapshot() ? "yes" : "no",
                static_cast<double>(rig.store().get(rig.level)), rig.recorder.entries.size());
    KEEL_CHECK(status == ProcessStatus::Error);
    KEEL_CHECK_EQ(rig.model().blocks, 0u);
    KEEL_CHECK_FALSE(rig.store().hasNewSnapshot());
    KEEL_CHECK_EQ(rig.store().get(rig.level), 0.5f);
    KEEL_CHECK_FALSE(rig.store().poll());
    KEEL_CHECK(rig.recorder.entries.empty());
}

KEEL_TEST(processor_instance_publishes_what_a_flush_applies_with_the_last_blocks_finals_and_index) {
    Rig rig;
    KEEL_REQUIRE(rig.ready());
    // One block in which the glide sets off toward 0.9: the snapshot's value for it is where the host
    // put it, its final where the 10 ms glide had got to at the block's end.
    rig.host.pushAutomation(0, rig.glide, 0.9f);
    KEEL_REQUIRE(rig.host.process(kMax, 0) == ProcessStatus::Continue);
    const Rig::Polled first = rig.poll();
    KEEL_REQUIRE(first.fresh);
    KEEL_REQUIRE_EQ(first.snapshot.values.size(), rig.host.instance().parameters().size());

    // A parameter flush while active, as an adapter's on the audio thread: level 0.3, glide 0.2.
    rig.host.pushAutomation(0, rig.level, 0.3f);
    rig.host.pushAutomation(0, rig.glide, 0.2f);
    rig.flush();
    const Rig::Polled flushed = rig.poll();
    KEEL_REQUIRE_EQ(flushed.snapshot.values.size(), rig.host.instance().parameters().size());
    std::printf("    block 1 published glide %.3f (final %.4f) as block %llu; the flush after it glide %.3f (final %.4f) "
                "and level %.3f as block %llu; the pipeline's block index %llu\n",
                static_cast<double>(first.snapshot.values[rig.glide]), static_cast<double>(first.snapshot.finals[rig.glide]),
                static_cast<unsigned long long>(first.snapshot.block), static_cast<double>(flushed.snapshot.values[rig.glide]),
                static_cast<double>(flushed.snapshot.finals[rig.glide]), static_cast<double>(flushed.snapshot.values[rig.level]),
                static_cast<unsigned long long>(flushed.snapshot.block),
                static_cast<unsigned long long>(rig.host.instance().pipeline().blockIndex()));
    KEEL_CHECK_EQ(first.snapshot.values[rig.glide], 0.9f);
    KEEL_CHECK(first.snapshot.finals[rig.glide] > 0.5f && first.snapshot.finals[rig.glide] < 0.9f);
    KEEL_CHECK_EQ(first.snapshot.block, std::uint64_t{1});
    KEEL_CHECK(flushed.fresh);
    KEEL_CHECK_EQ(rig.model().flushes, 1u);
    KEEL_CHECK_EQ(flushed.snapshot.values[rig.level], 0.3f);
    KEEL_CHECK_EQ(flushed.snapshot.values[rig.glide], 0.2f);
    // A flush renders nothing: the finals are the last block's, and so is the index.
    KEEL_CHECK_EQ(flushed.snapshot.finals[rig.glide], first.snapshot.finals[rig.glide]);
    KEEL_CHECK_EQ(flushed.snapshot.finals[rig.level], first.snapshot.finals[rig.level]);
    KEEL_CHECK_EQ(flushed.snapshot.block, first.snapshot.block);
    KEEL_CHECK_EQ(rig.host.instance().pipeline().blockIndex(), std::uint64_t{1});
    // Control heard each value once, as the host's.
    KEEL_REQUIRE_EQ(rig.recorder.entries.size(), std::size_t{3});
    for (const Recorder::Entry& entry : rig.recorder.entries) {
        KEEL_CHECK(entry.source == params::EditSource::Host);
    }

    // A flush that brings nothing publishes all the same, one snapshot per call, and tells nobody.
    rig.flush();
    KEEL_CHECK(rig.poll().fresh);
    KEEL_CHECK_EQ(rig.recorder.entries.size(), std::size_t{3});

    // Configured but not active, a host flushes on its main thread: published there.
    rig.host.instance().deactivate();
    rig.host.pushAutomation(0, rig.level, 0.7f);
    rig.host.instance().flush(rig.host.eventsIn(), rig.host.eventsOut());
    const Rig::Polled idle = rig.poll();
    KEEL_CHECK(idle.fresh);
    KEEL_CHECK_EQ(idle.snapshot.values[rig.level], 0.7f);
    KEEL_REQUIRE_EQ(rig.recorder.entries.size(), std::size_t{4});
    KEEL_CHECK_EQ(rig.recorder.entries[3].plain, 0.7f);
}

KEEL_TEST(processor_instance_zero_frame_block_publishes_what_its_flush_applied) {
    // A zero-frame process() is a flush (Pipeline::render): it publishes the values it applied with
    // the last block's finals and index, and the model still sees its empty block.
    Rig rig;
    KEEL_REQUIRE(rig.ready());
    rig.host.pushAutomation(0, rig.glide, 0.9f);
    KEEL_REQUIRE(rig.host.process(kMax, 0) == ProcessStatus::Continue);
    const Rig::Polled first = rig.poll();
    rig.host.pushAutomation(0, rig.level, 0.25f);
    const ProcessStatus status = rig.host.process(0, kMax);
    const Rig::Polled zero = rig.poll();
    KEEL_REQUIRE_EQ(zero.snapshot.values.size(), rig.host.instance().parameters().size());
    std::printf("    a zero-frame block after block 1: poll() %s, level %.3f, glide final %.4f (it was %.4f), block %llu\n",
                zero.fresh ? "true" : "false", static_cast<double>(zero.snapshot.values[rig.level]),
                static_cast<double>(zero.snapshot.finals[rig.glide]), static_cast<double>(first.snapshot.finals[rig.glide]),
                static_cast<unsigned long long>(zero.snapshot.block));
    KEEL_CHECK(status == ProcessStatus::Continue);
    KEEL_CHECK_EQ(rig.model().blocks, 2u);
    KEEL_CHECK(zero.fresh);
    KEEL_CHECK_EQ(zero.snapshot.values[rig.level], 0.25f);
    KEEL_CHECK_EQ(zero.snapshot.finals[rig.glide], first.snapshot.finals[rig.glide]);
    KEEL_CHECK_EQ(zero.snapshot.block, first.snapshot.block);
    KEEL_REQUIRE_EQ(rig.recorder.entries.size(), std::size_t{2});
    KEEL_CHECK_EQ(rig.recorder.entries[1].plain, 0.25f);
}

KEEL_TEST(processor_instance_flush_runs_no_tick_so_the_next_block_is_the_one_a_point_would_have_made) {
    // A flush applies the host's value and renders nothing - no control tick, no smoothing step, no
    // block - and publishing it must not change that. So the same value flushed between two blocks, or
    // sent as a point at the next block's first frame (a tick: 64 is on the 32-frame grid), renders
    // that block alike to the bit and leaves the same picture after it.
    Rig flushed;
    Rig pointed;
    KEEL_REQUIRE(flushed.ready() && pointed.ready());
    for (Rig* rig : {&flushed, &pointed}) {
        rig->host.pushAutomation(0, rig->glide, 0.9f); // a glide under way when the change arrives
        KEEL_REQUIRE(rig->host.process(kMax, 0) == ProcessStatus::Continue);
        static_cast<void>(rig->poll());
    }
    flushed.host.pushAutomation(0, flushed.glide, 0.2f);
    flushed.flush();
    static_cast<void>(flushed.poll());
    pointed.host.pushAutomation(0, pointed.glide, 0.2f);
    KEEL_REQUIRE(flushed.host.process(kMax, kMax) == ProcessStatus::Continue);
    KEEL_REQUIRE(pointed.host.process(kMax, kMax) == ProcessStatus::Continue);
    const Rig::Polled afterFlushed = flushed.poll();
    const Rig::Polled afterPointed = pointed.poll();
    KEEL_REQUIRE(afterFlushed.snapshot.values.size() > flushed.glide && afterPointed.snapshot.values.size() > pointed.glide);

    std::int64_t firstDifference = -1;
    const audio::View<float> a = flushed.host.output();
    const audio::View<float> b = pointed.host.output();
    for (Frames f = 0; f < kMax && firstDifference < 0; ++f) {
        for (std::uint32_t c = 0; c < a.numChannels(); ++c) {
            if (a.at(c, f) != b.at(c, f)) {
                firstDifference = static_cast<std::int64_t>(f);
            }
        }
    }
    std::printf("    the block after the change: flushed ends at %.6f, pointed at %.6f, first differing frame %lld; "
                "published glide finals %.6f and %.6f, blocks %llu and %llu\n",
                static_cast<double>(a.at(0, kMax - 1)), static_cast<double>(b.at(0, kMax - 1)),
                static_cast<long long>(firstDifference), static_cast<double>(afterFlushed.snapshot.finals[flushed.glide]),
                static_cast<double>(afterPointed.snapshot.finals[pointed.glide]),
                static_cast<unsigned long long>(afterFlushed.snapshot.block),
                static_cast<unsigned long long>(afterPointed.snapshot.block));
    KEEL_CHECK(a.at(0, 0) != a.at(0, kMax - 1)); // the premise: the lane moves through the block
    KEEL_CHECK_EQ(firstDifference, std::int64_t{-1});
    KEEL_CHECK_EQ(afterFlushed.snapshot.values[flushed.glide], afterPointed.snapshot.values[pointed.glide]);
    KEEL_CHECK_EQ(afterFlushed.snapshot.finals[flushed.glide], afterPointed.snapshot.finals[pointed.glide]);
    KEEL_CHECK_EQ(afterFlushed.snapshot.block, std::uint64_t{2});
    KEEL_CHECK_EQ(afterPointed.snapshot.block, std::uint64_t{2});
}

KEEL_TEST(processor_instance_flush_publishes_the_newer_of_a_held_point_and_its_own) {
    // A smoothed parameter's point after the block's last tick (frame 40 of 64; the ticks are at 0 and 32)
    // waits for the next block's first tick. A flush before that block lands it first and then its own,
    // newer value. Glide is smoothed: an unsmoothed parameter's point steps at its own frame instead and is
    // published with its block (ADR-0007, amended 2026-10-09), as the next case shows.
    Rig rig;
    KEEL_REQUIRE(rig.ready());
    rig.host.pushAutomation(40, rig.glide, 0.2f);
    KEEL_REQUIRE(rig.host.process(kMax, 0) == ProcessStatus::Continue);
    const Rig::Polled held = rig.poll();
    rig.host.pushAutomation(0, rig.glide, 0.8f);
    rig.flush();
    const Rig::Polled flushed = rig.poll();
    KEEL_REQUIRE(rig.host.process(kMax, kMax) == ProcessStatus::Continue);
    const Rig::Polled next = rig.poll();
    const std::size_t published = rig.host.instance().parameters().size();
    KEEL_REQUIRE(held.snapshot.values.size() == published && flushed.snapshot.values.size() == published &&
                 next.snapshot.values.size() == published);
    const float lane = rig.host.instance().pipeline().lane(rig.glide).last();
    std::printf("    held 0.2 after the last tick: published %.3f; flushed 0.8: published %.3f; the next block "
                "published %.3f and its lane ends at %.3f; %zu notification(s), the last %.3f\n",
                static_cast<double>(held.snapshot.values[rig.glide]), static_cast<double>(flushed.snapshot.values[rig.glide]),
                static_cast<double>(next.snapshot.values[rig.glide]), static_cast<double>(lane), rig.recorder.entries.size(),
                rig.recorder.entries.empty() ? -1.0 : static_cast<double>(rig.recorder.entries.back().plain));
    KEEL_CHECK_EQ(held.snapshot.values[rig.glide], 0.5f); // not applied until a tick takes it
    KEEL_CHECK_EQ(flushed.snapshot.values[rig.glide], 0.8f);
    KEEL_CHECK_EQ(next.snapshot.values[rig.glide], 0.8f);
    KEEL_CHECK(lane > 0.5f && lane < 0.8f); // gliding to 0.8 from the next block's first tick, never to 0.2
    KEEL_REQUIRE_EQ(rig.recorder.entries.size(), std::size_t{1}); // 0.8 once; the older 0.2 never shown
    KEEL_CHECK_EQ(rig.recorder.entries[0].plain, 0.8f);
}

KEEL_TEST(processor_instance_publishes_an_unsmoothed_point_after_the_last_tick_with_its_own_block) {
    // Level is unsmoothed, so its point at frame 40 of 64 steps the lane there, after the last tick at 32,
    // and the block publishes it; a flush's newer value then follows as one more notification.
    Rig rig;
    KEEL_REQUIRE(rig.ready());
    rig.host.pushAutomation(40, rig.level, 0.2f);
    KEEL_REQUIRE(rig.host.process(kMax, 0) == ProcessStatus::Continue);
    const Rig::Polled stepped = rig.poll();
    const float lane = rig.host.instance().pipeline().lane(rig.level).last();
    KEEL_CHECK_EQ(stepped.snapshot.values[rig.level], 0.2f);
    KEEL_CHECK_EQ(lane, 0.2f);
    rig.host.pushAutomation(0, rig.level, 0.8f);
    rig.flush();
    KEEL_REQUIRE(rig.host.process(kMax, kMax) == ProcessStatus::Continue);
    static_cast<void>(rig.poll());
    KEEL_CHECK_EQ(rig.host.instance().pipeline().lane(rig.level).at(0), 0.8f); // from the next block's first frame
    KEEL_REQUIRE_EQ(rig.recorder.entries.size(), std::size_t{2});
    KEEL_CHECK_EQ(rig.recorder.entries[0].plain, 0.2f);
    KEEL_CHECK_EQ(rig.recorder.entries[1].plain, 0.8f);
}

namespace {

/// As many parameters as a table holds once the instance has added its bypass: the size at which a
/// publication copies the most.
class ManyModel : public ModelBase {
public:
    static constexpr std::uint32_t kCount = params::kMaxParams - 1;

    [[nodiscard]] static const params::Table& table() {
        static const std::vector<std::string> kIds = [] {
            std::vector<std::string> ids;
            for (std::uint32_t i = 0; i < kCount; ++i) {
                ids.push_back("many." + std::to_string(i));
            }
            return ids;
        }();
        static const params::Table kTable = [] {
            params::Table::Builder builder;
            builder.group("Many");
            for (std::uint32_t i = 0; i < kCount; ++i) {
                builder.add(params::Spec{.id = params::Id::fromText(kIds[i].c_str()),
                                         .name = kIds[i].c_str(),
                                         .shortName = "",
                                         .unit = "",
                                         .mapping = params::Mapping::linear(0.0f, 1.0f),
                                         .defaultPlain = 0.0f,
                                         .smoothing = {params::Smoothing::None, 0.0f},
                                         .flags = params::Automatable});
            }
            return builder.build();
        }();
        return kTable;
    }

    [[nodiscard]] static const Spec& spec() {
        static const Spec kSpec = [] {
            Spec spec = StatusModel::spec();
            spec.id = "org.keel.testing.many";
            spec.name = "Keel Many";
            spec.parameters = &table();
            spec.stateSchema = state::Schema{"many", 1};
            return spec;
        }();
        return kSpec;
    }

    [[nodiscard]] base::Status configure(const Configure& configure) {
        static_cast<void>(configure);
        return base::Status::success();
    }
    [[nodiscard]] ProcessStatus process(Block& block) noexcept {
        static_cast<void>(block);
        return ProcessStatus::Continue;
    }
};

static_assert(Model<ManyModel>);

} // namespace

KEEL_TEST(processor_instance_publication_allocates_nothing_at_the_table_cap) {
    if (!base::guard::isCompiledIn()) {
        KEEL_SKIP("allocation guard is compiled into Guarded test executables only");
    }
    const base::NonRealtime nrt;
    HostLink link;
    Host host(nrt, Instance::create<ManyModel>(nrt, link));
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    KEEL_REQUIRE_EQ(host.instance().parameters().size(), params::kMaxParams);
    const std::uint64_t allocationsBefore = base::guard::allocationCount();
    std::uint32_t violations = 0;
    {
        keel::testing::RealtimeProbe probe;
        keel::testing::RealtimeProbe::reset();
        for (std::uint32_t b = 0; b < 8; ++b) {
            for (std::uint32_t p = b; p < ManyModel::kCount; p += 8) {
                host.pushAutomation(0, p, 0.001f * static_cast<float>(p % 1000));
            }
            static_cast<void>(host.process(b % 2 == 0 ? kMax : 0, static_cast<base::SamplePosition>(b) * kMax));
            {
                rt::RealtimeScope scope(host.threadContext());
                host.instance().flush(host.eventsIn(), host.eventsOut());
            }
        }
        violations = keel::testing::RealtimeProbe::violations();
    }
    const std::uint64_t allocations = base::guard::allocationCount() - allocationsBefore;
    const bool fresh = host.instance().bridge().poll();
    const params::Snapshot& snapshot = host.instance().bridge().latestSnapshot();
    std::printf("    %u parameters, 8 blocks (half of them empty) and 8 flushes: %llu allocations, %u guard reports; "
                "the snapshot holds %u values, parameter 1022 at %.3f\n",
                host.instance().parameters().size(), static_cast<unsigned long long>(allocations), violations,
                snapshot.values.size(), snapshot.values.size() > 1022 ? static_cast<double>(snapshot.values[1022]) : -1.0);
    KEEL_CHECK_EQ(allocations, std::uint64_t{0});
    KEEL_CHECK_EQ(violations, 0u);
    KEEL_CHECK(fresh);
    KEEL_REQUIRE_EQ(snapshot.values.size(), params::kMaxParams);
    KEEL_CHECK_EQ(snapshot.values[1022], 0.001f * static_cast<float>(1022 % 1000)); // pushed in block 6
}

KEEL_TEST(processor_instance_publication_lets_an_undo_return_to_what_the_host_automated) {
    // History keeps a shadow of every value and takes a person's edit back to the value before it.
    // The shadow follows the host through Control's notifications, so while nothing published,
    // automation that came only through the audio thread left it stale, and undoing an edit made
    // after the automation put back a value the host had already replaced.
    Rig rig;
    KEEL_REQUIRE(rig.ready());
    History history(rig.host.instance());
    rig.host.pushAutomation(0, rig.level, 0.9f);
    KEEL_REQUIRE(rig.host.process(kMax, 0) == ProcessStatus::Continue);
    static_cast<void>(rig.poll()); // the editor's timer
    rig.host.instance().bridge().set(rig.level, 0.1f); // the person's edit
    KEEL_REQUIRE(history.undo());
    std::printf("    the host automated 0.9 over the default 0.5, the person set 0.1 and took it back: the store holds %.3f\n",
                static_cast<double>(rig.store().get(rig.level)));
    KEEL_CHECK_EQ(rig.store().get(rig.level), 0.9f);
    KEEL_CHECK_FALSE(history.canUndo()); // the automation itself was never a step
}
