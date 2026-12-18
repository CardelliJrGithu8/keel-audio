// Contract under test: value_store.hpp and pipeline.hpp, i.e. docs/ARCHITECTURE.md §7 and ADR-0007.
// The behaviours carried over from Substrate's ParameterSet tests keep their names where they
// survive; the tick-anchored evaluation rule, lanes, host modulation, per-note overrides and the
// edit protocol are new.

#include <keel/params/pipeline.hpp>

#include <keel/base/rt_guard.hpp>
#include <keel/dsp/smoother.hpp>
#include <keel/state/tree.hpp>
#include <keel/testing/realtime_check.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace params = keel::params;
namespace base = keel::base;
namespace state = keel::state;
using keel::testing::RealtimeProbe;
using params::AutomationPoint;
using params::Frames;
using params::Lane;
using params::NoteScope;
using params::Pipeline;
using params::PipelineConfig;
using params::PointKind;
using params::Run;
using params::Tick;
using params::ValueStore;

namespace {

// ---- The table every test uses --------------------------------------------------------------

constexpr std::uint32_t kGain = 0;      // linear dB, exponentially smoothed
constexpr std::uint32_t kFreq = 1;      // logarithmic Hz, exponentially smoothed
constexpr std::uint32_t kMix = 2;       // linear 0..1, no smoothing: the sample-accurate probe
constexpr std::uint32_t kShape = 3;     // four-position enum: must snap despite asking for smoothing
constexpr std::uint32_t kRamp = 4;      // linear 0..1, linear ramp
constexpr std::uint32_t kBypass = 5;    // boolean
constexpr std::uint32_t kSlew = 6;      // linear 0..1, slew limited
constexpr std::uint32_t kPlainMod = 7;  // linear 0..10, modulated in the plain domain
constexpr std::uint32_t kNoteGain = 8;  // per-note addressable, host modulatable

constexpr const char* kShapeLabels[] = {"Sine", "Triangle", "Saw", "Square"};

[[nodiscard]] params::Table makeTable()
{
    params::Table::Builder builder;
    builder.group("Main");
    builder.add(params::Spec{.id = params::Id::of("test.gain"),
                             .name = "Gain",
                             .shortName = "Gain",
                             .unit = "dB",
                             .mapping = params::Mapping::linear(-60.0f, 12.0f),
                             .defaultPlain = 0.0f,
                             .smoothing = {params::Smoothing::Exponential, 0.02f},
                             .flags = params::Automatable | params::Modulatable});
    builder.add(params::Spec{.id = params::Id::of("test.freq"),
                             .name = "Frequency",
                             .shortName = "Freq",
                             .unit = "Hz",
                             .mapping = params::Mapping::logarithmic(20.0f, 20000.0f),
                             .defaultPlain = 1000.0f,
                             .smoothing = {params::Smoothing::Exponential, 0.05f},
                             .flags = params::Automatable | params::Modulatable});
    builder.group("Output");
    builder.add(params::Spec{.id = params::Id::of("test.mix"),
                             .name = "Mix",
                             .shortName = "Mix",
                             .unit = "",
                             .mapping = params::Mapping::linear(0.0f, 1.0f),
                             .defaultPlain = 0.5f,
                             .smoothing = {params::Smoothing::None, 0.0f},
                             .flags = params::Automatable | params::Modulatable | params::HostModulatable});
    builder.add(params::Spec{.id = params::Id::of("test.shape"),
                             .name = "Shape",
                             .shortName = "Shp",
                             .unit = "",
                             .mapping = params::Mapping::enumerated(4),
                             .defaultPlain = 0.0f,
                             .smoothing = {params::Smoothing::Exponential, 0.02f},
                             .flags = params::Automatable,
                             .enumLabels = kShapeLabels});
    builder.add(params::Spec{.id = params::Id::of("test.ramp"),
                             .name = "Ramp",
                             .shortName = "Ramp",
                             .unit = "",
                             .mapping = params::Mapping::linear(0.0f, 1.0f),
                             .defaultPlain = 0.0f,
                             .smoothing = {params::Smoothing::Linear, 0.01f},
                             .flags = params::Automatable});
    builder.add(params::Spec{.id = params::Id::of("test.bypass"),
                             .name = "Bypass",
                             .shortName = "Byp",
                             .unit = "",
                             .mapping = params::Mapping::boolean(),
                             .defaultPlain = 0.0f,
                             .smoothing = {params::Smoothing::None, 0.0f},
                             .flags = params::Automatable | params::BypassParameter});
    builder.add(params::Spec{.id = params::Id::of("test.slew"),
                             .name = "Slew",
                             .shortName = "Slew",
                             .unit = "",
                             .mapping = params::Mapping::linear(0.0f, 1.0f),
                             .defaultPlain = 0.0f,
                             .smoothing = {params::Smoothing::Slew, 0.01f},
                             .flags = params::Automatable});
    builder.add(params::Spec{.id = params::Id::of("test.plainmod"),
                             .name = "Plain modulated",
                             .shortName = "PMod",
                             .unit = "",
                             .mapping = params::Mapping::linear(0.0f, 10.0f),
                             .defaultPlain = 4.0f,
                             .smoothing = {params::Smoothing::None, 0.0f},
                             .flags = params::Automatable | params::Modulatable | params::ModulatePlain});
    builder.add(params::Spec{.id = params::Id::of("test.notegain"),
                             .name = "Note gain",
                             .shortName = "NGain",
                             .unit = "",
                             .mapping = params::Mapping::linear(0.0f, 1.0f),
                             .defaultPlain = 0.5f,
                             .smoothing = {params::Smoothing::None, 0.0f},
                             .flags = params::Automatable | params::HostModulatable | params::PerNote});
    return builder.build();
}

/// One 0..1 parameter at `defaultPlain` (0.25) with the given smoothing: what the continuity cases
/// measure.
[[nodiscard]] params::Table makeLevelTable(params::Smoothing kind, float seconds,
                                           std::uint32_t flags = params::Automatable | params::Modulatable |
                                                                 params::HostModulatable,
                                           float defaultPlain = 0.25f)
{
    params::Table::Builder builder;
    builder.group("Main");
    builder.add(params::Spec{.id = params::Id::of("test.level"),
                             .name = "Level",
                             .shortName = "Lvl",
                             .unit = "",
                             .mapping = params::Mapping::linear(0.0f, 1.0f),
                             .defaultPlain = defaultPlain,
                             .smoothing = {kind, seconds},
                             .flags = flags});
    return builder.build();
}

[[nodiscard]] PipelineConfig makeConfig(Frames interval, Frames maxFrames = 512)
{
    PipelineConfig config{};
    config.sampleRate = 48000.0;
    config.maxFrames = maxFrames;
    config.controlInterval = interval;
    return config;
}

/// A store and a pipeline over the shared table, prepared with `interval`.
struct Rig {
    explicit Rig(const params::Table& table, Frames interval = 32, Frames maxFrames = 512)
        : store(nrt, table), pipe(store)
    {
        REQUIRE(pipe.prepare(nrt, makeConfig(interval, maxFrames)).ok());
    }

    const base::NonRealtime nrt;
    ValueStore store;
    Pipeline pipe;
    std::int64_t position = 0;

    /// Renders `count` blocks of exactly one control interval each, tick-aligned, without traffic.
    void runTicks(int count)
    {
        const Frames interval = pipe.config().controlInterval;
        for (int t = 0; t < count; ++t) {
            pipe.render(position, interval);
            position += interval;
        }
    }

    /// The value of a parameter at the most recent tick (the first frame of an aligned block).
    [[nodiscard]] float atTick(std::uint32_t param) const { return pipe.lane(param).first(); }
    [[nodiscard]] float normalizedAtTick(std::uint32_t param) const
    {
        return store.table().at(param).mapping.toNormalized(atTick(param));
    }
};

[[nodiscard]] AutomationPoint valuePoint(Frames frame, std::uint32_t param, float plain)
{
    return AutomationPoint{frame, param, plain, PointKind::Value, NoteScope{}};
}

using ModulationFn = std::function<void(const Tick&, params::ModulationInput&)>;

/// Renders `total` frames from `start` with the given block plan (cycled) and host points, and
/// returns the per-frame plain value of one parameter. Point frames are relative to frame 0 of the
/// run, not to a block.
[[nodiscard]] std::vector<float> renderStream(const params::Table& table, Frames interval, std::int64_t start,
                                              Frames total, const std::vector<AutomationPoint>& points,
                                              const std::vector<Frames>& plan, std::uint32_t index,
                                              const ModulationFn& modulate = {})
{
    const base::NonRealtime nrt;
    ValueStore store(nrt, table);
    Pipeline pipe(store);
    REQUIRE(pipe.prepare(nrt, makeConfig(interval, 1024)).ok());

    std::vector<float> stream(static_cast<std::size_t>(total), 0.0f);
    std::vector<float> block(1024, 0.0f);
    Frames cursor = 0;
    std::size_t planIndex = 0;
    while (cursor < total) {
        Frames frames = plan[planIndex % plan.size()];
        ++planIndex;
        if (frames > total - cursor) {
            frames = total - cursor;
        }
        for (const AutomationPoint& point : points) {
            if (point.frame >= cursor && point.frame < cursor + frames) {
                AutomationPoint local = point;
                local.frame = point.frame - cursor;
                REQUIRE(pipe.inbox().push(local));
            }
        }
        const auto onTick = [&](const Tick& tick) {
            if (modulate) {
                modulate(tick, pipe.modulation());
            }
        };
        pipe.render(start + static_cast<std::int64_t>(cursor), frames, onTick);
        pipe.lane(index).render(std::span<float>(block.data(), frames));
        for (Frames f = 0; f < frames; ++f) {
            stream[static_cast<std::size_t>(cursor + f)] = block[f];
        }
        cursor += frames;
    }
    return stream;
}

/// What happens to parameter 0 at frame `at` of a continuity run.
enum class Change : std::uint8_t {
    Control,       ///< ValueStore::set before the block that holds `at`
    HostValue,     ///< a Value point at `at`
    HostModulation ///< a Modulation point at `at`
};

/// Renders parameter 0 of `table` from position 0 for `total` frames in blocks of `plan` (cycled),
/// applying `change` to `amount` at frame `at` and, when `reverseAt` is not negative, a second
/// change back to 0 at that frame. Returns the per-frame lane.
[[nodiscard]] std::vector<float> renderChange(const params::Table& table, Change change, float amount, Frames at,
                                              std::int64_t reverseAt, Frames total, const std::vector<Frames>& plan)
{
    const base::NonRealtime nrt;
    ValueStore store(nrt, table);
    Pipeline pipe(store);
    REQUIRE(pipe.prepare(nrt, makeConfig(32, 1024)).ok());
    std::vector<float> stream(static_cast<std::size_t>(total), 0.0f);
    std::vector<float> block(1024, 0.0f);
    const auto apply = [&](float value, Frames frame, Frames cursor) {
        switch (change) {
        case Change::Control:
            store.set(0, value);
            break;
        case Change::HostValue:
            REQUIRE(pipe.inbox().push(valuePoint(frame - cursor, 0, value)));
            break;
        case Change::HostModulation:
            REQUIRE(pipe.inbox().push(AutomationPoint{frame - cursor, 0, value, PointKind::Modulation, NoteScope{}}));
            break;
        }
    };
    Frames cursor = 0;
    std::size_t planIndex = 0;
    while (cursor < total) {
        Frames frames = plan[planIndex++ % plan.size()];
        if (frames > total - cursor) {
            frames = total - cursor;
        }
        if (at >= cursor && at < cursor + frames) {
            apply(amount, at, cursor);
        }
        if (reverseAt >= static_cast<std::int64_t>(cursor) && reverseAt < static_cast<std::int64_t>(cursor + frames)) {
            apply(0.0f, static_cast<Frames>(reverseAt), cursor);
        }
        pipe.render(static_cast<std::int64_t>(cursor), frames);
        pipe.lane(0).render(std::span<float>(block.data(), frames));
        for (Frames f = 0; f < frames; ++f) {
            stream[static_cast<std::size_t>(cursor + f)] = block[f];
        }
        cursor += frames;
    }
    return stream;
}

/// The largest change between two consecutive frames, and the frame it ends on. `before` is the
/// value the lane held before frame 0, so that a change landing on frame 0 is measured too.
[[nodiscard]] std::pair<float, std::size_t> largestStep(const std::vector<float>& stream, float before)
{
    float largest = 0.0f;
    std::size_t where = 0;
    for (std::size_t f = 0; f < stream.size(); ++f) {
        const float step = std::fabs(stream[f] - (f == 0 ? before : stream[f - 1]));
        if (step > largest) {
            largest = step;
            where = f;
        }
    }
    return {largest, where};
}

/// renderStream for the lane a voice playing `note` reads (Pipeline::noteLane).
[[nodiscard]] std::vector<float> renderNoteStream(const params::Table& table, Frames interval, Frames total,
                                                  const std::vector<AutomationPoint>& points,
                                                  const std::vector<Frames>& plan, std::uint32_t index,
                                                  const NoteScope& note, const ModulationFn& modulate = {})
{
    const base::NonRealtime nrt;
    ValueStore store(nrt, table);
    Pipeline pipe(store);
    REQUIRE(pipe.prepare(nrt, makeConfig(interval, 1024)).ok());
    std::vector<float> stream(static_cast<std::size_t>(total), 0.0f);
    std::vector<float> block(1024, 0.0f);
    Frames cursor = 0;
    std::size_t planIndex = 0;
    while (cursor < total) {
        Frames frames = plan[planIndex++ % plan.size()];
        if (frames > total - cursor) {
            frames = total - cursor;
        }
        for (const AutomationPoint& point : points) {
            if (point.frame >= cursor && point.frame < cursor + frames) {
                AutomationPoint local = point;
                local.frame = point.frame - cursor;
                REQUIRE(pipe.inbox().push(local));
            }
        }
        const auto onTick = [&](const Tick& tick) {
            if (modulate) {
                modulate(tick, pipe.modulation());
            }
        };
        pipe.render(static_cast<std::int64_t>(cursor), frames, onTick);
        pipe.noteLane(index, note).render(std::span<float>(block.data(), frames));
        for (Frames f = 0; f < frames; ++f) {
            stream[static_cast<std::size_t>(cursor + f)] = block[f];
        }
        cursor += frames;
    }
    return stream;
}

[[nodiscard]] std::size_t firstDifference(const std::vector<float>& a, const std::vector<float>& b)
{
    for (std::size_t f = 0; f < a.size() && f < b.size(); ++f) {
        if (a[f] != b[f]) {
            return f;
        }
    }
    return a.size();
}

struct RecordingListener final : params::Listener {
    ValueStore* target = nullptr;
    std::uint32_t reentryIndex = 0;
    bool reenter = false;
    int calls = 0;
    int hostCalls = 0;
    std::uint32_t lastIndex = 0xffffffffu;
    float lastValue = -1.0f;
    params::EditSource lastSource = params::EditSource::Control;

    void parameterChanged(std::uint32_t param, float plain, params::EditSource source) override
    {
        ++calls;
        if (source == params::EditSource::Host) {
            ++hostCalls;
        }
        lastIndex = param;
        lastValue = plain;
        lastSource = source;
        if (reenter && target != nullptr) {
            target->set(reentryIndex, 0.25f); // must not notify again
        }
    }
};

}  // namespace

// ---- Lanes ----------------------------------------------------------------------------------------

TEST_CASE("Lane runs interpolate, iterate every frame once and render consistently")
{
    const Run runs[] = {Run{0, 4, 0.0f, 1.0f}, Run{4, 8, 2.0f, 2.0f}, Run{12, 32, 0.0f, 32.0f}};
    const Lane lane = Lane::runs(std::span<const Run>(runs), 20);
    REQUIRE(lane.kind() == Lane::Kind::Runs);
    REQUIRE(lane.frames() == 20);
    CHECK(lane.first() == 0.0f);
    CHECK(lane.at(2) == 0.5f);
    CHECK(lane.at(4) == 2.0f);   // a step between runs
    CHECK(lane.at(12) == 0.0f);
    CHECK(lane.at(16) == 4.0f);  // the last run heads for 32 at its nominal end, past the block
    CHECK(lane.last() == 7.0f);

    Frames covered = 0;
    Frames expectedStart = 0;
    lane.forEachRun([&](Frames start, Frames count, float from, float to) {
        CHECK(start == expectedStart);
        covered += count;
        expectedStart += count;
        if (start == 12) {
            CHECK(from == 0.0f);
            CHECK(to == 8.0f);  // value at frame 20, the truncated end
        }
    });
    CHECK(covered == 20);

    std::vector<float> rendered(20, -1.0f);
    lane.render(rendered);
    bool matches = true;
    for (Frames f = 0; f < 20; ++f) {
        if (rendered[f] != lane.at(f)) {
            matches = false;
        }
    }
    CHECK(matches);

    const Lane constant = Lane::constant(0.25f, 8);
    CHECK(constant.isConstant());
    CHECK(constant.at(5) == 0.25f);
    CHECK(constant.last() == 0.25f);
    int pieces = 0;
    constant.forEachRun([&](Frames, Frames count, float, float) {
        ++pieces;
        CHECK(count == 8);
    });
    CHECK(pieces == 1);

    const float samples[] = {1.0f, 2.0f, 3.0f};
    const Lane sampled = Lane::samples(std::span<const float>(samples));
    CHECK(sampled.frames() == 3);
    CHECK(sampled.at(1) == 2.0f);
    CHECK(sampled.at(9) == 3.0f);
}

// ---- Construction and defaults ----------------------------------------------------------------

TEST_CASE("Pipeline ramps a linearly smoothed parameter by the law it was asked for, from the next block")
{
    // The framework's share of an engine version (2026-11-12, ADR-0054): the summed law every ramp ran
    // by, whose rounding carries a ramp of small steps past its target, or the exact one. 0.25 to 0.2501
    // over 0.746 s is 1 119 ticks of about 5 ulps each.
    const params::Table table = makeLevelTable(params::Smoothing::Linear, 0.746f);
    std::vector<float> summed;
    std::vector<float> exact;
    for (const bool asked : {false, true}) {
        Rig rig(table);
        REQUIRE_FALSE(rig.pipe.exactRamps());
        rig.pipe.setExactRamps(asked);
        REQUIRE(rig.pipe.exactRamps() == asked);
        rig.store.set(0, 0.2501f);
        std::vector<float>& values = asked ? exact : summed;
        for (int t = 0; t < 1200; ++t) {
            rig.runTicks(1);
            values.push_back(rig.atTick(0));
        }
        CHECK(values.back() == 0.2501f);
        // The law survives a prepare(): the slots are made again, with the summed law, and the next block
        // takes up what was asked again. The way back down is compared with a pipeline that was never
        // prepared a second time.
        Rig once(table);
        once.pipe.setExactRamps(asked);
        once.store.set(0, 0.2501f);
        once.runTicks(1200);
        REQUIRE(rig.pipe.prepare(rig.nrt, makeConfig(32, 512)).ok());
        CHECK(rig.pipe.exactRamps() == asked);
        rig.position = once.position;
        rig.store.set(0, 0.25f);
        once.store.set(0, 0.25f);
        std::size_t apart = 0;
        for (int t = 0; t < 1200; ++t) {
            rig.runTicks(1);
            once.runTicks(1);
            apart += rig.atTick(0) != once.atTick(0) ? 1u : 0u;
        }
        CHECK(apart == 0u);
        CHECK(rig.atTick(0) == 0.25f);
    }
    REQUIRE(summed.size() == exact.size());
    std::size_t different = 0;
    std::size_t exactPast = 0;
    std::size_t exactBack = 0;
    float summedHighest = 0.0f;
    for (std::size_t i = 0; i < exact.size(); ++i) {
        different += summed[i] != exact[i] ? 1u : 0u;
        exactPast += exact[i] > 0.2501f ? 1u : 0u;
        exactBack += i > 0 && exact[i] < exact[i - 1] ? 1u : 0u;
        summedHighest = std::max(summedHighest, summed[i]);
    }
    CHECK(different > 0u); // the two laws are two sounds, at the bit level
    CHECK(exactPast == 0u);
    CHECK(exactBack == 0u);
    // Which is which: each run is the unit's own ramp under that law, tick for tick, from the first tick
    // that moves. A pipeline that was asked nothing ramps by the summed law, as every one did before.
    for (const bool asked : {false, true}) {
        const std::vector<float>& values = asked ? exact : summed;
        keel::dsp::LinearRamp unit;
        unit.setLaw(asked ? keel::dsp::RampLaw::Exact : keel::dsp::RampLaw::Summed);
        unit.configure(0.746f, 48000.0, 32);
        unit.snap(0.25f);
        unit.setTarget(0.2501f);
        std::size_t first = 0;
        while (first < values.size() && values[first] == 0.25f) {
            ++first;
        }
        std::size_t apart = 0;
        std::size_t compared = 0;
        for (std::size_t i = first; i < values.size() && !unit.settled(); ++i) {
            apart += values[i] != unit.tick() ? 1u : 0u;
            ++compared;
        }
        CHECK(compared > 1000u);
        CHECK(apart == 0u);
    }
    std::printf("    0.25 to 0.2501 in 1119 ticks: %zu of %zu ticks differ between the laws; the summed one's highest value is %.9g, "
                "the exact one never passes %.9g\n",
                different, exact.size(), static_cast<double>(summedHighest), 0.2501);
    // Asked in mid-ramp, it is taken up at the next block, and the ramp still lands on its target.
    Rig rig(table);
    rig.store.set(0, 0.2501f);
    rig.runTicks(500);
    rig.pipe.setExactRamps(true);
    rig.runTicks(700);
    CHECK(rig.atTick(0) == 0.2501f);
}

TEST_CASE("Pipeline starts at the spec defaults on both sides")
{
    const params::Table table = makeTable();
    Rig rig(table);

    REQUIRE(rig.store.size() == table.size());
    REQUIRE(rig.pipe.size() == table.size());
    for (std::uint32_t i = 0; i < table.size(); ++i) {
        const params::Spec& spec = table.at(i);
        CHECK(rig.store.get(i) == params::defaultPlainSnapped(spec));
        CHECK(rig.pipe.value(i) == rig.store.get(i));
        CHECK(rig.pipe.final(i) == rig.store.get(i));
        CHECK(rig.pipe.changed(i));
    }
    CHECK(rig.store.get(kMix) == 0.5f);
    CHECK(rig.store.get(kShape) == 0.0f);
    CHECK(rig.pipe.activeCount() == 0);
}

TEST_CASE("ValueStore set and setNormalized agree through the mapping")
{
    const params::Table table = makeTable();
    Rig rig(table);
    ValueStore& store = rig.store;

    store.setNormalized(kGain, 0.25f);
    CHECK(store.get(kGain) == table.at(kGain).mapping.toPlain(0.25f));
    CHECK(store.getNormalized(kGain) == 0.25f);

    store.set(kGain, -6.0f);
    CHECK(store.get(kGain) == -6.0f);

    store.setNormalized(kGain, 5.0f);  // clamped, never wrapped
    CHECK(store.get(kGain) == 12.0f);
    store.set(kGain, -500.0f);
    CHECK(store.get(kGain) == -60.0f);

    store.set(kFreq, 1000.0f);
    CHECK(store.get(kFreq) == 1000.0f);  // plain values are stored as given

    store.setNormalized(kShape, 0.6f);
    CHECK(store.get(kShape) == 2.0f);  // snapped to a legal step
    CHECK(store.getNormalized(kShape) == table.at(kShape).mapping.normalizedOfStep(2));

    store.set(kMix, 0.1f);
    store.resetToDefaults();
    CHECK(store.get(kMix) == params::defaultPlainSnapped(table.at(kMix)));
}

// ---- Exit criterion: automation timing ------------------------------------------------------------

TEST_CASE("Pipeline lands an unsmoothed parameter's host point at its own frame, and a smoothed one's at the next tick")
{
    // A note that starts on a point's frame must hear the point (Chaos Engine, 2026-10-09). On the grid,
    // an unsmoothed parameter heard it only when the frame was a multiple of the interval: Chaos Engine's
    // latched selectors kept the old value for a note at 24010 at 48 kHz. A smoothed parameter's point is
    // still a target its smoother reaches from the first tick at or after the point (ADR-0007, K6).
    const params::Table table = makeTable();
    constexpr Frames kTotal = 128;
    const params::Mapping& shapeMapping = table.at(kShape).mapping;
    const float shapeTo = shapeMapping.toPlain(0.7f); // a stepped mapping takes no smoothing either

    for (const Frames interval : {Frames{1}, Frames{16}, Frames{32}, Frames{64}}) {
        for (const Frames offset : {Frames{0}, Frames{1}, Frames{5}, Frames{17}, Frames{31}, Frames{32}, Frames{33},
                                    Frames{63}, Frames{64}, Frames{95}, Frames{100}, Frames{127}}) {
            CAPTURE(interval, offset);
            // One block, then blocks that mostly hold no tick, aligned to nothing.
            for (const std::vector<Frames>& plan : {std::vector<Frames>{kTotal}, std::vector<Frames>{7}, std::vector<Frames>{1}}) {
                for (const auto& [param, from, to] : {std::tuple{kMix, 0.5f, 0.75f}, std::tuple{kShape, 0.0f, shapeTo}}) {
                    CAPTURE(plan.front(), param);
                    const std::vector<AutomationPoint> points{valuePoint(offset, param, to)};
                    const std::vector<float> stream = renderStream(table, interval, 0, kTotal, points, plan, param);
                    bool correct = true;
                    for (Frames f = 0; f < kTotal; ++f) {
                        if (stream[f] != (f >= offset ? to : from)) {
                            correct = false;
                        }
                    }
                    REQUIRE(correct);
                }
            }

            // A smoothed parameter holds its value through the tick and leaves it after.
            const std::vector<AutomationPoint> points{valuePoint(offset, kRamp, 1.0f)};
            const std::vector<float> stream = renderStream(table, interval, 0, kTotal, points, {kTotal}, kRamp);
            const Frames tick = ((offset + interval - 1) / interval) * interval;
            bool held = true;
            for (Frames f = 0; f <= tick && f < kTotal; ++f) {
                held = held && stream[f] == 0.0f;
            }
            CHECK(held);
            if (tick + 1 < kTotal) {
                CHECK(stream[tick + 1] > 0.0f);
            }
        }
    }
}

TEST_CASE("Pipeline steps an unsmoothed parameter at a point's frame with the modulation of the tick before it")
{
    // kPlainMod: unsmoothed, modulated in the plain domain. Each tick adds 0.25 per tick index modulo 4,
    // so the tick at 32 adds 0.25 and the one at 64 adds 0.5. A point to 6 at frame 45 reads 6.25 from 45,
    // as the run it splits does with 4: what the next tick does is the next tick's.
    const params::Table table = makeTable();
    const ModulationFn modulate = [](const Tick& tick, params::ModulationInput& input) {
        input.add(kPlainMod, 0.25f * static_cast<float>(tick.index % 4));
    };
    const std::vector<AutomationPoint> points{valuePoint(45, kPlainMod, 6.0f)};
    for (const std::vector<Frames>& plan : {std::vector<Frames>{128}, std::vector<Frames>{7}, std::vector<Frames>{1}}) {
        CAPTURE(plan.front());
        const std::vector<float> stream = renderStream(table, 32, 0, 128, points, plan, kPlainMod, modulate);
        CHECK(stream[44] == 4.25f);
        CHECK(stream[45] == 6.25f);
        CHECK(stream[63] == 6.25f);
        CHECK(stream[64] == 6.5f);
    }
}

TEST_CASE("Pipeline steps an unsmoothed parameter at most kStepsPerBlock times a block between ticks, the rest at the tick")
{
    // A step between ticks takes a run of its own, and a parameter's runs are fixed at prepare(), so a
    // block lands at most kStepsPerBlock of them at their own frames; the points after those land at the
    // first tick at or after them, the newest winning, as every point did before 2026-10-09. None of
    // this may trip the run storage's precondition, which a Guarded build checks.
    const params::Table table = makeTable();
    constexpr std::uint32_t kSteps = Pipeline::kStepsPerBlock;
    constexpr std::uint32_t kCount = kSteps + 8;
    std::vector<AutomationPoint> points;
    std::vector<float> values;
    const auto frameOf = [](std::uint32_t i) { return static_cast<Frames>(5 + 12 * i); }; // never on a tick of 32
    for (std::uint32_t i = 0; i < kCount; ++i) {
        values.push_back(0.01f * static_cast<float>(i + 1));
        points.push_back(valuePoint(frameOf(i), kMix, values.back()));
    }
    REQUIRE(frameOf(kCount - 1) + 32 < 1024);
    const std::vector<float> stream = renderStream(table, 32, 0, 1024, points, {1024}, kMix);
    bool own = true;
    for (std::uint32_t i = 0; i < kSteps; ++i) {
        own = own && stream[frameOf(i)] == values[i] && stream[frameOf(i) - 1] == (i == 0 ? 0.5f : values[i - 1]);
    }
    CHECK(own);
    CHECK(stream[frameOf(kSteps)] == values[kSteps - 1]); // the first beyond them waits for its tick
    const Frames tick = ((frameOf(kSteps) + 31) / 32) * 32;
    CHECK(stream[tick] != values[kSteps - 1]);
    CHECK(stream.back() == values.back());
}

TEST_CASE("Pipeline spends no step of the block's on a point that changes nothing, nor on a second point at one frame")
{
    // A host may repeat a value - a VST3 host sends a point at every block for an automated parameter -
    // and may send two points at one frame, the newest winning. Neither may use up the steps a block
    // lands at their own frames: a change later in the block must still land at its frame.
    const params::Table table = makeTable();
    constexpr std::uint32_t kSteps = Pipeline::kStepsPerBlock;

    // kSteps + 8 points repeating the default 0.5, one frame apart, then a change at 300.
    std::vector<AutomationPoint> repeats;
    for (std::uint32_t i = 0; i < kSteps + 8; ++i) {
        repeats.push_back(valuePoint(static_cast<Frames>(1 + 3 * i), kMix, 0.5f));
    }
    repeats.push_back(valuePoint(300, kMix, 0.9f));
    const std::vector<float> repeated = renderStream(table, 32, 0, 512, repeats, {512}, kMix);
    CHECK(repeated[299] == 0.5f);
    CHECK(repeated[300] == 0.9f);

    // kSteps + 8 points on frame 45, the last 0.95: it lands at 45, as one step.
    std::vector<AutomationPoint> together;
    for (std::uint32_t i = 0; i < kSteps + 8; ++i) {
        together.push_back(valuePoint(45, kMix, i + 1 == kSteps + 8 ? 0.95f : 0.01f * static_cast<float>(i + 1)));
    }
    together.push_back(valuePoint(300, kMix, 0.9f));
    const std::vector<float> stacked = renderStream(table, 32, 0, 512, together, {512}, kMix);
    CHECK(stacked[44] == 0.5f);
    CHECK(stacked[45] == 0.95f);
    CHECK(stacked[300] == 0.9f);
}

TEST_CASE("Pipeline's flush steps an unsmoothed parameter where it happens, active or not")
{
    // A flush is a frame between blocks. A host that cut its blocks there would have the point step the
    // lane at that frame, so a flush steps it too: the next block holds the new value from its first frame,
    // not from its first tick. The block that ended at 40 ended between the ticks at 32 and 64.
    const params::Table table = makeTable();

    // Active: the block before moved kMix, and the next block continues the run of the tick at 32.
    Rig active(table, 32);
    REQUIRE(active.pipe.inbox().push(valuePoint(5, kMix, 0.6f)));
    active.pipe.render(0, 40);
    REQUIRE(active.pipe.inbox().push(valuePoint(0, kMix, 0.9f)));
    active.pipe.flush();
    active.pipe.render(40, 40);
    CHECK(active.pipe.lane(kMix).at(0) == 0.9f);
    CHECK(active.pipe.lane(kMix).at(23) == 0.9f); // frame 63, before the tick

    // Inactive: kMix was never moved, so the flush wakes it and the next block holds from its first frame.
    Rig quiet(table, 32);
    quiet.pipe.render(0, 64);
    quiet.pipe.render(64, 40);
    REQUIRE(quiet.pipe.inbox().push(valuePoint(0, kMix, 0.9f)));
    quiet.pipe.flush();
    quiet.pipe.render(104, 40);
    CHECK(quiet.pipe.lane(kMix).at(0) == 0.9f);
    CHECK(quiet.pipe.lane(kMix).at(23) == 0.9f); // frame 127, before the tick at 128

    // Modulated: the step carries the modulation of the tick before it, as one inside a block does.
    Rig modulated(table, 32);
    const auto addQuarter = [&modulated](const Tick&) noexcept { modulated.pipe.modulation().add(kPlainMod, 0.25f); };
    modulated.pipe.render(0, 40, addQuarter);
    REQUIRE(modulated.pipe.inbox().push(valuePoint(0, kPlainMod, 6.0f)));
    modulated.pipe.flush();
    modulated.pipe.render(40, 40, addQuarter);
    CHECK(modulated.pipe.lane(kPlainMod).at(0) == 6.25f);
}

TEST_CASE("Pipeline keeps a PerNote parameter's points on the tick")
{
    // A PerNote parameter's notes' lanes change at ticks, so its own lane does too: a step between ticks
    // would leave the notes' lanes and the parameter's apart for the rest of the interval.
    const params::Table table = makeTable();
    const std::vector<AutomationPoint> points{valuePoint(21, kNoteGain, 0.9f)};
    const std::vector<float> stream = renderStream(table, 32, 0, 64, points, {64}, kNoteGain);
    CHECK(stream[21] == 0.5f);
    CHECK(stream[31] == 0.5f);
    CHECK(stream[32] == 0.9f);
}

TEST_CASE("Pipeline applies host points delivered with a zero-frame render, as flush() does")
{
    // A zero-frame render used to clear the inbox and return, so a point pushed for it was lost:
    // the lane stayed at the default 0.5 where flush() lands 0.9. It now applies the inbox exactly
    // as flush() does, and the two paths render the same lanes.
    const params::Table table = makeTable();
    Rig zero(table);
    Rig flushed(table);
    REQUIRE(zero.pipe.inbox().push(valuePoint(0, kMix, 0.9f)));
    REQUIRE(flushed.pipe.inbox().push(valuePoint(0, kMix, 0.9f)));
    zero.pipe.render(64, 0);
    flushed.pipe.flush();
    CHECK(zero.pipe.inbox().points().empty());
    zero.pipe.render(64, 64);
    flushed.pipe.render(64, 64);
    const float zeroFirst = zero.pipe.lane(kMix).first();
    const float flushedFirst = flushed.pipe.lane(kMix).first();
    std::printf("    point 0.9 on a 0.5 parameter: zero-frame render then a block reads lane %.3f, value %.3f; "
                "flush then a block reads lane %.3f\n",
                static_cast<double>(zeroFirst), static_cast<double>(zero.pipe.value(kMix)), static_cast<double>(flushedFirst));
    CHECK(zeroFirst == 0.9f);
    CHECK(zero.pipe.value(kMix) == 0.9f);
    CHECK(flushedFirst == 0.9f);
    CHECK(zero.pipe.lane(kMix).last() == flushed.pipe.lane(kMix).last());
}

TEST_CASE("Pipeline flush lands a point held from the previous block before the points it flushes")
{
    // A point after a block's last tick waits for the next block's first tick. When host traffic
    // is flushed between the two blocks (a zero-frame process), the held point is older than the
    // flushed one and must not land over it at the next block.
    const params::Table table = makeTable();
    for (const bool zeroFrame : {false, true}) {
        CAPTURE(zeroFrame);
        Rig rig(table);
        REQUIRE(rig.pipe.inbox().push(valuePoint(35, kMix, 0.7f)));
        rig.pipe.render(0, 40); // the tick at 32 comes before the point: it waits
        REQUIRE(rig.pipe.inbox().push(valuePoint(0, kMix, 0.9f)));
        if (zeroFrame) {
            rig.pipe.render(40, 0);
        } else {
            rig.pipe.flush();
        }
        rig.pipe.render(40, 64);
        std::printf("    held 0.7, then 0.9 %s: the next block's first tick reads %.3f, value %.3f\n",
                    zeroFrame ? "in a zero-frame render" : "flushed", static_cast<double>(rig.pipe.lane(kMix).at(24)),
                    static_cast<double>(rig.pipe.value(kMix)));
        CHECK(rig.pipe.lane(kMix).at(24) == 0.9f); // frame 64, the block's first tick
        CHECK(rig.pipe.value(kMix) == 0.9f);
    }
}

TEST_CASE("Pipeline keeps the newer of a host point held for the next tick and what Control wrote after it, under every block plan")
{
    // A point after its block's last tick waits for the next block's first tick. Until 2026-11-13 the
    // store took it then as well, at the start of the next render and before that render looked at the
    // store: over an edit or a load Control had made since - a newer value - unless a block boundary
    // lay between the point and the edit, in which case the edit won. The block plan chose (RS-12b;
    // found by the Chaos Engine session in a product's block-plan test). The store takes the point in
    // the block it came in now, and only the lane waits.
    //
    // The scene: ticks every 32 frames, the host's point at frame 40, Control's word between two blocks
    // at frame 50, and no tick between the two. The first plan has no boundary between 40 and 50; the
    // others have one or two.
    const params::Table table = makeTable();
    constexpr Frames kPoint = 40;
    constexpr Frames kEdit = 50;
    constexpr Frames kEnd = 256;
    struct Outcome {
        std::vector<float> stream;
        float value = 0.0f;
        float stored = 0.0f;
        float storedAfterThePoint = 0.0f;
    };
    using ControlFn = std::function<void(Rig&)>;
    const auto run = [&](std::uint32_t param, float host, const std::vector<Frames>& ends, const ControlFn& before,
                         const ControlFn& atTheEdit) {
        Rig rig(table);
        Outcome out;
        out.stream.assign(kEnd, 0.0f);
        std::vector<float> block(kEnd, 0.0f);
        if (before) {
            before(rig);
        }
        Frames at = 0;
        for (const Frames end : ends) {
            const bool holdsThePoint = at <= kPoint && kPoint < end;
            if (holdsThePoint) {
                REQUIRE(rig.pipe.inbox().push(valuePoint(kPoint - at, param, host)));
            }
            rig.pipe.render(static_cast<std::int64_t>(at), end - at);
            rig.pipe.lane(param).render(std::span<float>(block.data(), end - at));
            for (Frames f = 0; f < end - at; ++f) {
                out.stream[static_cast<std::size_t>(at + f)] = block[f];
            }
            if (holdsThePoint) {
                out.storedAfterThePoint = rig.store.get(param);
            }
            if (end == kEdit && atTheEdit) {
                atTheEdit(rig);
            }
            at = end;
        }
        out.value = rig.pipe.value(param);
        out.stored = rig.store.get(param);
        return out;
    };
    const std::vector<std::vector<Frames>> plans = {
        {50, 256}, {45, 50, 256}, {41, 50, 256}, {33, 47, 50, 64, 256}, {50, 51, 256}};

    struct Case {
        const char* name;
        std::uint32_t param;
        float host;
        float control;
    };
    for (const Case& c : {Case{"a linear ramp", kRamp, 0.8f, 0.3f}, Case{"an exponential", kGain, -6.0f, -20.0f},
                          Case{"a slew", kSlew, 0.8f, 0.3f}, Case{"no smoothing", kMix, 0.8f, 0.3f}}) {
        CAPTURE(c.name);
        const float initial = Rig(table).store.get(c.param);
        state::Tree loaded;
        {
            const base::NonRealtime nrt;
            ValueStore source(nrt, table);
            source.set(c.param, c.control);
            source.saveTo(loaded);
        }
        const ControlFn edit = [&](Rig& rig) { rig.store.set(c.param, c.control); };
        const ControlFn load = [&](Rig& rig) { REQUIRE(rig.store.loadFrom(loaded).ok()); };
        const ControlFn grab = [&](Rig& rig) { rig.store.beginGesture(c.param); };
        const ControlFn letGo = [&](Rig& rig) { rig.store.endGesture(c.param); };

        // Control's word is the newer: it stands, under every plan, and the lanes are one lane.
        const Outcome edited = run(c.param, c.host, plans[0], {}, edit);
        const Outcome loadedOver = run(c.param, c.host, plans[0], {}, load);
        // Nobody says anything after the point: it lands, and the store has it from its own block.
        const Outcome alone = run(c.param, c.host, plans[0], {}, {});
        // The point comes while a hand is on the control, which lets go at the edit: refused in the
        // block it came in, wherever the blocks are cut. (It was asked about at the next render.)
        const Outcome held = run(c.param, c.host, plans[0], grab, letGo);
        std::printf("    %s: the host's %.2f at 40, Control's %.2f at 50: ends at %.2f edited, %.2f loaded over, %.2f left "
                    "alone, %.2f under a gesture\n",
                    c.name, static_cast<double>(c.host), static_cast<double>(c.control), static_cast<double>(edited.value),
                    static_cast<double>(loadedOver.value), static_cast<double>(alone.value), static_cast<double>(held.value));
        CHECK(edited.value == c.control);
        CHECK(edited.stored == c.control);
        CHECK(loadedOver.value == c.control);
        CHECK(loadedOver.stored == c.control);
        CHECK(alone.value == c.host);
        CHECK(alone.stored == c.host);
        CHECK(alone.storedAfterThePoint == c.host);
        CHECK(alone.stream.back() != initial); // the lane went where the point said
        CHECK(held.value == initial);
        CHECK(held.stored == initial);
        CHECK(held.storedAfterThePoint == initial);
        for (std::size_t p = 1; p < plans.size(); ++p) {
            CAPTURE(p);
            const Outcome editedHere = run(c.param, c.host, plans[p], {}, edit);
            CHECK(editedHere.value == edited.value);
            CHECK(editedHere.stored == edited.stored);
            CHECK(editedHere.stream == edited.stream);
            const Outcome loadedHere = run(c.param, c.host, plans[p], {}, load);
            CHECK(loadedHere.value == loadedOver.value);
            CHECK(loadedHere.stream == loadedOver.stream);
            const Outcome aloneHere = run(c.param, c.host, plans[p], {}, {});
            CHECK(aloneHere.value == alone.value);
            CHECK(aloneHere.stored == alone.stored);
            CHECK(aloneHere.stream == alone.stream);
            const Outcome heldHere = run(c.param, c.host, plans[p], grab, letGo);
            CHECK(heldHere.value == held.value);
            CHECK(heldHere.stored == held.stored);
            CHECK(heldHere.stream == held.stream);
        }
    }

    // What the store takes is the legal value, as it is for a point that lands on a tick.
    const Outcome outside = run(kRamp, 1.7f, plans[0], {}, {});
    CHECK(outside.storedAfterThePoint == 1.0f);
    CHECK(outside.value == 1.0f);

    // A listener hears of the host's value once, when the lane has taken it; get() has it from the
    // block the point came in.
    Rig heard(table);
    RecordingListener listener;
    heard.store.addListener(&listener);
    REQUIRE(heard.pipe.inbox().push(valuePoint(kPoint, kRamp, 0.8f)));
    heard.pipe.render(0, kEdit);
    heard.pipe.publishSnapshot();
    static_cast<void>(heard.store.poll());
    CHECK(listener.hostCalls == 0);
    CHECK(heard.store.get(kRamp) == 0.8f);
    heard.pipe.render(static_cast<std::int64_t>(kEdit), kEnd - kEdit);
    heard.pipe.publishSnapshot();
    REQUIRE(heard.store.poll());
    CHECK(listener.hostCalls == 1);
    CHECK(listener.lastIndex == kRamp);
    CHECK(listener.lastValue == 0.8f);
    CHECK(listener.lastSource == params::EditSource::Host);
    heard.store.removeListener(&listener);

    // A reset between the two blocks keeps the point, snapped to: the store has it. (The held value
    // went with the reset before, and the store had never had it.)
    Rig restarted(table);
    REQUIRE(restarted.pipe.inbox().push(valuePoint(kPoint, kRamp, 0.8f)));
    restarted.pipe.render(0, kEdit);
    restarted.pipe.reset();
    CHECK(restarted.pipe.value(kRamp) == 0.8f);
    restarted.pipe.render(static_cast<std::int64_t>(kEdit), kEnd - kEdit);
    CHECK(restarted.pipe.lane(kRamp).first() == 0.8f);
}

TEST_CASE("Pipeline with a one-frame interval reproduces a sample-accurate reference")
{
    const params::Table table = makeTable();
    constexpr Frames kTotal = 256;
    const std::vector<AutomationPoint> points{
        valuePoint(0, kMix, 0.10f),   valuePoint(1, kMix, 0.20f),  valuePoint(37, kMix, 0.90f),
        valuePoint(38, kMix, 0.05f),  valuePoint(200, kMix, 0.60f), valuePoint(255, kMix, 1.00f),
    };

    // An unsmoothed parameter: the reference is a zero-order hold of the points.
    const std::vector<float> stream = renderStream(table, 1, 0, kTotal, points, {64}, kMix);
    float held = 0.5f;
    std::size_t next = 0;
    bool matches = true;
    for (Frames f = 0; f < kTotal; ++f) {
        while (next < points.size() && points[next].frame == f) {
            held = points[next].value;
            ++next;
        }
        if (stream[f] != held) {
            matches = false;
        }
    }
    REQUIRE(matches);
}

TEST_CASE("Pipeline with a one-frame interval smooths per sample like a bare smoother, one frame later")
{
    // A smoothed run reaches each tick's stepped value at the next tick (ADR-0007, amended
    // 2026-09-30), so at a one-frame interval the lane is the bare smoother's output one frame late.
    const params::Table table = makeTable();
    constexpr Frames kTotal = 192;
    const std::vector<AutomationPoint> points{
        valuePoint(0, kGain, 12.0f),
        valuePoint(64, kGain, -60.0f),
        valuePoint(150, kGain, -24.0f),
    };
    const std::vector<float> stream = renderStream(table, 1, 0, kTotal, points, {17, 3, 128}, kGain);

    const params::Mapping mapping = table.at(kGain).mapping;
    keel::dsp::ExpSmoother reference;
    reference.configure(0.02f, 48000.0, 1);
    reference.snap(mapping.toNormalized(0.0f));
    float target = mapping.toNormalized(0.0f);

    std::size_t next = 0;
    bool matches = true;
    float expected = 0.0f; // the default, which the lane holds until the first tick's value arrives
    for (Frames f = 0; f < kTotal; ++f) {
        while (next < points.size() && points[next].frame == f) {
            const float normalized = mapping.toNormalized(points[next].value);
            if (normalized != target) {
                target = normalized;
                reference.setTarget(target);
            }
            ++next;
        }
        if (stream[f] != expected) {
            matches = false;
        }
        expected = mapping.toPlain(reference.tick());
    }
    REQUIRE(matches);
}

// ---- Exit criterion: block-plan invariance ----------------------------------------------------------

TEST_CASE("Pipeline value streams are bit-identical under every block plan, unaligned events included")
{
    const params::Table table = makeTable();
    constexpr Frames kTotal = 1024;
    const std::vector<std::vector<Frames>> plans{
        {1024}, {512}, {64}, {1}, {13, 5, 128, 1, 77}, {3, 3, 3, 250},
    };
    const std::uint32_t probes[] = {kGain, kMix, kRamp, kShape, kSlew, kPlainMod};

    const ModulationFn modulate = [](const Tick& tick, params::ModulationInput& input) {
        const float phase = static_cast<float>(tick.index % 17) / 17.0f;
        input.add(kGain, 0.1f * phase);
        input.add(kPlainMod, 2.0f * phase);
    };

    for (const Frames interval : {Frames{1}, Frames{16}, Frames{32}, Frames{64}}) {
        for (const std::int64_t start : {std::int64_t{0}, std::int64_t{5}, std::int64_t{37}}) {
            for (const std::uint32_t index : probes) {
                CAPTURE(interval, start, index);
                std::vector<AutomationPoint> points;
                const params::Mapping& mapping = table.at(index).mapping;
                for (Frames frame = 3; frame < kTotal; frame += 37) {
                    const float normalized = 0.05f + 0.09f * static_cast<float>((frame * 7) % 11);
                    points.push_back(valuePoint(frame, index, mapping.toPlain(normalized)));
                }
                const std::vector<float> reference =
                    renderStream(table, interval, start, kTotal, points, plans[0], index, modulate);
                for (std::size_t p = 1; p < plans.size(); ++p) {
                    const std::vector<float> other =
                        renderStream(table, interval, start, kTotal, points, plans[p], index, modulate);
                    REQUIRE(other.size() == reference.size());
                    const std::size_t difference = firstDifference(reference, other);
                    CAPTURE(p, difference);
                    REQUIRE(difference == reference.size());
                }
            }
        }
    }
}

TEST_CASE("Pipeline control ticks lie on the absolute grid whatever the block start")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);

    std::vector<std::int64_t> positions;
    std::vector<Frames> frames;
    const auto record = [&](const Tick& tick) {
        positions.push_back(tick.position);
        frames.push_back(tick.frame);
        CHECK(tick.index == tick.position / 32);
    };
    rig.pipe.render(37, 100, record);
    REQUIRE(positions == std::vector<std::int64_t>{64, 96, 128});
    REQUIRE(frames == std::vector<Frames>{27, 59, 91});

    positions.clear();
    rig.pipe.render(137, 20, record);  // no multiple of 32 in [137, 157)
    CHECK(positions.empty());

    positions.clear();
    rig.pipe.render(160, 32, record);
    REQUIRE(positions == std::vector<std::int64_t>{160});
}

// ---- Exit criterion: no allocation on the audio path ------------------------------------------------

TEST_CASE("Pipeline render, lanes and snapshots allocate nothing")
{
    if (!base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }
    const params::Table table = makeTable();
    Rig rig(table, 32);
    rig.store.set(kGain, 6.0f);
    std::vector<float> block(128, 0.0f);

    const std::uint64_t allocationsBefore = base::guard::allocationCount();
    std::uint32_t violations = 0;
    float sink = 0.0f;
    {
        RealtimeProbe probe;
        for (int b = 0; b < 8; ++b) {
            static_cast<void>(rig.pipe.inbox().push(valuePoint(0, kMix, 0.2f)));
            static_cast<void>(rig.pipe.inbox().push(valuePoint(5, kGain, -3.0f)));
            static_cast<void>(rig.pipe.inbox().push(valuePoint(64, kShape, 3.0f)));
            static_cast<void>(rig.pipe.inbox().push(valuePoint(96, kRamp, 0.3f)));
            static_cast<void>(rig.pipe.inbox().push(valuePoint(127, kMix, 0.7f)));
            static_cast<void>(rig.pipe.inbox().push(
                AutomationPoint{0, kNoteGain, 0.9f, PointKind::Value, NoteScope{.noteId = 3}}));
            const auto modulate = [&](const Tick&) noexcept {
                rig.pipe.modulation().add(kGain, 0.05f);
                rig.pipe.modulation().add(kFreq, -0.1f);
            };
            rig.pipe.render(static_cast<std::int64_t>(b) * 128 + 5, 128, modulate);
            for (std::uint32_t i = 0; i < rig.pipe.size(); ++i) {
                const Lane lane = rig.pipe.lane(i);
                lane.render(block);
                sink += block[127] + rig.pipe.final(i) + (rig.pipe.changed(i) ? 1.0f : 0.0f);
                sink += rig.pipe.noteLane(i, NoteScope{.noteId = 3}).last();
            }
            rig.pipe.publishSnapshot();
        }
        rig.pipe.reset();
        violations = RealtimeProbe::violations();
    }
    const std::uint64_t allocationsAfter = base::guard::allocationCount();

    REQUIRE(violations == 0);
    REQUIRE(allocationsAfter == allocationsBefore);
    REQUIRE(std::isfinite(sink));
}

// ---- Smoothing ----------------------------------------------------------------------------------------

TEST_CASE("Pipeline exponential smoothing reaches ninety-nine percent in the configured time")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);

    const float start = rig.normalizedAtTick(kGain);
    rig.store.set(kGain, 12.0f);  // normalized 1
    const float step = 1.0f - start;
    REQUIRE(step > 0.1f);

    // 0.02 s at 48 kHz with a 32-frame interval is exactly 30 ticks, and the lane is 99 % of the way
    // at the 30th tick after the one that applied the change: 20 ms after it to the frame. (It used
    // to get there a tick early, by stepping the first tick's share into the lane at once.)
    rig.runTicks(30);
    const float residual29 = std::fabs(1.0f - rig.normalizedAtTick(kGain));
    rig.runTicks(1);
    const float residual30 = std::fabs(1.0f - rig.normalizedAtTick(kGain));
    CHECK(residual29 > 0.01f * step);
    CHECK(residual30 <= 0.0102f * step);
    CHECK(residual30 >= 0.0098f * step);

    // A long tail settles exactly, the lane goes constant and the parameter goes inactive.
    rig.runTicks(200);
    CHECK(rig.atTick(kGain) == 12.0f);
    CHECK(rig.pipe.lane(kGain).isConstant());
    CHECK_FALSE(rig.pipe.changed(kGain));
    CHECK(rig.pipe.activeCount() == 0);
}

TEST_CASE("Pipeline exponential smoothing settles and goes inactive however long its time")
{
    // The review's K8: single precision stalls an exponential approach once (1 - pole) of the
    // residual is under half an ulp of the value, which at interval 32 begins near 0.1 s, not "tens
    // of seconds" as smoother.hpp said. The stalled residual (2e-6 to 5.8e-4) sat above the settle
    // limit for good, so the parameter stayed active and its lane never went back to Constant. Every
    // case must go inactive, on its target exactly, within THREE times its 99 % time: the residual
    // after k such times is 0.01^k of the step and the settle limit is 1e-6, so a step of the whole
    // range needs log(1e-6) / log(0.01) = 3 of them however exact the arithmetic (the review asked
    // for two, which no exponential with that limit can meet: 20 ms takes 2.9 today).
    for (const float seconds : {0.02f, 0.2f, 1.0f, 60.0f}) {
        for (const float target : {1.0f, 0.9f, 0.6f, 0.0f}) {
            CAPTURE(seconds, target);
            const params::Table table = makeLevelTable(params::Smoothing::Exponential, seconds);
            Rig rig(table, 32, 512);
            rig.store.set(0, target);
            // Plus two 64-frame blocks: the lane reaches the settled value one tick after the
            // smoother does, and a parameter goes inactive after a block in which its lane was flat.
            const auto limit = static_cast<std::int64_t>(3.0 * static_cast<double>(seconds) * 48000.0) + 128;
            std::int64_t inactiveAt = -1;
            for (std::int64_t position = 0; position < limit; position += 64) {
                rig.pipe.render(position, 64);
                if (rig.pipe.activeCount() == 0) {
                    inactiveAt = position + 64;
                    break;
                }
            }
            const float residual = std::fabs(rig.pipe.lane(0).last() - target);
            if (target == 0.9f) {
                std::printf("    Exponential %5.2f s to %.1f: inactive after %.3f s = %.2f x its time, residual %.3g\n",
                            static_cast<double>(seconds), static_cast<double>(target),
                            inactiveAt < 0 ? -1.0 : static_cast<double>(inactiveAt) / 48000.0,
                            inactiveAt < 0 ? -1.0 : static_cast<double>(inactiveAt) / 48000.0 / static_cast<double>(seconds),
                            static_cast<double>(residual));
            }
            CHECK(inactiveAt >= 0);
            CHECK(rig.pipe.lane(0).isConstant());
            CHECK(rig.pipe.lane(0).first() == target);
        }
    }
}

TEST_CASE("Pipeline linear smoothing lands on the target after the configured time")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);

    rig.store.set(kRamp, 1.0f);
    // 0.01 s at 48 kHz with a 32-frame interval is exactly 15 ticks: the lane lands on the target
    // at the 15th tick after the one that applied the change, 10 ms after it.
    rig.runTicks(15);
    CHECK(rig.atTick(kRamp) < 1.0f);
    CHECK(rig.atTick(kRamp) > 0.8f);
    rig.runTicks(1);
    CHECK(rig.atTick(kRamp) == 1.0f);
}

TEST_CASE("Pipeline slew limiting crosses the range in the configured time")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);

    // 15 ticks, counted from the tick that applied the change (the lane reaches each tick's value at
    // the next one).
    rig.store.set(kSlew, 1.0f);
    rig.runTicks(15);
    CHECK(rig.atTick(kSlew) < 1.0f);
    CHECK(rig.atTick(kSlew) > 0.9f);
    rig.runTicks(1);
    CHECK(rig.atTick(kSlew) == 1.0f);

    // Half the range takes half the time.
    rig.store.set(kSlew, 0.5f);
    rig.runTicks(8);
    CHECK(rig.atTick(kSlew) > 0.5f);
    rig.runTicks(1);
    CHECK(rig.atTick(kSlew) == 0.5f);
}

TEST_CASE("Pipeline snaps at the tick when smoothing is none and when the mapping is stepped")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);

    rig.store.set(kMix, 0.9f);
    rig.store.setNormalized(kShape, 0.6f);  // asks for exponential smoothing; stepped wins
    rig.store.set(kBypass, 1.0f);
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.9f);
    CHECK(rig.pipe.lane(kMix).last() == 0.9f);
    CHECK(rig.atTick(kShape) == 2.0f);
    CHECK(rig.atTick(kBypass) == 1.0f);

    // A stepped parameter only reports a change when its step changes.
    rig.runTicks(1);
    REQUIRE_FALSE(rig.pipe.changed(kShape));
    rig.store.setNormalized(kShape, 0.7f);  // still bucket 2
    rig.runTicks(1);
    CHECK(rig.atTick(kShape) == 2.0f);
    CHECK_FALSE(rig.pipe.changed(kShape));
    rig.store.setNormalized(kShape, 0.9f);  // bucket 3
    rig.runTicks(1);
    CHECK(rig.atTick(kShape) == 3.0f);
    CHECK(rig.pipe.changed(kShape));
}

TEST_CASE("Pipeline ramps a smoothed lane from where it is to each tick's value at the next tick")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);
    rig.store.set(kRamp, 1.0f);  // 15 ticks of 1/15 each
    rig.pipe.render(0, 64);

    const Lane lane = rig.pipe.lane(kRamp);
    REQUIRE(lane.kind() == Lane::Kind::Runs);
    REQUIRE(lane.runs().size() == 2);
    const float perTick = 1.0f / 15.0f;
    CHECK(lane.at(0) == 0.0f);  // the change does not step the lane at the tick that applies it
    CHECK(std::fabs(lane.at(32) - perTick) <= 1e-6f);
    CHECK(std::fabs(lane.at(16) - 0.5f * perTick) <= 1e-6f);  // halfway through the first ramp
    CHECK(std::fabs(lane.last() - (1.0f + 31.0f / 32.0f) * perTick) <= 1e-6f);
}

TEST_CASE("Pipeline moves a smoothed lane no faster than a per-sample smoother when its target changes")
{
    // The 2026-09-30 review's K1: the evaluation rule put the stepped value AT the tick, while the
    // previous run was heading for a prediction made with the old target, so every retarget stepped
    // the lane in one frame - by (1 - pole) of the change for Exponential, 0.142 for the 20 ms
    // default at interval 32, against 0.0048 for a smoother running per sample. The bound here is
    // that per-sample smoother's largest one-frame change, with 10 % to spare: 1 - pole_sample of the
    // step for Exponential, the step over the ramp's frames for Linear, the slew rate for Slew.
    constexpr double kRate = 48000.0;
    constexpr Frames kInterval = 32;
    struct Case {
        params::Smoothing kind;
        float seconds;
        const char* name;
    };
    // 23.03 ms is COLLISION's depth glide (the review's K5): a one-pole per sample with a 5 ms time
    // constant, 99 % at 4.605 times that - so its bound below is that glide's own first step, and the
    // Pipeline's Exponential at the same time must move no faster than the product's hand-rolled one.
    const Case cases[] = {
        {params::Smoothing::Exponential, 0.020f, "Exponential 20 ms"},
        {params::Smoothing::Exponential, 0.005f, "Exponential 5 ms"},
        {params::Smoothing::Exponential, 0.001f, "Exponential 1 ms"},
        {params::Smoothing::Exponential, 0.0230259f, "Exponential 23 ms"},
        {params::Smoothing::Linear, 0.020f, "Linear 20 ms"},
        {params::Smoothing::Slew, 0.020f, "Slew 20 ms"},
    };
    const std::vector<std::vector<Frames>> plans{{64}, {37, 5, 128, 1, 90}};
    for (const Case& c : cases) {
        const params::Table table = makeLevelTable(c.kind, c.seconds);
        const double frames = static_cast<double>(c.seconds) * kRate;
        // The per-sample smoother's largest one-frame change for a step of `delta`.
        const auto perSample = [&](double delta) {
            switch (c.kind) {
            case params::Smoothing::Exponential:
                return delta * (1.0 - std::exp(keel::dsp::kLnSettleFraction / frames));
            case params::Smoothing::Linear: {
                const double ticks = std::floor(frames / kInterval + 0.5);
                return delta / ((ticks < 1.0 ? 1.0 : ticks) * kInterval);
            }
            case params::Smoothing::Slew:
                return delta < 1.0 / frames ? delta : 1.0 / frames;
            case params::Smoothing::None:
                break;
            }
            return delta;
        };
        for (const Change change : {Change::Control, Change::HostValue}) {
            for (const Frames at : {Frames{0}, Frames{7}, Frames{45}, Frames{100}, Frames{333}}) {
                const Frames total = at + static_cast<Frames>(4.0 * frames) + 256;
                for (std::size_t p = 0; p < plans.size(); ++p) {
                    CAPTURE(c.name, change == Change::Control ? "Control" : "host point", at, p);
                    // From rest: 0.25 to 1.
                    const std::vector<float> rise = renderChange(table, change, 1.0f, at, -1, total, plans[p]);
                    const auto [riseStep, riseAt] = largestStep(rise, 0.25f);
                    const double riseBound = 1.1 * perSample(0.75);
                    // In flight: back to 0 after a third of the smoothing time, from wherever the lane
                    // is (never more than 1 away).
                    const std::int64_t back = static_cast<std::int64_t>(at) + static_cast<std::int64_t>(frames / 3.0);
                    const std::vector<float> reversal = renderChange(table, change, 1.0f, at, back, total, plans[p]);
                    const auto [reversalStep, reversalAt] = largestStep(reversal, 0.25f);
                    const double reversalBound = 1.1 * perSample(1.0);
                    if (at == 45 && p == 0) {
                        std::printf("    %-17s %-10s largest one-frame change %.5f at frame %zu (bound %.5f); "
                                    "reversed in flight %.5f at frame %zu (bound %.5f)\n",
                                    c.name, change == Change::Control ? "Control" : "host point",
                                    static_cast<double>(riseStep), riseAt, riseBound,
                                    static_cast<double>(reversalStep), reversalAt, reversalBound);
                    }
                    CHECK(static_cast<double>(riseStep) <= riseBound);
                    CHECK(static_cast<double>(reversalStep) <= reversalBound);
                    // And the change is not lost: the lane ends where it was sent.
                    CHECK(rise.back() == 1.0f);
                    CHECK(reversal.back() == 0.0f);
                }
            }
        }
    }
}

TEST_CASE("Pipeline's smoothed gain change leaves no click above 2 kHz")
{
    // What the continuity rule is for, measured in the audio domain (the review's critic, whose
    // dBFS figures the review left NOT VERIFIED): a 60 Hz sine at 0.5 times a gain lane that an editor
    // moves from 0.25 to 1, through a fourth-order Butterworth high-pass at 2 kHz, the peak over 16
    // phases of the sine. The sine alone leaves about -128 dBFS through the filter. Measured by this
    // test on 2026-09-30, unsmoothed -11.5 dBFS; with the step at the tick (the old rule put back)
    // Exponential 20 ms -28.5, 5 ms -18.3, Linear 20 ms -41.1; with the continuity rule -56.2, -46.0
    // and -68.8. Each ceiling is 20 dB under the old rule's figure. (The critic's own method gave
    // other numbers - -20.2 unsmoothed, -37.1 and -65.1 for 20 ms - and the same order.)
    constexpr double kRate = 48000.0;
    constexpr Frames kTotal = 16384;
    constexpr Frames kChange = 8192; // the edit lands at the first tick of the block that starts here
    // RBJ high-pass sections at 2 kHz for a fourth-order Butterworth response.
    struct Section {
        double b0, b1, b2, a1, a2;
        double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;
        double run(double x) {
            const double y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1;
            x1 = x;
            y2 = y1;
            y1 = y;
            return y;
        }
    };
    const auto highPass = [&](double q) {
        const double w = 2.0 * 3.14159265358979323846 * 2000.0 / kRate;
        const double alpha = std::sin(w) / (2.0 * q);
        const double a0 = 1.0 + alpha;
        const double c = std::cos(w);
        return Section{(1.0 + c) / 2.0 / a0, -(1.0 + c) / a0, (1.0 + c) / 2.0 / a0, -2.0 * c / a0, (1.0 - alpha) / a0};
    };
    struct Case {
        params::Smoothing kind;
        float seconds;
        const char* name;
        double ceilingDb; // what it must stay under
    };
    for (const Case& c : {Case{params::Smoothing::None, 0.0f, "None", 0.0},
                          Case{params::Smoothing::Exponential, 0.02f, "Exponential 20 ms", -48.5},
                          Case{params::Smoothing::Exponential, 0.005f, "Exponential 5 ms", -38.3},
                          Case{params::Smoothing::Linear, 0.02f, "Linear 20 ms", -61.1}}) {
        const params::Table table = makeLevelTable(c.kind, c.seconds);
        double worst = 0.0;
        for (int phaseIndex = 0; phaseIndex < 16; ++phaseIndex) {
            const base::NonRealtime nrt;
            ValueStore store(nrt, table);
            Pipeline pipe(store);
            REQUIRE(pipe.prepare(nrt, makeConfig(32, 512)).ok());
            Section first = highPass(0.54119610);
            Section second = highPass(1.30656296);
            std::vector<float> gain(64, 0.0f);
            const double phase = 2.0 * 3.14159265358979323846 * phaseIndex / 16.0;
            for (Frames cursor = 0; cursor < kTotal; cursor += 64) {
                if (cursor == kChange) {
                    store.set(0, 1.0f);
                }
                pipe.render(static_cast<std::int64_t>(cursor), 64);
                pipe.lane(0).render(std::span<float>(gain.data(), 64));
                for (Frames f = 0; f < 64; ++f) {
                    const double n = static_cast<double>(cursor + f);
                    const double x = 0.5 * std::sin(2.0 * 3.14159265358979323846 * 60.0 * n / kRate + phase) * static_cast<double>(gain[f]);
                    const double y = second.run(first.run(x));
                    if (cursor + f >= kChange - 2048) { // the filters have long settled from the start
                        worst = std::fmax(worst, std::fabs(y));
                    }
                }
            }
        }
        const double db = 20.0 * std::log10(worst);
        std::printf("    %-17s 0.25 to 1 on a 60 Hz sine at 0.5: worst peak above 2 kHz %.1f dBFS\n", c.name, db);
        if (c.kind != params::Smoothing::None) {
            CHECK(db <= c.ceilingDb);
        }
    }
}

TEST_CASE("Pipeline continues a smoothed lane from where it was when the host's block positions repeat or jump")
{
    // Found by EARTHQUAKE's tests on 2026-09-30, which render every block at position 256: the first
    // version of the continuity rule started a run from the parameter's inactive constant whenever a
    // tick did not follow the previous one, and that constant is stale while the parameter is active,
    // so every block restarted from it - its 20 ms parameters dipped to their old value at every block
    // and never settled. A position that repeats or jumps must neither step the lane nor stop it
    // settling.
    for (const params::Smoothing kind : {params::Smoothing::Linear, params::Smoothing::Exponential}) {
        const params::Table table = makeLevelTable(kind, 0.02f);
        const base::NonRealtime nrt;
        ValueStore store(nrt, table);
        Pipeline pipe(store);
        REQUIRE(pipe.prepare(nrt, makeConfig(32, 512)).ok());
        std::vector<float> stream;
        std::vector<float> block(256, 0.0f);
        std::int64_t firstInactive = -1;
        std::int64_t secondInactive = -1;
        for (int b = 0; b < 60; ++b) {
            // 0.25 to 1 over blocks all rendered at 256, as EARTHQUAKE's tests do. Then, from block 15,
            // 1 to 0 over three contiguous blocks far ahead, a jump back to 0, an unaligned jump (which
            // holds the lane until its first tick), and contiguous blocks after it.
            if (b == 0) {
                store.set(0, 1.0f);
            }
            if (b == 15) {
                store.set(0, 0.0f);
            }
            std::int64_t position = 256;
            if (b >= 15 && b < 18) {
                position = 10000 + 256 * static_cast<std::int64_t>(b - 15);
            } else if (b == 18) {
                position = 0;
            } else if (b >= 19) {
                position = 4869 + 256 * static_cast<std::int64_t>(b - 19);
            }
            pipe.render(position, 256);
            pipe.lane(0).render(block);
            stream.insert(stream.end(), block.begin(), block.end());
            if (b < 15 && firstInactive < 0 && pipe.activeCount() == 0) {
                firstInactive = b;
            }
            if (b >= 15 && secondInactive < 0 && pipe.activeCount() == 0) {
                secondInactive = b;
            }
        }
        // A smoother running per sample moves at most this much in one frame for a step of 1. Blocks
        // at one repeated position must keep within it, as contiguous ones do. Across a real jump the
        // lane starts its next run where it stopped, so it never steps, but that one run carries what
        // was left of the interrupted one as well as the next tick's step: up to twice as steep.
        const double perSample = kind == params::Smoothing::Linear
                                     ? 1.0 / 960.0
                                     : 1.0 - std::exp(keel::dsp::kLnSettleFraction / 960.0);
        const std::vector<float> repeated(stream.begin(), stream.begin() + 15 * 256);
        const auto [repeatStep, repeatAt] = largestStep(repeated, 0.25f);
        const auto [step, at] = largestStep(stream, 0.25f);
        std::printf("    %-11s blocks at one repeated position: largest one-frame change %.5f at frame %zu (bound %.5f); "
                    "across jumps %.5f at frame %zu (bound %.5f); inactive after blocks %lld and %lld, ends at %.6f\n",
                    kind == params::Smoothing::Linear ? "Linear" : "Exponential", static_cast<double>(repeatStep),
                    repeatAt, 1.1 * 0.75 * perSample, static_cast<double>(step), at, 2.1 * perSample,
                    static_cast<long long>(firstInactive), static_cast<long long>(secondInactive),
                    static_cast<double>(stream.back()));
        CHECK(static_cast<double>(repeatStep) <= 1.1 * 0.75 * perSample);
        CHECK(static_cast<double>(step) <= 2.1 * perSample);
        CHECK(firstInactive >= 0);
        CHECK(secondInactive >= 0);
        CHECK(stream[15 * 256 - 1] == 1.0f);
        CHECK(stream.back() == 0.0f);
        CHECK(pipe.lane(0).isConstant());
    }
}

TEST_CASE("Pipeline follows a host's automation ramp on the control grid, with the lag its smoothing sets")
{
    // The review's K6: host points are not sample-accurate and not followed as a trajectory - a point
    // lands at the first tick at or after its frame and is a target for the parameter's smoothing,
    // like an editor's jump. This pins what that means for the automation a VST3 host sends: a ramp
    // of 0 to 1 over a second, as a point at the first and the last frame of each 512-frame block.
    // What Keel guarantees is the same lane under every block plan, given the same points; following
    // the ramp between its points instead would need the next point before its block arrives, which
    // a host split differently would not have delivered yet - so no interpolating mode can keep
    // that guarantee, and the lag below is the price of it (ADR-0007, Implementation notes).
    constexpr Frames kTotal = 60000;
    std::vector<AutomationPoint> points;
    for (Frames block = 0; block + 512 <= 48000; block += 512) {
        points.push_back(valuePoint(block, 0, static_cast<float>(block) / 48000.0f));
        points.push_back(valuePoint(block + 511, 0, static_cast<float>(block + 511) / 48000.0f));
    }
    points.push_back(valuePoint(48000, 0, 1.0f));
    const auto ideal = [](Frames f) { return f >= 48000 ? 1.0 : static_cast<double>(f) / 48000.0; };
    struct Case {
        params::Smoothing kind;
        float seconds;
        const char* name;
    };
    for (const Case& c : {Case{params::Smoothing::None, 0.0f, "None"}, Case{params::Smoothing::Linear, 0.02f, "Linear 20 ms"},
                          Case{params::Smoothing::Exponential, 0.02f, "Exponential 20 ms"}}) {
        CAPTURE(c.name);
        // Starting at 0, where the ramp starts.
        const params::Table table = makeLevelTable(c.kind, c.seconds, params::Automatable, 0.0f);
        const std::vector<AutomationPoint>& ramp = points;
        const std::vector<float> host = renderStream(table, 32, 0, kTotal, ramp, {512}, 0);
        double worstError = 0.0;
        double worstLead = 0.0;
        std::int64_t crossing = -1;
        for (Frames f = 0; f < kTotal; ++f) {
            const double error = ideal(f) - static_cast<double>(host[f]);
            worstError = std::fmax(worstError, std::fabs(error));
            worstLead = std::fmax(worstLead, -error); // ahead of the host's ramp
            if (crossing < 0 && host[f] >= 0.5f) {
                crossing = f;
            }
        }
        const std::int64_t lag = crossing - 24000;
        std::printf("    %-17s worst distance from the host's ramp %.4f of the range, ahead of it by at most %.2e, "
                    "midpoint %lld frames (%.1f ms) late\n",
                    c.name, worstError, worstLead, static_cast<long long>(lag), static_cast<double>(lag) / 48.0);
        // On the grid: never ahead of the ramp by more than the point that lands at a tick before its
        // own frame can put it, which is nothing - a point is never early.
        CHECK(worstLead <= 1e-6);
        // Behind it by at most one host block's worth of ramp, one interval and the smoothing time.
        const double bound = (512.0 + 32.0 + static_cast<double>(c.seconds) * 48000.0) / 48000.0;
        CHECK(worstError <= bound);
        CHECK(lag >= 0);
        CHECK(static_cast<double>(lag) <= bound * 48000.0);
        // And the same lane however the host cuts the same points into blocks.
        for (const std::vector<Frames>& plan : {std::vector<Frames>{64}, std::vector<Frames>{37, 5, 128, 1, 90}}) {
            const std::vector<float> other = renderStream(table, 32, 0, kTotal, ramp, plan, 0);
            CHECK(firstDifference(host, other) == host.size());
        }
    }
}

TEST_CASE("Pipeline ramps modulation of a smoothed parameter across one interval and steps an unsmoothed one")
{
    // The review's K7: host modulation was set at the tick and added after mapping, so a +0.5
    // modulation event moved a parameter declared Exponential 20 ms by 0.5 in one frame. A smoothed
    // parameter is one that declared it must not step, so modulation of it - the host's and the
    // modulation engine's - now reaches each tick's value one interval later along a ramp: never
    // more than the change over 32 frames. Modulation is NOT run through the parameter's own
    // smoother, which is a time chosen for jumps and would lag a host LFO by that time. An
    // unsmoothed parameter's lane steps by design: the host's modulation point at its own frame
    // (since 2026-10-09; at the tick before), the modulation engine's at the tick.
    constexpr Frames kInterval = 32;
    const std::vector<Frames> plan{64};
    for (const params::Smoothing kind : {params::Smoothing::Exponential, params::Smoothing::Linear,
                                         params::Smoothing::None}) {
        const params::Table table = makeLevelTable(kind, kind == params::Smoothing::None ? 0.0f : 0.02f);
        const char* name = kind == params::Smoothing::Exponential ? "Exponential 20 ms"
                           : kind == params::Smoothing::Linear    ? "Linear 20 ms"
                                                                  : "None";
        CAPTURE(name);
        // Host modulation +0.5 at frame 40: a smoothed parameter reaches it from the tick at 64, an
        // unsmoothed one steps at 40.
        const std::vector<float> host = renderChange(table, Change::HostModulation, 0.5f, 40, -1, 512, plan);
        const auto [hostStep, hostAt] = largestStep(host, 0.25f);

        // The modulation engine adds 0.25 from tick 3 on.
        const base::NonRealtime nrt;
        ValueStore store(nrt, table);
        Pipeline pipe(store);
        REQUIRE(pipe.prepare(nrt, makeConfig(kInterval, 1024)).ok());
        std::vector<float> internal(512, 0.0f);
        for (Frames cursor = 0; cursor < 512; cursor += 64) {
            const auto modulate = [&](const Tick& tick) {
                if (tick.index >= 3) {
                    pipe.modulation().add(0, 0.25f);
                }
            };
            pipe.render(static_cast<std::int64_t>(cursor), 64, modulate);
            pipe.lane(0).render(std::span<float>(internal.data() + cursor, 64));
        }
        const auto [internalStep, internalAt] = largestStep(internal, 0.25f);
        std::printf("    %-17s host modulation +0.5: largest one-frame change %.5f at frame %zu; "
                    "internal +0.25: %.5f at frame %zu\n",
                    name, static_cast<double>(hostStep), hostAt, static_cast<double>(internalStep), internalAt);
        CHECK(std::fabs(host.back() - 0.75f) <= 1e-6f);
        CHECK(std::fabs(internal.back() - 0.5f) <= 1e-6f);
        if (kind == params::Smoothing::None) {
            CHECK(hostStep == 0.5f);
            CHECK(hostAt == 40);
            CHECK(internalStep == 0.25f);
            CHECK(internalAt == 96);
        } else {
            CHECK(hostStep <= 1.1f * 0.5f / static_cast<float>(kInterval));
            CHECK(internalStep <= 1.1f * 0.25f / static_cast<float>(kInterval));
        }
    }
}

// ---- Batches, listeners ------------------------------------------------------------------------------

TEST_CASE("ValueStore batches land in a single block")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);
    ValueStore& store = rig.store;

    store.beginBatch();
    REQUIRE(store.inBatch());
    store.set(kMix, 0.9f);
    store.set(kBypass, 1.0f);
    CHECK(store.get(kMix) == 0.9f);  // Control already sees the new values ...
    rig.runTicks(2);                 // ... but nothing reaches the audio side while the batch is open
    CHECK(rig.atTick(kMix) == 0.5f);
    CHECK(rig.atTick(kBypass) == 0.0f);

    store.beginBatch();  // batches nest by depth
    store.endBatch();
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.5f);

    store.endBatch();
    REQUIRE_FALSE(store.inBatch());
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.9f);
    CHECK(rig.atTick(kBypass) == 1.0f);

    store.endBatch();  // unbalanced: ignored, not fatal
    REQUIRE_FALSE(store.inBatch());
}

// processor::Instance cancels its batch when Model::load refuses a state (ADR-0027, amended
// 2026-09-24): what the batch wrote never reaches the audio side, and Control goes back to what the
// audio side holds, host automation that arrived meanwhile included.
TEST_CASE("ValueStore cancelBatch drops what the batch wrote and keeps what the audio side holds")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);
    ValueStore& store = rig.store;
    store.set(kMix, 0.3f);
    store.set(kPlainMod, 6.0f);
    rig.runTicks(1);
    REQUIRE(rig.atTick(kMix) == 0.3f);
    RecordingListener listener;
    store.addListener(&listener);

    store.beginBatch();
    store.set(kMix, 0.9f);
    store.set(kPlainMod, 9.0f);
    // The host automates, on the audio side, one parameter the batch wrote and one it did not.
    REQUIRE(rig.pipe.inbox().push(valuePoint(0, kPlainMod, 2.0f)));
    REQUIRE(rig.pipe.inbox().push(valuePoint(0, kNoteGain, 0.8f)));
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.3f);
    CHECK(store.get(kMix) == 0.9f);

    store.cancelBatch();
    REQUIRE_FALSE(store.inBatch());
    CHECK(store.get(kMix) == 0.3f);       // what the audio side was hearing
    CHECK(store.get(kPlainMod) == 2.0f);  // the host's value, not the batch's and not the one before it
    CHECK(store.get(kNoteGain) == 0.8f);  // never written by the batch: left where the host put it
    CHECK(listener.lastIndex == kPlainMod);
    CHECK(listener.lastValue == 2.0f);
    CHECK(listener.lastSource == params::EditSource::Preset);
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.3f);
    CHECK(rig.atTick(kPlainMod) == 2.0f);

    // The seqlock is closed again: the next edit publishes at once.
    store.set(kMix, 0.6f);
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.6f);

    store.cancelBatch();  // unbalanced: ignored, not fatal
    REQUIRE_FALSE(store.inBatch());
    store.removeListener(&listener);
}

// A listener told of a restore may set a parameter from its notification, here one the batch also
// wrote and that comes later in the table. That write is an edit like any other: cancelBatch must
// publish it, not restore over it when its own pass reaches that parameter.
TEST_CASE("ValueStore cancelBatch publishes what a listener sets from a restore notification")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);
    ValueStore& store = rig.store;
    store.set(kMix, 0.3f);
    store.set(kPlainMod, 6.0f);
    rig.runTicks(1);
    REQUIRE(rig.atTick(kPlainMod) == 6.0f);
    static_assert(kPlainMod > kMix);

    struct Follower final : params::Listener {
        ValueStore* target = nullptr;
        bool done = false;
        int toldPlainMod = 0;
        void parameterChanged(std::uint32_t param, float, params::EditSource) override
        {
            if (param == kPlainMod) {
                ++toldPlainMod;
            }
            if (param == kMix && !done) {
                done = true;
                target->set(kPlainMod, 4.0f);
            }
        }
    } follower;
    follower.target = &store;

    store.beginBatch();
    store.set(kMix, 0.9f);
    store.set(kPlainMod, 9.0f);
    store.addListener(&follower);
    store.cancelBatch();
    store.removeListener(&follower);

    REQUIRE_FALSE(store.inBatch());
    CHECK(follower.done);
    CHECK(store.get(kMix) == 0.3f);
    CHECK(store.get(kPlainMod) == 4.0f);  // the listener's edit, not the restored 6
    CHECK(follower.toldPlainMod == 0);    // not told of a restore its own edit replaced
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.3f);
    CHECK(rig.atTick(kPlainMod) == 4.0f);
}

TEST_CASE("ValueStore listeners fire once per change and never re-enter")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);
    ValueStore& store = rig.store;
    RecordingListener listener;

    store.addListener(&listener);
    store.addListener(&listener);  // duplicates are ignored
    store.set(kMix, 0.4f);
    CHECK(listener.calls == 1);
    CHECK(listener.lastIndex == kMix);
    CHECK(listener.lastValue == 0.4f);
    CHECK(listener.lastSource == params::EditSource::Control);

    store.set(kGain, -6.0f);
    CHECK(listener.calls == 2);

    listener.target = &store;
    listener.reentryIndex = kRamp;
    listener.reenter = true;
    const int before = listener.calls;
    store.set(kMix, 0.6f);
    CHECK(listener.calls == before + 1);
    CHECK(store.get(kRamp) == 0.25f);
    listener.reenter = false;

    const int beforeReset = listener.calls;
    store.resetToDefaults();
    CHECK(listener.calls == beforeReset + static_cast<int>(store.size()));
    CHECK(listener.lastSource == params::EditSource::Preset);

    store.removeListener(&listener);
    const int afterRemove = listener.calls;
    store.set(kMix, 0.1f);
    CHECK(listener.calls == afterRemove);
}

// ---- Modulation ---------------------------------------------------------------------------------------

TEST_CASE("Pipeline applies internal modulation before mapping and clears it every tick")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);
    rig.runTicks(1);
    REQUIRE(rig.atTick(kMix) == 0.5f);

    const auto plusQuarter = [&](const Tick&) { rig.pipe.modulation().add(kMix, 0.25f); };
    rig.pipe.render(rig.position, 32, plusQuarter);
    rig.position += 32;
    CHECK(rig.pipe.lane(kMix).first() == 0.75f);
    CHECK(rig.pipe.final(kMix) == 0.75f);
    CHECK(rig.pipe.changed(kMix));

    rig.runTicks(1);  // no modulation this block: the offset is gone
    CHECK(rig.atTick(kMix) == 0.5f);

    const auto clampTop = [&](const Tick&) { rig.pipe.modulation().add(kMix, 5.0f); };
    rig.pipe.render(rig.position, 32, clampTop);
    rig.position += 32;
    CHECK(rig.atTick(kMix) == 1.0f);
    const auto clampBottom = [&](const Tick&) { rig.pipe.modulation().add(kMix, -5.0f); };
    rig.pipe.render(rig.position, 32, clampBottom);
    rig.position += 32;
    CHECK(rig.atTick(kMix) == 0.0f);

    // Normalised modulation of a logarithmic parameter is a ratio, not a frequency offset. The
    // parameter is smoothed, so a tick's modulation is where its lane is at the next tick.
    const auto freqUp = [&](const Tick&) { rig.pipe.modulation().add(kFreq, 0.5f); };
    rig.pipe.render(rig.position, 32, freqUp);
    rig.position += 32;
    rig.pipe.render(rig.position, 32, freqUp);
    rig.position += 32;
    const params::Mapping& freq = table.at(kFreq).mapping;
    CHECK(std::fabs(rig.atTick(kFreq) - freq.toPlain(freq.toNormalized(1000.0f) + 0.5f)) <= 1e-2f);

    // A plain-domain parameter receives plain amounts.
    const auto plainUp = [&](const Tick&) { rig.pipe.modulation().add(kPlainMod, 3.0f); };
    rig.pipe.render(rig.position, 32, plainUp);
    rig.position += 32;
    CHECK(rig.atTick(kPlainMod) == 7.0f);
    const auto plainOver = [&](const Tick&) { rig.pipe.modulation().add(kPlainMod, 30.0f); };
    rig.pipe.render(rig.position, 32, plainOver);
    rig.position += 32;
    CHECK(rig.atTick(kPlainMod) == 10.0f);  // clamped into the range
}

TEST_CASE("Pipeline applies host modulation after mapping and keeps it until the host changes it")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);

    REQUIRE(rig.pipe.inbox().push(AutomationPoint{0, kMix, 0.2f, PointKind::Modulation, NoteScope{}}));
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.7f);
    CHECK(rig.pipe.hostModulation(kMix) == 0.2f);
    CHECK(rig.store.get(kMix) == 0.5f);  // the value itself is untouched
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.7f);  // persists without further traffic

    // Host modulation composes with internal modulation and with a value change.
    const auto plusTenth = [&](const Tick&) { rig.pipe.modulation().add(kMix, 0.1f); };
    rig.pipe.render(rig.position, 32, plusTenth);
    rig.position += 32;
    CHECK(std::fabs(rig.atTick(kMix) - 0.8f) <= 1e-6f);
    rig.store.set(kMix, 0.9f);
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 1.0f);  // 0.9 + 0.2, clamped

    REQUIRE(rig.pipe.inbox().push(AutomationPoint{0, kMix, 0.0f, PointKind::Modulation, NoteScope{}}));
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.9f);
}

TEST_CASE("Pipeline keeps per-note overrides apart from the global lane")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);
    const NoteScope seven{.noteId = 7};
    const NoteScope eight{.noteId = 8};

    REQUIRE(rig.pipe.inbox().push(AutomationPoint{0, kNoteGain, 0.9f, PointKind::Value, seven}));
    rig.runTicks(1);
    CHECK(rig.pipe.lane(kNoteGain).last() == 0.5f);  // the global value is untouched
    CHECK(rig.store.get(kNoteGain) == 0.5f);
    CHECK(rig.pipe.noteLane(kNoteGain, seven).constantValue() == 0.9f);
    CHECK(rig.pipe.noteLane(kNoteGain, eight).constantValue() == 0.5f);

    REQUIRE(rig.pipe.inbox().push(AutomationPoint{0, kNoteGain, 0.05f, PointKind::Modulation, seven}));
    rig.runTicks(1);
    CHECK(std::fabs(rig.pipe.noteLane(kNoteGain, seven).constantValue() - 0.95f) <= 1e-6f);

    rig.pipe.releaseNote(seven);
    CHECK(rig.pipe.noteLane(kNoteGain, seven).constantValue() == 0.5f);

    // A parameter without the PerNote flag treats an addressed point as global.
    REQUIRE(rig.pipe.inbox().push(AutomationPoint{0, kMix, 0.3f, PointKind::Value, seven}));
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.3f);
    CHECK(rig.store.get(kMix) == 0.3f);
}

TEST_CASE("Pipeline per-note lanes are bit-identical under every block plan")
{
    // The review's K12: noteLane returned one value for the whole block, built from the override as it
    // stood after every point of the block, and a per-note point after a block's last tick applied at
    // once instead of at the next tick - so what a voice heard depended on where the host cut the
    // stream, and per-note values stepped at block rate. The CLAP adapter advertises per-note
    // automation and modulation for every PerNote parameter. Per-note points must land on the control
    // grid like the parameter's own, and the lane a voice reads must be the same under every block
    // plan, with global points and internal modulation running at the same time.
    constexpr Frames kTotal = 2048;
    const NoteScope seven{.noteId = 7};
    const NoteScope eight{.noteId = 8}; // never addressed: it reads the parameter's own lane
    const std::vector<std::vector<Frames>> plans{{1024}, {512}, {64}, {1},  {13, 5, 128, 1, 77},
                                                 {3, 3, 3, 250}, {37}, {100}, {7, 300}};
    const ModulationFn modulate = [](const Tick& tick, params::ModulationInput& input) {
        input.add(0, 0.02f * static_cast<float>(tick.index % 5));
    };
    struct Case {
        const char* name;
        params::Table table;
        std::uint32_t param;
    };
    const Case cases[] = {
        {"unsmoothed", makeTable(), kNoteGain},
        {"Exponential 20 ms", makeLevelTable(params::Smoothing::Exponential, 0.02f,
                                             params::Automatable | params::Modulatable | params::HostModulatable | params::PerNote),
         0},
    };
    for (const Case& c : cases) {
        std::vector<AutomationPoint> points;
        for (Frames f = 5; f < kTotal; f += 61) {
            const std::uint32_t n = f / 61;
            points.push_back(AutomationPoint{f, c.param, 0.05f + 0.09f * static_cast<float>((f * 7) % 11), PointKind::Value, seven});
            if (n % 3 == 0) {
                points.push_back(AutomationPoint{f + 17, c.param, 0.1f * static_cast<float>(n % 4) - 0.15f, PointKind::Modulation, seven});
            }
            if (n % 4 == 1) {
                points.push_back(valuePoint(f + 29, c.param, 0.3f + 0.05f * static_cast<float>(n % 5)));
            }
        }
        std::stable_sort(points.begin(), points.end(),
                         [](const AutomationPoint& a, const AutomationPoint& b) { return a.frame < b.frame; });
        std::vector<std::vector<float>> references;
        for (const NoteScope& note : {seven, eight}) {
            const std::vector<float> reference =
                renderNoteStream(c.table, 32, kTotal, points, plans[0], c.param, note, c.param == 0 ? modulate : ModulationFn{});
            std::size_t differing = 0;
            std::size_t first = reference.size();
            for (std::size_t p = 1; p < plans.size(); ++p) {
                const std::vector<float> other =
                    renderNoteStream(c.table, 32, kTotal, points, plans[p], c.param, note, c.param == 0 ? modulate : ModulationFn{});
                const std::size_t at = firstDifference(reference, other);
                differing += at == reference.size() ? 0u : 1u;
                first = at < first ? at : first;
            }
            std::printf("    %-17s note %d: %zu of %zu block plans differ from 1024-frame blocks", c.name, note.noteId,
                        differing, plans.size() - 1);
            if (differing > 0) {
                std::printf(", the first at frame %zu", first);
            }
            std::printf("\n");
            CHECK(differing == 0);
            references.push_back(reference);
        }
        // The premise: the overrides reach the addressed note's lane - which an implementation that
        // ignored them would pass the comparison above with. Note 7 must leave the parameter's lane at
        // the first tick after its first points (frames 5 and 22, so the tick at 32): at that tick
        // when nothing smooths it, one frame later when its lane ramps from where it was.
        const std::size_t apart = firstDifference(references[0], references[1]);
        std::printf("    %-17s note 7 leaves the parameter's lane at frame %zu\n", c.name, apart);
        CHECK(apart == (c.param == 0 ? std::size_t{33} : std::size_t{32}));
    }
}

// ---- prepare / reset -------------------------------------------------------------------------------------

TEST_CASE("Pipeline prepare and reset leave every final value at its target")
{
    const params::Table table = makeTable();
    const base::NonRealtime nrt;
    ValueStore store(nrt, table);
    Pipeline pipe(store);
    store.set(kGain, -20.0f);
    store.set(kFreq, 5000.0f);
    REQUIRE(pipe.prepare(nrt, makeConfig(64)).ok());
    for (std::uint32_t i = 0; i < pipe.size(); ++i) {
        CHECK(pipe.value(i) == store.get(i));
        CHECK(pipe.final(i) == store.get(i));
        CHECK(pipe.changed(i));
    }

    store.set(kGain, 9.0f);
    pipe.reset();
    CHECK(pipe.value(kGain) == 9.0f);
    CHECK(pipe.final(kGain) == 9.0f);
    CHECK(pipe.activeCount() == 0);

    PipelineConfig bad = makeConfig(32);
    bad.controlInterval = 0;
    const base::Status status = pipe.prepare(nrt, bad);
    CHECK_FALSE(status.ok());
    CHECK(status.error().is(base::BaseError::InvalidArgument));
    CHECK(pipe.config().controlInterval == 64);  // a rejected config changes nothing
}

TEST_CASE("Pipeline first block is correct from an unaligned start position")
{
    const params::Table table = makeTable();
    const base::NonRealtime nrt;
    ValueStore store(nrt, table);
    Pipeline pipe(store);
    store.set(kMix, 0.8f);
    REQUIRE(pipe.prepare(nrt, makeConfig(32)).ok());

    pipe.render(37, 20);  // no tick in [37, 57), yet the value is already right
    CHECK(pipe.lane(kMix).isConstant());
    CHECK(pipe.lane(kMix).first() == 0.8f);
    CHECK(pipe.final(kMix) == 0.8f);
}

// ---- Snapshots and host feedback ---------------------------------------------------------------------

TEST_CASE("Pipeline publishes snapshots and the store reports host changes to listeners")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);
    RecordingListener listener;
    rig.store.addListener(&listener);

    rig.store.set(kMix, 0.3f);
    REQUIRE(listener.calls == 1);
    rig.runTicks(1);
    rig.pipe.publishSnapshot();
    REQUIRE(rig.store.hasNewSnapshot());
    REQUIRE(rig.store.poll());
    CHECK(listener.hostCalls == 0);  // our own edit is not a host change
    CHECK_FALSE(rig.store.hasNewSnapshot());

    const params::Snapshot& snapshot = rig.store.latestSnapshot();
    REQUIRE(snapshot.values.size() == rig.pipe.size());
    REQUIRE(snapshot.finals.size() == rig.pipe.size());
    CHECK(snapshot.values[kMix] == 0.3f);
    CHECK(snapshot.finals[kMix] == 0.3f);
    CHECK(snapshot.block == rig.pipe.blockIndex());

    REQUIRE(rig.pipe.inbox().push(valuePoint(0, kMix, 0.65f)));
    rig.runTicks(1);
    rig.pipe.publishSnapshot();
    REQUIRE(rig.store.poll());
    CHECK(listener.hostCalls == 1);
    CHECK(listener.lastIndex == kMix);
    CHECK(listener.lastValue == 0.65f);
    CHECK(listener.lastSource == params::EditSource::Host);
    CHECK(rig.store.get(kMix) == 0.65f);
    CHECK_FALSE(rig.store.poll());  // nothing new
}

// ---- Edit protocol -------------------------------------------------------------------------------------

TEST_CASE("ValueStore leaves each parameter's latest edit and gestures for the adapter, coalesced")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);
    ValueStore& store = rig.store;

    store.beginGesture(kMix);
    store.set(kMix, 0.3f);
    store.set(kMix, 0.4f, params::EditFlags{.doNotRecord = true});
    store.endGesture(kMix);
    store.set(kGain, -6.0f);
    REQUIRE(store.pendingEdits() == 2); // two parameters wait

    std::vector<params::EditEvent> events;
    const auto take = [&](const params::EditEvent& event) {
        events.push_back(event);
        return true;
    };
    CHECK(store.drainEdits(take) == 4);
    REQUIRE(events.size() == 4);
    // In table order: the gain's value, then the mix's touch around its last value.
    CHECK(events[0].kind == params::EditEvent::Kind::Value);
    CHECK(events[0].param == kGain);
    CHECK(events[0].plain == -6.0f);
    CHECK(events[1].kind == params::EditEvent::Kind::GestureBegin);
    CHECK(events[1].param == kMix);
    CHECK(events[2].kind == params::EditEvent::Kind::Value);
    CHECK(events[2].plain == 0.4f);
    CHECK(events[2].generation == 2);
    CHECK(events[2].doNotRecord);
    CHECK(events[3].kind == params::EditEvent::Kind::GestureEnd);
    CHECK(store.generation(kMix) == 2);
    CHECK(store.pendingEdits() == 0);

    store.resetToDefaults();  // preset loads do not go to the host this way
    CHECK(store.pendingEdits() == 0);
    CHECK(store.drainEdits(take) == 0);
    CHECK(store.refusedEdits() == 0);
}

TEST_CASE("Pipeline ignores host values during a gesture")
{
    // The count-based echo rule this case also covered (Pipeline::expectEcho) was never called by an
    // adapter and does nothing since 2026-09-30 (deprecated, below); the VST3 adapter recognises its
    // host's echoes by value (formats/vst3, vst3_a_host_echo_of_an_edit_never_reverts_a_newer_one).
    const params::Table table = makeTable();
    Rig rig(table, 32);
    ValueStore& store = rig.store;

    store.beginGesture(kMix);
    REQUIRE(store.gestureActive(kMix));
    REQUIRE(rig.pipe.inbox().push(valuePoint(0, kMix, 0.9f)));
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.5f);  // Control owns the value
    CHECK(store.get(kMix) == 0.5f);

    store.endGesture(kMix);
    REQUIRE(rig.pipe.inbox().push(valuePoint(0, kMix, 0.9f)));
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.9f);
}

// ---- Text --------------------------------------------------------------------------------------------------

TEST_CASE("ValueStore forwards formatting and parsing to the spec")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);

    char text[params::kMaxFormattedLength + 1] = {};
    const std::size_t length = rig.store.format(kGain, -6.0f, text, sizeof(text));
    CHECK(length == std::strlen(text));
    CHECK(std::strcmp(text, "-6.00 dB") == 0);

    rig.store.format(kShape, 2.0f, text, sizeof(text));
    CHECK(std::strcmp(text, "Saw") == 0);

    float plain = 0.0f;
    REQUIRE(rig.store.parse(kGain, "-12.5", plain));
    CHECK(plain == -12.5f);
    REQUIRE(rig.store.parse(kShape, "Square", plain));
    CHECK(plain == 3.0f);
    CHECK_FALSE(rig.store.parse(kGain, "not a number", plain));
}

// ---- Persistence -------------------------------------------------------------------------------------------

TEST_CASE("ValueStore state round trip restores every value")
{
    const params::Table table = makeTable();
    const base::NonRealtime nrt;
    ValueStore saved(nrt, table);
    saved.setNormalized(kGain, 0.3125f);
    saved.set(kFreq, 440.0f);
    saved.set(kMix, 0.125f);
    saved.setNormalized(kShape, 0.6f);
    saved.set(kRamp, 0.875f);
    saved.set(kBypass, 1.0f);

    state::Tree tree;
    saved.saveTo(tree);
    REQUIRE(tree.size() == static_cast<std::size_t>(table.size()));
    REQUIRE(tree.has("test.gain"));
    CHECK(tree.get<double>("test.freq", 0.0) == 440.0);

    ValueStore loaded(nrt, table);
    ValueStore::LoadReport report;
    REQUIRE(loaded.loadFrom(tree, &report).ok());
    CHECK(report.applied == table.size());
    CHECK(report.missing == 0u);
    CHECK(report.clamped == 0u);
    CHECK(report.unknownKeys.empty());
    for (std::uint32_t i = 0; i < table.size(); ++i) {
        CAPTURE(i);
        CHECK(loaded.get(i) == saved.get(i));  // plain values round trip exactly
    }
    CHECK(loaded.get(kShape) == 2.0f);
    CHECK(loaded.get(kBypass) == 1.0f);
}

TEST_CASE("ValueStore load ignores unknown keys, defaults missing ones and clamps the rest")
{
    const params::Table table = makeTable();
    const base::NonRealtime nrt;
    ValueStore source(nrt, table);
    source.set(kMix, 0.25f);
    source.set(kGain, 6.0f);

    state::Tree tree;
    source.saveTo(tree);
    tree.erase("test.mix");                          // a preset written before the parameter existed
    tree.set("test.gain", 1000.0);                   // far outside the current range
    tree.set("test.removed", 3.0);                   // a parameter this build no longer has
    tree.set("test.also_removed", std::string("x"));
    tree.set("test.ramp", std::string("nonsense"));  // present but not a number

    ValueStore loaded(nrt, table);
    loaded.set(kMix, 0.9f);  // must be overwritten by the default, not left behind
    ValueStore::LoadReport report;
    REQUIRE(loaded.loadFrom(tree, &report).ok());

    CHECK(loaded.get(kGain) == 12.0f);
    CHECK(report.clamped == 1u);
    CHECK(loaded.get(kMix) == params::defaultPlainSnapped(table.at(kMix)));
    CHECK(report.missing == 1u);
    CHECK(loaded.get(kRamp) == params::defaultPlainSnapped(table.at(kRamp)));
    CHECK(report.typeMismatches == 1u);
    REQUIRE(report.unknownKeys.size() == 2u);
    CHECK(report.unknownKeys[0] == "test.removed");
    CHECK(report.unknownKeys[1] == "test.also_removed");
    CHECK(report.applied == table.size() - 2u);

    state::Tree integral;
    integral.set("test.gain", std::int64_t{-6});
    ValueStore fromInt(nrt, table);
    REQUIRE(fromInt.loadFrom(integral).ok());
    CHECK(fromInt.get(kGain) == -6.0f);
}

TEST_CASE("ValueStore load reaches the audio thread as one atomic change")
{
    const params::Table table = makeTable();
    const base::NonRealtime nrt;
    ValueStore source(nrt, table);
    source.set(kMix, 0.25f);
    source.set(kBypass, 1.0f);
    state::Tree tree;
    source.saveTo(tree);

    Rig rig(table, 32);
    rig.runTicks(1);
    REQUIRE(rig.atTick(kMix) == 0.5f);
    REQUIRE(rig.store.loadFrom(tree).ok());
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.25f);
    CHECK(rig.atTick(kBypass) == 1.0f);
}

TEST_CASE("ValueStore save and load can leave parameters alone, and the audio thread never sees them move")
{
    // What processor::Instance does for a preset with params::NotInPresets and the bypass: the mask
    // is by flag, so the bypass stands in for any flag here.
    const params::Table table = makeTable();
    const base::NonRealtime nrt;
    ValueStore source(nrt, table);
    source.set(kMix, 0.25f);
    source.set(kBypass, 0.0f);
    state::Tree tree;
    source.saveTo(tree, params::BypassParameter);
    CHECK(tree.has("test.mix"));
    CHECK_FALSE(tree.has("test.bypass"));
    tree.set("test.bypass", 0.0); // and a tree that carries it anyway must not move it either

    Rig rig(table, 32);
    rig.store.set(kBypass, 1.0f);
    rig.runTicks(1);
    REQUIRE(rig.atTick(kBypass) == 1.0f);
    ValueStore::LoadReport report;
    REQUIRE(rig.store.loadFrom(tree, &report, params::BypassParameter).ok());
    CHECK(report.kept == 1u);
    CHECK(report.missing == 0u);  // kept is not missing
    CHECK(report.applied == table.size() - 1u);
    CHECK(rig.store.get(kBypass) == 1.0f);
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.25f);
    CHECK(rig.atTick(kBypass) == 1.0f);

    rig.store.resetToDefaults(params::BypassParameter);
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == params::defaultPlainSnapped(table.at(kMix)));
    CHECK(rig.atTick(kBypass) == 1.0f);
}

TEST_CASE("ValueStore loadChanged applies only what the other tree holds differently")
{
    // What processor::History does to take a step back (docs/UNDO.md §3): `in` and `other` are the
    // step's two snapshots, and a value both hold alike was not the step's, so it stays where it is
    // now - where the host may have moved it since - and the audio thread never sees it move.
    const params::Table table = makeTable();
    const base::NonRealtime nrt;
    ValueStore snapshots(nrt, table);
    state::Tree before;
    snapshots.saveTo(before);
    snapshots.set(kMix, 0.25f); // the step changed the mix and nothing else
    state::Tree after;
    snapshots.saveTo(after);

    Rig rig(table, 32);
    rig.store.set(kMix, 0.25f);   // where the step left it
    rig.store.set(kBypass, 1.0f); // and the host bypassed since
    rig.runTicks(1);
    ValueStore::LoadReport report;
    REQUIRE(rig.store.loadChanged(before, after, &report).ok());
    CHECK(report.applied == 1u);
    CHECK(report.kept == table.size() - 1u);
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == params::defaultPlainSnapped(table.at(kMix)));
    CHECK(rig.atTick(kBypass) == 1.0f);

    // Forward again: the same one value, the other way.
    REQUIRE(rig.store.loadChanged(after, before, &report).ok());
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.25f);
    CHECK(rig.atTick(kBypass) == 1.0f);

    // A value neither tree holds is left too, not defaulted as loadFrom would; and a keep mask
    // still wins over a value the trees hold differently.
    ValueStore strip(nrt, table);
    state::Tree withoutBypass;
    strip.saveTo(withoutBypass, params::BypassParameter);
    strip.set(kMix, 0.75f);
    state::Tree otherWithout;
    strip.saveTo(otherWithout, params::BypassParameter);
    REQUIRE_FALSE(withoutBypass.has("test.bypass"));
    REQUIRE(rig.store.loadChanged(otherWithout, withoutBypass, &report).ok());
    rig.runTicks(1);
    CHECK(rig.atTick(kMix) == 0.75f);
    CHECK(rig.atTick(kBypass) == 1.0f);
    state::Tree bypassOff = after;
    bypassOff.set("test.bypass", 0.0);
    REQUIRE(rig.store.loadChanged(bypassOff, after, &report, params::BypassParameter).ok());
    rig.runTicks(1);
    CHECK(rig.atTick(kBypass) == 1.0f);
}

// ---- Load count ------------------------------------------------------------------------------------

// processor::Block::loads (A Moment In Time's ask, 2026-09-25) moves in exactly the block whose
// values first come from a load. The store counts a marked batch in the seqlock write that
// publishes its values, so the pipeline takes the count and the values in one attempt.
TEST_CASE("ValueStore counts a load in the write that publishes its values, and only a published load")
{
    const params::Table table = makeTable();
    Rig rig(table, 32);
    ValueStore& store = rig.store;
    rig.runTicks(1);
    REQUIRE(rig.pipe.loads() == 0u);

    store.markLoad(); // outside a batch there is nothing to mark
    store.set(kMix, 0.25f);
    rig.runTicks(1);
    CHECK(store.loadsPublished() == 0u);
    CHECK(rig.pipe.loads() == 0u);

    store.beginBatch();
    store.markLoad();
    store.set(kMix, 0.75f);
    store.beginBatch(); // nested, and marked again: still one load
    store.markLoad();
    store.endBatch();
    rig.runTicks(1);
    CHECK(rig.pipe.loads() == 0u); // the batch is open: neither its values nor its count
    CHECK(rig.atTick(kMix) == 0.25f);
    store.endBatch();
    CHECK(store.loadsPublished() == 1u);
    CHECK(rig.pipe.loads() == 0u); // published, not yet taken
    rig.runTicks(1);
    CHECK(rig.pipe.loads() == 1u); // taken with the values it counts
    CHECK(rig.atTick(kMix) == 0.75f);

    store.beginBatch(); // an unmarked batch is not a load
    store.set(kMix, 0.5f);
    store.endBatch();
    rig.runTicks(1);
    CHECK(store.loadsPublished() == 1u);
    CHECK(rig.pipe.loads() == 1u);
    CHECK(rig.atTick(kMix) == 0.5f);

    store.beginBatch(); // a refused load is cancelled: neither its values nor its count
    store.markLoad();
    store.set(kMix, 0.1f);
    store.cancelBatch();
    rig.runTicks(1);
    CHECK(store.loadsPublished() == 1u);
    CHECK(rig.pipe.loads() == 1u);
    CHECK(rig.atTick(kMix) == 0.5f);

    store.beginBatch(); // reset() takes the count with the values
    store.markLoad();
    store.set(kMix, 0.2f);
    store.endBatch();
    rig.pipe.reset();
    CHECK(rig.pipe.loads() == 2u);
    CHECK(rig.pipe.value(kMix) == 0.2f);
}

// A CLAP host calls reset on the audio thread, so Pipeline::reset() can run while the message thread
// publishes a load. Whatever the interleaving, the render after both have finished holds the whole
// published set - a reset that read part of it must not leave the rest behind - and a count reset()
// took is never ahead of the values it took. Each round opens a batch with a new value for every
// parameter of a full table, then releases a thread that ends it while this one resets.
TEST_CASE("Pipeline reset racing a load keeps no torn set and no count ahead of its values")
{
    constexpr std::uint32_t kCount = params::kMaxParams;
    constexpr std::uint32_t kRounds = 2000;
    std::vector<std::string> ids(kCount);
    params::Table::Builder builder;
    for (std::uint32_t i = 0; i < kCount; ++i) {
        ids[i] = "race.p" + std::to_string(i);
        builder.add(params::Spec{.id = params::Id::fromText(ids[i].c_str()),
                                 .name = ids[i].c_str(),
                                 .shortName = ids[i].c_str(),
                                 .unit = "",
                                 .mapping = params::Mapping::linear(0.0f, 100000.0f),
                                 .defaultPlain = 0.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable});
    }
    const params::Table table = builder.build();
    REQUIRE(table.size() == kCount);
    Rig rig(table, 32);
    ValueStore& store = rig.store;

    std::atomic<std::uint32_t> released{0};
    std::atomic<std::uint32_t> published{0};
    std::thread control([&] {
        for (std::uint32_t round = 1; round <= kRounds; ++round) {
            while (released.load(std::memory_order_acquire) != round) {
            }
            store.endBatch();
            published.store(round, std::memory_order_release);
        }
    });

    std::uint32_t tornAtReset = 0; // rounds whose reset read part old, part new: the race happened
    std::uint32_t countAhead = 0;
    std::uint32_t tornAfterRender = 0;
    std::uint32_t countBehind = 0;
    for (std::uint32_t round = 1; round <= kRounds; ++round) {
        const auto value = static_cast<float>(round);
        store.beginBatch();
        store.markLoad();
        for (std::uint32_t i = 0; i < kCount; ++i) {
            store.set(i, value);
        }
        released.store(round, std::memory_order_release);
        rig.pipe.reset();
        std::uint32_t fresh = 0;
        for (std::uint32_t i = 0; i < kCount; ++i) {
            fresh += rig.pipe.value(i) == value ? 1u : 0u;
        }
        tornAtReset += fresh != 0 && fresh != kCount ? 1u : 0u;
        countAhead += rig.pipe.loads() == round && fresh != kCount ? 1u : 0u;
        while (published.load(std::memory_order_acquire) != round) {
        }
        rig.runTicks(1);
        std::uint32_t held = 0;
        for (std::uint32_t i = 0; i < kCount; ++i) {
            held += rig.atTick(i) == value ? 1u : 0u;
        }
        tornAfterRender += held != kCount ? 1u : 0u;
        countBehind += rig.pipe.loads() != round ? 1u : 0u;
    }
    control.join();
    std::printf("reset raced a load: %u of %u rounds read a torn set; afterwards %u torn, %u counts ahead, %u behind\n",
                tornAtReset, kRounds, tornAfterRender, countAhead, countBehind);
    CHECK(tornAfterRender == 0u);
    CHECK(countAhead == 0u);
    CHECK(countBehind == 0u);
}

// ---- Deprecated forms (docs/SDK.md §5) ---------------------------------------------------------------
// The edit queue's popEdit, droppedEdits and capacity, and the pipeline's count-based echo rule, were
// replaced on 2026-09-30 and stay for one release, going at 0.2. These cases are their only callers in
// Keel's own build, where calling them is otherwise an error.
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif

namespace {

/// A hundred plain parameters, ids kept alive by `ids`.
[[nodiscard]] params::Table makeHundredTable(std::vector<std::string>& ids)
{
    ids.resize(100);
    params::Table::Builder builder;
    for (std::uint32_t i = 0; i < 100; ++i) {
        ids[i] = "deprecated.p" + std::to_string(i);
        builder.add(params::Spec{.id = params::Id::fromText(ids[i].c_str()),
                                 .name = ids[i].c_str(),
                                 .shortName = ids[i].c_str(),
                                 .unit = "",
                                 .mapping = params::Mapping::linear(0.0f, 1000.0f),
                                 .defaultPlain = 0.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable});
    }
    return builder.build();
}

/// The same edits on any store: every parameter set three times, every third one inside a gesture,
/// the last of those left open.
void editHundred(ValueStore& store)
{
    for (std::uint32_t i = 0; i < 100; ++i) {
        const bool touched = i % 3 == 0;
        if (touched) {
            store.beginGesture(i);
        }
        for (std::uint32_t k = 1; k <= 3; ++k) {
            store.set(i, static_cast<float>(i * 10 + k));
        }
        if (touched && i != 99) {
            store.endGesture(i);
        }
    }
}

[[nodiscard]] bool sameEvent(const params::EditEvent& a, const params::EditEvent& b)
{
    return a.kind == b.kind && a.param == b.param && a.plain == b.plain && a.generation == b.generation &&
           a.doNotRecord == b.doNotRecord;
}

} // namespace

TEST_CASE("ValueStore's deprecated popEdit, droppedEdits and queue capacity behave as drainEdits")
{
    std::vector<std::string> ids;
    const params::Table table = makeHundredTable(ids);
    REQUIRE(table.size() == 100);
    const base::NonRealtime nrt;
    ValueStore current(nrt, table);
    ValueStore deprecated(nrt, table, 256); // the capacity is ignored: nothing queues
    editHundred(current);
    editHundred(deprecated);

    std::vector<params::EditEvent> drained;
    static_cast<void>(current.drainEdits([&](const params::EditEvent& event) {
        drained.push_back(event);
        return true;
    }));
    std::vector<params::EditEvent> popped;
    params::EditEvent event{};
    while (deprecated.popEdit(event)) {
        popped.push_back(event);
    }
    // 100 values, 34 Begins and 33 Ends: the last of each parameter's three values, and 99's End waits.
    CHECK(drained.size() == 167);
    REQUIRE(popped.size() == drained.size());
    std::size_t differing = 0;
    for (std::size_t i = 0; i < popped.size(); ++i) {
        differing += sameEvent(popped[i], drained[i]) ? 0u : 1u;
    }
    CHECK(differing == 0);
    CHECK(deprecated.droppedEdits() == 0);
    CHECK(deprecated.pendingEdits() == 0);
    CHECK(deprecated.refusedEdits() == 0);

    // Begun by popEdit and finished by drainEdits: what popEdit had begun goes first, and a sink that
    // refuses it leaves it waiting. Nothing is lost either way.
    deprecated.endGesture(99);
    deprecated.set(5, 1.0f);
    deprecated.beginGesture(7);
    deprecated.set(7, 2.0f);
    deprecated.endGesture(7);
    REQUIRE(deprecated.popEdit(event));
    CHECK(event.param == 5);
    CHECK(event.kind == params::EditEvent::Kind::Value);
    CHECK(event.plain == 1.0f);
    REQUIRE(deprecated.popEdit(event));
    CHECK(event.param == 7);
    CHECK(event.kind == params::EditEvent::Kind::GestureBegin);
    CHECK(deprecated.pendingEdits() == 2); // the rest of 7, and 99
    CHECK(deprecated.drainEdits([](const params::EditEvent&) { return false; }) == 0);
    CHECK(deprecated.refusedEdits() == 1);
    CHECK(deprecated.pendingEdits() == 2);
    std::vector<params::EditEvent> rest;
    CHECK(deprecated.drainEdits([&](const params::EditEvent& taken) {
        rest.push_back(taken);
        return true;
    }) == 3);
    REQUIRE(rest.size() == 3);
    CHECK(rest[0].param == 7);
    CHECK(rest[0].kind == params::EditEvent::Kind::Value);
    CHECK(rest[0].plain == 2.0f);
    CHECK(rest[1].param == 7);
    CHECK(rest[1].kind == params::EditEvent::Kind::GestureEnd);
    CHECK(rest[2].param == 99);
    CHECK(rest[2].kind == params::EditEvent::Kind::GestureEnd);
    CHECK(deprecated.pendingEdits() == 0);
    CHECK_FALSE(deprecated.popEdit(event));
}

TEST_CASE("Pipeline's deprecated echo rule does nothing and its timeout is ignored")
{
    const params::Table table = makeTable();
    const base::NonRealtime nrt;
    ValueStore store(nrt, table);
    Pipeline pipe(store);
    PipelineConfig config = makeConfig(32, 512);
    config.echoTimeoutBlocks = 3;
    REQUIRE(pipe.prepare(nrt, config).ok());

    store.set(kMix, 0.3f);
    pipe.expectEcho(kMix, store.generation(kMix));
    CHECK_FALSE(pipe.echoPending(kMix));
    pipe.render(0, 32);
    CHECK(pipe.lane(kMix).first() == 0.3f);
    // The next host value is applied: nothing waits for an echo here any more.
    REQUIRE(pipe.inbox().push(valuePoint(0, kMix, 0.7f)));
    pipe.render(32, 32);
    CHECK(pipe.lane(kMix).first() == 0.7f);
    CHECK_FALSE(pipe.echoPending(kMix));
}

#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
