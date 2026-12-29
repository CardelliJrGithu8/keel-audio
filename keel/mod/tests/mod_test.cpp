// The modulation engine: matrix edits and validation, the shaping math, global sources through
// the parameter pipeline (block-partition independence included), per-voice sources and sums,
// controllers and random sources (the stamped-controller queue under dense bursts and overfill
// included), multi-segment envelopes, the envelope follower, math sources, plan swaps,
// persistence, the feed snapshot and realtime safety.

#include <keel/mod/matrix.hpp>
#include <keel/mod/runtime.hpp>
#include <keel/simd/dispatch.hpp>
#include <keel/mod/surface.hpp>
#include <keel/params/pipeline.hpp>
#include <keel/params/table.hpp>
#include <keel/params/value_store.hpp>
#include <keel/state/tree.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <span>
#include <utility>
#include <vector>

using namespace keel;
using namespace keel::mod;

namespace {

constexpr float kPi = 3.14159265358979f;

const params::Table& table() {
    static const params::Table kTable = [] {
        params::Table::Builder builder;
        builder.group("Test");
        builder.add(params::Spec{.id = params::Id::of("mod.a"),
                                 .name = "A",
                                 .shortName = "A",
                                 .unit = "",
                                 .mapping = params::Mapping::linear(0.0f, 1.0f),
                                 .defaultPlain = 0.5f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable | params::Modulatable});
        builder.add(params::Spec{.id = params::Id::of("mod.b"),
                                 .name = "B",
                                 .shortName = "B",
                                 .unit = "",
                                 .mapping = params::Mapping::linear(0.0f, 1.0f),
                                 .defaultPlain = 0.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable | params::Modulatable});
        builder.add(params::Spec{.id = params::Id::of("mod.fixed"),
                                 .name = "Fixed",
                                 .shortName = "Fix",
                                 .unit = "",
                                 .mapping = params::Mapping::linear(0.0f, 1.0f),
                                 .defaultPlain = 0.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable});
        builder.add(params::Spec{.id = params::Id::of("mod.hz"),
                                 .name = "Hz",
                                 .shortName = "Hz",
                                 .unit = "Hz",
                                 .mapping = params::Mapping::linear(100.0f, 1100.0f),
                                 .defaultPlain = 600.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f},
                                 .flags = params::Automatable | params::Modulatable | params::ModulatePlain});
        return builder.build();
    }();
    return kTable;
}

/// A pipeline over the test table plus a runtime, ticking through the pipeline's callback.
struct Rig {
    const base::NonRealtime nrt;
    params::ValueStore store;
    params::Pipeline pipeline;
    Runtime runtime;
    std::vector<VoiceSlot> voices;

    explicit Rig(std::uint32_t maxVoices = 4, std::uint64_t seed = 7, base::Frames maxFrames = 512)
        : store(nrt, table()), pipeline(store), runtime(nrt, RuntimeConfig{48000.0, 32, maxVoices, table().size(), seed}), voices(maxVoices) {
        params::PipelineConfig config;
        config.sampleRate = 48000.0;
        config.maxFrames = maxFrames;
        config.controlInterval = 32;
        prepared = pipeline.prepare(nrt, config).ok(); // never inside an assertion: Release compiles those out
    }
    bool prepared = false;

    void publish(const Matrix& matrix) {
        auto plan = matrix.compile(nrt, table(), PlanConfig{48000.0, 32});
        compiled = plan.ok();
        if (compiled) {
            static_cast<void>(runtime.publish(std::move(plan.value())));
        }
    }

    /// Renders one block, ticking the runtime; `onTick` (optional) runs after each tick.
    template <class Fn>
    void block(std::int64_t start, base::Frames frames, Fn&& onTick) {
        blockAround(start, frames, [](const params::Tick&) noexcept {}, std::forward<Fn>(onTick));
    }
    /// As block(), with `beforeTick` run before each tick: where a product sets what the tick reads
    /// (setMacro, the live LFO settings) from the tick's parameter values.
    template <class Before, class After>
    void blockAround(std::int64_t start, base::Frames frames, Before&& beforeTick, After&& onTick) {
        KEEL_EXPECT(prepared);
        runtime.beginBlock();
        if (feedSource < Matrix::kMaxSources) {
            runtime.feedFollower(feedSource, feed);
        }
        pipeline.render(start, frames, params::Pipeline::TickCallback([&](const params::Tick& tick) noexcept {
            beforeTick(tick);
            runtime.tick(tick, pipeline.modulation(), voices);
            onTick(tick);
        }));
        runtime.endBlock();
    }
    void block(std::int64_t start, base::Frames frames) {
        block(start, frames, [](const params::Tick&) noexcept {});
    }
    bool compiled = false;
    std::uint32_t feedSource = Matrix::kMaxSources; ///< a Follower source fed `feed` each block
    std::span<const float> feed;
};

} // namespace

KEEL_TEST(mod_matrix_edits_validate_and_compile) {
    const base::NonRealtime nrt;
    Matrix matrix;
    auto lfo = matrix.addSource(SourceSpec::lfo("LFO", LfoShape::Sine, 2.0f));
    auto env = matrix.addSource(SourceSpec::envelope("Env", 0.01f, 0.1f, 0.5f, 0.2f));
    auto macro = matrix.addSource(SourceSpec::macroSource("Macro", 1));
    KEEL_REQUIRE(lfo.ok() && env.ok() && macro.ok());
    KEEL_CHECK_EQ(lfo.value(), 0u);
    KEEL_CHECK_EQ(env.value(), 1u);
    KEEL_CHECK_EQ(matrix.sources().size(), std::size_t{3});
    KEEL_CHECK(!matrix.addSource(SourceSpec::macroSource("Bad", 8)).ok());
    KEEL_CHECK(!matrix.addSource(SourceSpec::controllerSource("Bad", 130)).ok());
    SourceSpec note = SourceSpec::note("Vel", NoteValue::Velocity);
    note.scope = Scope::Global; // note values are per voice whatever the request
    auto noteIndex = matrix.addSource(note);
    KEEL_REQUIRE(noteIndex.ok());
    KEEL_CHECK(matrix.sources()[noteIndex.value()].scope == Scope::PerVoice);

    KEEL_REQUIRE(matrix.addConnection(Connection{lfo.value(), 0, 0.5f, Polarity::Bipolar, Curve::Linear, 0.0f, true}).ok());
    KEEL_REQUIRE(matrix.addConnection(Connection{env.value(), 0, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    KEEL_REQUIRE(matrix.addConnection(Connection{macro.value(), 1, 0.25f, Polarity::Unipolar, Curve::Squared, 5.0f, true}).ok());
    KEEL_CHECK(!matrix.addConnection(Connection{9, 0, 0.5f}).ok());
    KEEL_CHECK(!matrix.addConnection(Connection{lfo.value(), 0, 2.0f}).ok());
    KEEL_CHECK_EQ(matrix.connections().size(), std::size_t{3});

    auto plan = matrix.compile(nrt, table(), PlanConfig{48000.0, 32});
    KEEL_REQUIRE(plan.ok());
    KEEL_CHECK_EQ(plan.value()->sources().size(), std::size_t{4});
    KEEL_REQUIRE_EQ(plan.value()->globalDestinations().size(), std::size_t{2}); // a (lfo), b (macro)
    KEEL_REQUIRE_EQ(plan.value()->voiceDestinations().size(), std::size_t{1});  // a (env)
    KEEL_CHECK_EQ(plan.value()->globalDestinations()[0].param, 0u);
    KEEL_CHECK_EQ(plan.value()->globalDestinations()[0].termCount, 1u);
    KEEL_CHECK_EQ(plan.value()->globalDestinations()[1].param, 1u);
    KEEL_CHECK(plan.value()->terms()[plan.value()->globalDestinations()[1].firstTerm].smoothCoefficient > 0.0f);
    KEEL_CHECK_EQ(plan.value()->voiceDestinationOf(0), 0u);
    KEEL_CHECK_EQ(plan.value()->voiceDestinationOf(1), Plan::kNone);

    // A connection to a parameter that is not Modulatable is refused at compile time.
    KEEL_REQUIRE(matrix.addConnection(Connection{lfo.value(), 2, 0.5f}).ok());
    KEEL_CHECK(!matrix.compile(nrt, table(), PlanConfig{48000.0, 32}).ok());
    KEEL_CHECK(matrix.removeConnection(3));
    KEEL_CHECK(!matrix.removeConnection(3));
    // Removing a source drops its connections and shifts the later indices.
    KEEL_CHECK(matrix.removeSource(lfo.value()));
    KEEL_CHECK_EQ(matrix.sources().size(), std::size_t{3});
    KEEL_REQUIRE_EQ(matrix.connections().size(), std::size_t{2});
    KEEL_CHECK_EQ(matrix.connections()[0].source, 0u); // the envelope moved down
    KEEL_CHECK_EQ(matrix.connections()[1].source, 1u); // the macro
    KEEL_CHECK(!matrix.compile(nrt, table(), PlanConfig{0.0, 32}).ok());
}

KEEL_TEST(mod_shape_applies_polarity_curve_and_depth) {
    KEEL_CHECK_NEAR(shape(1.0f, true, Polarity::Unipolar, Curve::Linear, 1.0f), 1.0f, 1e-6f);
    KEEL_CHECK_NEAR(shape(-1.0f, true, Polarity::Unipolar, Curve::Linear, 1.0f), 0.0f, 1e-6f);
    KEEL_CHECK_NEAR(shape(0.0f, true, Polarity::Unipolar, Curve::Linear, 0.5f), 0.25f, 1e-6f);
    KEEL_CHECK_NEAR(shape(0.0f, false, Polarity::Bipolar, Curve::Linear, 1.0f), -1.0f, 1e-6f);
    KEEL_CHECK_NEAR(shape(0.75f, false, Polarity::Bipolar, Curve::Linear, 1.0f), 0.5f, 1e-6f);
    KEEL_CHECK_NEAR(shape(0.5f, false, Polarity::Unipolar, Curve::Squared, 1.0f), 0.25f, 1e-6f);
    KEEL_CHECK_NEAR(shape(-0.5f, true, Polarity::Bipolar, Curve::Squared, 1.0f), -0.25f, 1e-6f);
    KEEL_CHECK_NEAR(shape(-0.5f, true, Polarity::Bipolar, Curve::Cubed, 2.0f), -0.25f, 1e-6f);
    KEEL_CHECK(isBipolar(SourceKind::Lfo));
    KEEL_CHECK_FALSE(isBipolar(SourceKind::Envelope));
    KEEL_CHECK(isBipolar(SourceKind::NoteValue, NoteValue::Tuning));
    KEEL_CHECK_FALSE(isBipolar(SourceKind::NoteValue, NoteValue::Velocity));
}

KEEL_TEST(mod_global_lfo_and_macro_reach_the_lanes) {
    Rig rig;
    Matrix matrix;
    const std::uint32_t lfo = matrix.addSource(SourceSpec::lfo("LFO", LfoShape::Sine, 1.0f)).value();
    const std::uint32_t macro = matrix.addSource(SourceSpec::macroSource("Macro", 0)).value();
    KEEL_REQUIRE(matrix.addConnection(Connection{lfo, 0, 0.5f, Polarity::Bipolar, Curve::Linear, 0.0f, true}).ok());
    KEEL_REQUIRE(matrix.addConnection(Connection{macro, 1, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    rig.publish(matrix);
    rig.runtime.setMacro(0, 0.75f);
    KEEL_CHECK_NEAR(rig.runtime.macro(0), 0.75f, 1e-6f);
    rig.block(0, 256);
    KEEL_CHECK_EQ(rig.runtime.adoptions(), std::uint64_t{1});
    KEEL_CHECK_EQ(rig.runtime.ticks(), std::uint64_t{8});
    // The LFO is a function of the absolute position: tick t sits at frame 32 t.
    const params::Lane a = rig.pipeline.lane(0);
    for (std::uint32_t t = 0; t < 8; ++t) {
        const float expected = 0.5f + 0.5f * std::sin(2.0f * kPi * static_cast<float>(32 * t) / 48000.0f);
        KEEL_CHECK_NEAR(a.at(32 * t), expected, 2e-4f);
        KEEL_CHECK_NEAR(a.at(32 * t + 31), expected, 2e-4f); // held per interval
    }
    KEEL_CHECK_NEAR(rig.pipeline.lane(1).at(100), 0.75f, 1e-5f);
    KEEL_CHECK_NEAR(rig.runtime.sourceValue(macro), 0.75f, 1e-6f);
    KEEL_CHECK_NEAR(rig.pipeline.lane(2).at(10), 0.0f, 1e-6f); // untouched

    // At a later steady-time position the phase follows the position, not the block count.
    rig.block(48000, 32);
    KEEL_CHECK_NEAR(rig.pipeline.lane(0).at(0), 0.5f, 2e-4f); // one full cycle
    rig.block(12000, 32);
    KEEL_CHECK_NEAR(rig.pipeline.lane(0).at(0), 1.0f, 2e-4f); // a quarter cycle
}

KEEL_TEST(mod_global_values_do_not_depend_on_the_block_plan) {
    std::vector<float> whole;
    std::vector<float> pieces;
    for (int variant = 0; variant < 2; ++variant) {
        Rig rig(4, 11);
        Matrix matrix;
        const std::uint32_t lfo = matrix.addSource(SourceSpec::lfo("LFO", LfoShape::Triangle, 3.3f)).value();
        const std::uint32_t hold = matrix.addSource(SourceSpec::random("Hold", 200.0f, 5)).value();
        const std::uint32_t env = matrix.addSource(SourceSpec::envelope("Env", 0.002f, 0.01f, 0.4f, 0.01f, Scope::Global)).value();
        KEEL_REQUIRE(matrix.addConnection(Connection{lfo, 0, 0.3f, Polarity::Bipolar, Curve::Cubed, 0.0f, true}).ok());
        KEEL_REQUIRE(matrix.addConnection(Connection{hold, 0, 0.2f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
        KEEL_REQUIRE(matrix.addConnection(Connection{env, 1, 1.0f, Polarity::Unipolar, Curve::Linear, 2.0f, true}).ok());
        SourceSpec msegSpec = SourceSpec::mseg("Mseg", {{0.0f, 0.0f}, {0.003f, 1.0f}, {0.006f, 0.3f}, {0.02f, 0.0f}}, Scope::Global);
        msegSpec.sustainPoint = 2;
        const std::uint32_t mseg = matrix.addSource(msegSpec).value();
        const std::uint32_t product = matrix.addSource(SourceSpec::math("Product", MathOp::Multiply, lfo, mseg)).value();
        KEEL_REQUIRE(matrix.addConnection(Connection{mseg, 1, 0.5f, Polarity::Unipolar, Curve::Squared, 0.0f, true}).ok());
        KEEL_REQUIRE(matrix.addConnection(Connection{product, 0, 0.4f, Polarity::Bipolar, Curve::Linear, 0.0f, true}).ok());
        rig.publish(matrix);
        std::vector<float>& record = variant == 0 ? whole : pieces;
        VoiceSlot slot;
        slot.active = true;
        slot.gate = true;
        slot.sequence = 1;
        rig.voices[0] = slot;
        rig.runtime.beginBlock(); // adopt so that the note on gates the envelope
        rig.runtime.noteOn(0, slot);
        rig.runtime.endBlock();
        auto capture = [&](const params::Tick&) noexcept {
            record.push_back(rig.pipeline.modulation().value(0));
            record.push_back(rig.pipeline.modulation().value(1));
        };
        if (variant == 0) {
            rig.block(0, 512, capture);
        } else {
            rig.block(0, 100, capture);
            rig.block(100, 28, capture);
            rig.block(128, 1, capture);
            rig.block(129, 383, capture);
        }
    }
    KEEL_REQUIRE_EQ(whole.size(), pieces.size());
    KEEL_CHECK_EQ(whole.size(), std::size_t{32}); // 16 ticks × 2 parameters
    for (std::size_t i = 0; i < whole.size(); ++i) {
        KEEL_CHECK_EQ(whole[i], pieces[i]); // bit-identical
    }
    bool moved = false;
    for (std::size_t i = 2; i < whole.size(); i += 2) {
        moved = moved || whole[i] != whole[0];
    }
    KEEL_CHECK(moved);
}

namespace {

constexpr std::int64_t kLateStart = std::int64_t{600} * 48000; ///< ten minutes of steady time, where position × rate is large

/// The phase in turns a saw LFO's value shows (value = 2 phase - 1).
double sawPhase(float value) { return (static_cast<double>(value) + 1.0) * 0.5; }

/// The change of phase from one tick to the next, wrapped into [-0.5, 0.5).
double phaseStep(double from, double to) {
    const double d = to - from;
    return d - std::floor(d + 0.5);
}

/// The value the closed form gives a saw LFO at `cycles` unwrapped cycles, computed the way the
/// runtime computes it (docs/MODULATION.md §2).
float closedSaw(double cycles, float phase) {
    const double turns = cycles + static_cast<double>(phase);
    return 2.0f * static_cast<float>(turns - std::floor(turns)) - 1.0f;
}

/// A global saw LFO, a per-voice one that follows the global phase and a per-voice one that
/// restarts at note on, all in hertz at `rate`.
struct SawMatrix {
    Matrix matrix;
    std::uint32_t global = 0;
    std::uint32_t follow = 0;
    std::uint32_t retrigger = 0;
    bool ok = true;

    explicit SawMatrix(float rate) {
        global = matrix.addSource(SourceSpec::lfo("Saw", LfoShape::Saw, rate)).value();
        follow = matrix.addSource(SourceSpec::lfo("Follow", LfoShape::Saw, rate, Scope::PerVoice)).value();
        retrigger = matrix.addSource(SourceSpec::lfo("Retrigger", LfoShape::Saw, rate, Scope::PerVoice)).value();
        ok = matrix.source(follow) != nullptr;
        if (ok) {
            matrix.source(follow)->retrigger = false;
        }
        const bool connected = matrix.addConnection(Connection{global, 0, 0.5f, Polarity::Bipolar, Curve::Linear, 0.0f, true}).ok();
        ok = ok && connected;
    }
    void setRate(float rate) {
        for (const std::uint32_t s : {global, follow, retrigger}) {
            matrix.source(s)->rateHz = rate;
        }
    }
};

/// A sounding voice slot that started at `startTick`.
VoiceSlot soundingSlot(std::int64_t startTick, std::uint64_t sequence) {
    VoiceSlot slot;
    slot.active = true;
    slot.gate = true;
    slot.sequence = sequence;
    slot.startTick = startTick;
    return slot;
}

} // namespace

KEEL_TEST(mod_lfo_phase_is_continuous_when_its_rate_changes) {
    // A rate in hertz republished at ten minutes of steady time, as a product's rate knob does at
    // the end of its gesture. The closed form position × rate jumped the phase by elapsed × the
    // change there (-0.1928 cycles for 1.0 -> 1.013 Hz against a normal step of 0.00067); the
    // anchor moves at the tick of the change, so every step stays one tick at a rate between the
    // two.
    SawMatrix m(1.0f);
    KEEL_REQUIRE(m.ok);
    Rig rig(4, 7);
    rig.publish(m.matrix);
    KEEL_REQUIRE(rig.compiled);
    const std::int64_t startTick = kLateStart / 32 - 100; // voice 0's note began 100 ticks earlier
    rig.voices[0] = soundingSlot(startTick, 1);
    rig.runtime.beginBlock();
    rig.runtime.noteOn(0, rig.voices[0]);
    rig.runtime.endBlock();

    constexpr float kNewRate = 1.013f;
    constexpr std::int64_t kChange = kLateStart + 24064; // a block start, on the tick grid
    constexpr std::int64_t kVoiceOne = kChange + 4096;  // voice 1 sounds from here, after the change
    std::vector<float> global;
    std::vector<float> retriggered;
    std::size_t followMismatches = 0;
    std::size_t followCompared = 0;
    for (std::int64_t at = kLateStart; at < kLateStart + 48128; at += 512) {
        if (at == kChange) {
            m.setRate(kNewRate);
            rig.publish(m.matrix);
        }
        if (at == kVoiceOne) {
            rig.voices[1] = soundingSlot(at / 32, 2);
            rig.runtime.noteOn(1, rig.voices[1]);
        }
        rig.block(at, 512, [&](const params::Tick& tick) noexcept {
            const float value = rig.runtime.sourceValue(m.global);
            global.push_back(value);
            retriggered.push_back(rig.runtime.voiceSource(m.retrigger, 0));
            // The per-voice LFO without retrigger shares the global phase, bit for bit, on a voice
            // that sounded through the change and on one that started after it.
            ++followCompared;
            followMismatches += rig.runtime.voiceSource(m.follow, 0) != value ? 1u : 0u;
            if (tick.position >= kVoiceOne) {
                ++followCompared;
                followMismatches += rig.runtime.voiceSource(m.follow, 1) != value ? 1u : 0u;
            }
        });
        static_cast<void>(rig.runtime.reclaim());
    }
    KEEL_REQUIRE_EQ(global.size(), std::size_t{1504});
    const double normalOld = 1.0 * 32.0 / 48000.0;
    const double normalNew = static_cast<double>(kNewRate) * 32.0 / 48000.0;
    double worstGlobal = normalOld;
    double worstRetrigger = normalOld;
    std::size_t outside = 0;
    for (std::size_t i = 1; i < global.size(); ++i) {
        const double stepGlobal = phaseStep(sawPhase(global[i - 1]), sawPhase(global[i]));
        const double stepRetrigger = phaseStep(sawPhase(retriggered[i - 1]), sawPhase(retriggered[i]));
        for (const double step : {stepGlobal, stepRetrigger}) {
            outside += step < 0.5 * normalOld || step > 1.5 * normalNew ? 1u : 0u;
        }
        worstGlobal = std::fabs(stepGlobal - normalOld) > std::fabs(worstGlobal - normalOld) ? stepGlobal : worstGlobal;
        worstRetrigger = std::fabs(stepRetrigger - normalOld) > std::fabs(worstRetrigger - normalOld) ? stepRetrigger : worstRetrigger;
    }
    std::printf("    rate 1.0 -> 1.013 Hz at 600 s: most distant step %.6f (global), %.6f (retriggered voice), normal %.6f..%.6f; "
                "%zu steps outside [0.5, 1.5] x normal; follower mismatches %zu of %zu\n",
                worstGlobal, worstRetrigger, normalOld, normalNew, outside, followMismatches, followCompared);
    KEEL_CHECK_EQ(outside, std::size_t{0});
    KEEL_CHECK_EQ(followMismatches, std::size_t{0});
    // The phase is where a continuous one would be: the old rate up to the change, the new after.
    const std::int64_t lastPosition = kLateStart + 48128 - 32;
    const double expected = 1.0 * static_cast<double>(kChange) / 48000.0 +
                            static_cast<double>(kNewRate) * static_cast<double>(lastPosition - kChange) / 48000.0;
    KEEL_CHECK_NEAR(phaseStep(expected - std::floor(expected), sawPhase(global.back())), 0.0, 1e-6);

    // reset() clears the anchor: the runtime reads what a fresh one reads, the closed form.
    rig.runtime.reset();
    float afterReset = 0.0f;
    rig.block(kLateStart + 96000, 32, [&](const params::Tick&) noexcept { afterReset = rig.runtime.sourceValue(m.global); });
    const float closedAtNew = closedSaw(static_cast<double>(kLateStart + 96000) / 48000.0 * static_cast<double>(kNewRate), 0.0f);
    KEEL_CHECK_EQ(afterReset, closedAtNew);
    // A plan that changes the source's kind drops its anchor too: after a rate change, a round
    // trip through another kind reads the closed form again.
    m.setRate(2.0f);
    rig.publish(m.matrix);
    rig.block(kLateStart + 96032, 32);
    m.setRate(kNewRate);
    rig.publish(m.matrix);
    rig.block(kLateStart + 96064, 32); // anchored at this tick: no longer the closed form
    float anchoredValue = 0.0f;
    rig.block(kLateStart + 96096, 32, [&](const params::Tick&) noexcept { anchoredValue = rig.runtime.sourceValue(m.global); });
    KEEL_CHECK(anchoredValue != closedSaw(static_cast<double>(kLateStart + 96096) / 48000.0 * static_cast<double>(kNewRate), 0.0f));
    m.matrix.source(m.global)->kind = SourceKind::Macro;
    rig.publish(m.matrix);
    rig.block(kLateStart + 96128, 32);
    m.matrix.source(m.global)->kind = SourceKind::Lfo;
    rig.publish(m.matrix);
    float afterKind = 0.0f;
    rig.block(kLateStart + 96160, 32, [&](const params::Tick&) noexcept { afterKind = rig.runtime.sourceValue(m.global); });
    KEEL_CHECK_EQ(afterKind, closedSaw(static_cast<double>(kLateStart + 96160) / 48000.0 * static_cast<double>(kNewRate), 0.0f));
}

KEEL_TEST(mod_lfo_at_a_constant_rate_is_the_closed_form_bit_for_bit) {
    // The anchor starts at position 0 with 0 cycles and takes the first tick's rate, so at a
    // constant rate the phase is today's position × rate, bit for bit: over a long run, ten
    // minutes in, after the position jumps backwards, and on a runtime whose first tick is ten
    // minutes in (an anchor started at the first tick evaluated would round differently there). A
    // tempo-synced LFO keeps the closed form whatever the tempo does (docs/MODULATION.md §2).
    SawMatrix m(3.3f);
    KEEL_REQUIRE(m.ok);
    for (const std::uint32_t s : {m.global, m.follow, m.retrigger}) {
        m.matrix.source(s)->phase = 0.25f;
    }
    SourceSpec synced = SourceSpec::lfo("Synced", LfoShape::Saw, 1.0f);
    synced.tempoSync = true;
    synced.beats = 0.75f;
    const std::uint32_t sync = m.matrix.addSource(synced).value();
    Rig rig(4, 7);
    Rig late(4, 7);
    std::int64_t startTick = 5;
    for (Rig* r : {&rig, &late}) {
        r->publish(m.matrix);
        KEEL_REQUIRE(r->compiled);
        r->voices[0] = soundingSlot(r == &rig ? startTick : kLateStart / 32, 1);
        r->runtime.beginBlock();
        r->runtime.noteOn(0, r->voices[0]);
        r->runtime.endBlock();
    }

    const double rate = static_cast<double>(3.3f);
    double tempo = 120.0;
    std::size_t differing = 0;
    std::size_t compared = 0;
    const Runtime* runtime = &rig.runtime;
    auto check = [&](const params::Tick& tick) noexcept {
        const double seconds = static_cast<double>(tick.position) / 48000.0;
        const double sinceStart = static_cast<double>(tick.index - startTick) * 32.0 / 48000.0;
        const float expected[] = {closedSaw(seconds * rate, 0.25f), closedSaw(seconds * rate, 0.25f), closedSaw(sinceStart * rate, 0.25f),
                                  closedSaw(seconds * (tempo / 60.0 / 0.75), 0.0f)};
        const float actual[] = {runtime->sourceValue(m.global), runtime->voiceSource(m.follow, 0), runtime->voiceSource(m.retrigger, 0),
                                runtime->sourceValue(sync)};
        for (std::size_t i = 0; i < 4; ++i) {
            ++compared;
            differing += std::memcmp(&expected[i], &actual[i], sizeof(float)) != 0 ? 1u : 0u;
        }
    };
    for (std::int64_t at = 0; at < std::int64_t{60} * 48000; at += 512) { // one minute from the start
        rig.block(at, 512, check);
    }
    for (std::int64_t at = kLateStart; at < kLateStart + 48000; at += 480) { // ten minutes in, the tempo changed half way
        if (at == kLateStart + 24000) {
            tempo = 121.37;
            rig.runtime.setTempo(tempo);
        }
        rig.block(at, 480, check);
    }
    rig.block(48000, 32, check); // backwards
    rig.block(12000, 32, check);
    runtime = &late.runtime; // a runtime that starts ten minutes in, off the tick grid
    startTick = kLateStart / 32;
    tempo = 120.0;
    for (std::int64_t at = kLateStart + 7; at < kLateStart + 7 + 48000; at += 480) {
        late.block(at, 480, check);
    }
    std::printf("    constant rate: %zu of %zu readings differ from the closed form\n", differing, compared);
    KEEL_CHECK_EQ(compared, std::size_t{4 * (90000 + 1500 + 2 + 1500)});
    KEEL_CHECK_EQ(differing, std::size_t{0});
}

KEEL_TEST(mod_lfo_rate_changed_at_every_tick_advances_by_the_rates_it_ran_at) {
    // A rate ramp from 1 to 3 Hz over 8 s from ten minutes in, republished at every tick (one
    // 32-frame block each): the phase advances by what the rates ran for, the sum of rate × one
    // interval. The closed form read about 1224 cycles here against the exact 16.
    SawMatrix m(1.0f);
    KEEL_REQUIRE(m.ok);
    Rig rig(4, 7);
    constexpr int kTicks = 12000;
    double exact = 0.0;
    double advance = 0.0;
    float previous = 0.0f;
    for (int k = 0; k < kTicks; ++k) {
        const float rate = 1.0f + 2.0f * static_cast<float>(k) / static_cast<float>(kTicks);
        m.setRate(rate);
        rig.publish(m.matrix);
        float value = 0.0f;
        rig.block(kLateStart + std::int64_t{32} * k, 32, [&](const params::Tick&) noexcept { value = rig.runtime.sourceValue(m.global); });
        static_cast<void>(rig.runtime.reclaim());
        if (k > 0) {
            advance += phaseStep(sawPhase(previous), sawPhase(value));
        }
        if (k + 1 < kTicks) {
            exact += static_cast<double>(rate) * 32.0 / 48000.0;
        }
        previous = value;
    }
    std::printf("    ramp 1 -> 3 Hz over 8 s at every tick: advance %.6f cycles, exact %.6f (difference %.3g)\n", advance, exact,
                advance - exact);
    KEEL_CHECK_NEAR(advance, exact, 1e-3);
}

KEEL_TEST(mod_lfo_rate_changes_at_a_common_block_start_do_not_depend_on_the_block_plan) {
    // What delivers an LFO's rate today is a plan, adopted at a block start (there is no per-tick
    // rate path: Runtime::setLfo is a backlog item). A change published where every plan starts a
    // block lands at the same tick in each, and every later tick is then the same under 512-, 64-,
    // 37- and 1-frame blocks. A regression guard of RS-12b, not a test of the anchor: with the
    // change at a tick every plan shares, the old closed form passes it too, and an anchor moved at
    // every block start passed it as well, because the double rounding that adds is below a float
    // value's resolution.
    const std::int64_t changes[] = {kLateStart + 24000, kLateStart + 36000};
    const float rates[] = {2.0f * 1.013f, 0.5f};
    const std::int64_t end = kLateStart + 48000;
    std::vector<std::vector<float>> renders;
    for (const base::Frames blockFrames : {base::Frames{512}, base::Frames{64}, base::Frames{37}, base::Frames{1}}) {
        SawMatrix m(2.0f);
        KEEL_REQUIRE(m.ok);
        Rig rig(4, 7);
        rig.publish(m.matrix);
        rig.voices[0] = soundingSlot(kLateStart / 32 - 7, 1);
        rig.runtime.beginBlock();
        rig.runtime.noteOn(0, rig.voices[0]);
        rig.runtime.endBlock();
        std::vector<float> record;
        auto capture = [&](const params::Tick&) noexcept {
            record.push_back(rig.runtime.sourceValue(m.global));
            record.push_back(rig.runtime.voiceSource(m.follow, 0));
            record.push_back(rig.runtime.voiceSource(m.retrigger, 0));
        };
        std::int64_t at = kLateStart;
        for (std::size_t segment = 0; segment <= 2; ++segment) {
            const std::int64_t until = segment < 2 ? changes[segment] : end;
            while (at < until) {
                const auto frames = static_cast<base::Frames>(std::min<std::int64_t>(blockFrames, until - at));
                rig.block(at, frames, capture);
                at += frames;
            }
            if (segment < 2) {
                m.setRate(rates[segment]);
                rig.publish(m.matrix);
                static_cast<void>(rig.runtime.reclaim());
            }
        }
        renders.push_back(std::move(record));
    }
    std::size_t differing = 0;
    for (std::size_t plan = 1; plan < renders.size(); ++plan) {
        KEEL_REQUIRE_EQ(renders[plan].size(), renders[0].size());
        for (std::size_t i = 0; i < renders[0].size(); ++i) {
            differing += std::memcmp(&renders[plan][i], &renders[0][i], sizeof(float)) != 0 ? 1u : 0u;
        }
    }
    std::printf("    rate changes at common block starts: %zu of %zu readings differ from 512-frame blocks\n", differing,
                renders[0].size() * 3);
    KEEL_CHECK_EQ(renders[0].size(), std::size_t{4500}); // 1500 ticks x 3 sources
    KEEL_CHECK_EQ(differing, std::size_t{0});
}

KEEL_TEST(mod_lfo_follower_keeps_the_shared_phase_when_no_voice_sounds_at_the_change) {
    // The shared anchor of a per-voice LFO without retrigger advances at every tick whatever the
    // voices do: here none sounds when the rate changes, and a voice that starts later still reads
    // the global phase bit for bit.
    SawMatrix m(1.0f);
    KEEL_REQUIRE(m.ok);
    Rig rig(4, 7);
    rig.publish(m.matrix);
    KEEL_REQUIRE(rig.compiled);
    constexpr std::int64_t kChange = kLateStart + 24064;
    constexpr std::int64_t kVoice = kChange + 4096;
    std::size_t mismatches = 0;
    std::size_t compared = 0;
    for (std::int64_t at = kLateStart; at < kLateStart + 48128; at += 512) {
        if (at == kChange) {
            m.setRate(1.013f);
            rig.publish(m.matrix);
        }
        if (at == kVoice) {
            rig.voices[0] = soundingSlot(at / 32, 1);
            rig.runtime.noteOn(0, rig.voices[0]);
        }
        rig.block(at, 512, [&](const params::Tick& tick) noexcept {
            if (tick.position >= kVoice) {
                ++compared;
                mismatches += rig.runtime.voiceSource(m.follow, 0) != rig.runtime.sourceValue(m.global) ? 1u : 0u;
            }
        });
        static_cast<void>(rig.runtime.reclaim());
    }
    std::printf("    no voice at the change: follower mismatches %zu of %zu\n", mismatches, compared);
    KEEL_CHECK_EQ(compared, std::size_t{624});
    KEEL_CHECK_EQ(mismatches, std::size_t{0});
}

KEEL_TEST(mod_matrix_source_identities_survive_renumbering) {
    // Matrix::sourceIds: removeSource keeps what remains, load keeps each index's, clear drops them.
    Matrix matrix;
    for (const char* name : {"A", "B", "C"}) {
        KEEL_REQUIRE(matrix.addSource(SourceSpec::lfo(name, LfoShape::Sine, 1.0f)).ok());
    }
    const auto ids = [&matrix] { return std::vector<std::uint32_t>(matrix.sourceIds().begin(), matrix.sourceIds().end()); };
    KEEL_CHECK(ids() == (std::vector<std::uint32_t>{0, 1, 2}));
    KEEL_REQUIRE(matrix.removeSource(0));
    KEEL_CHECK(ids() == (std::vector<std::uint32_t>{1, 2}));
    KEEL_REQUIRE(matrix.addSource(SourceSpec::lfo("D", LfoShape::Sine, 1.0f)).ok());
    KEEL_CHECK(ids() == (std::vector<std::uint32_t>{1, 2, 3}));
    state::Tree three;
    matrix.save(three);
    KEEL_REQUIRE(matrix.load(three).ok()); // a reload of the same matrix keeps every identity
    KEEL_CHECK(ids() == (std::vector<std::uint32_t>{1, 2, 3}));
    auto plan = matrix.compile(base::NonRealtime{}, table(), PlanConfig{48000.0, 32});
    KEEL_REQUIRE(plan.ok());
    KEEL_CHECK_EQ(plan.value()->sourceId(0), std::uint32_t{1});
    KEEL_CHECK_EQ(plan.value()->sourceId(2), std::uint32_t{3});
    KEEL_CHECK_EQ(plan.value()->sourceId(3), Plan::kNone);
    KEEL_REQUIRE(matrix.removeSource(2));
    state::Tree two;
    matrix.save(two);
    KEEL_REQUIRE(matrix.load(three).ok()); // longer than the matrix: the index past its end is new
    KEEL_CHECK(ids() == (std::vector<std::uint32_t>{1, 2, 4}));
    KEEL_REQUIRE(matrix.load(two).ok());
    KEEL_CHECK(ids() == (std::vector<std::uint32_t>{1, 2}));
    matrix.clear();
    KEEL_CHECK(ids().empty());
    KEEL_REQUIRE(matrix.addSource(SourceSpec::lfo("E", LfoShape::Sine, 1.0f)).ok());
    KEEL_CHECK(ids() == (std::vector<std::uint32_t>{5}));
}

KEEL_TEST(mod_matrix_load_takes_the_sources_a_patch_lacks_from_the_defaults) {
    // A product adds sources in a later milestone, and every patch written before lacks them.
    // EARTHQUAKE's shape (2026-09-20): save 4, build with 9, load, expect 9 with the first 4 from the
    // file. The five the patch lacks come from the defaults, never from what the matrix held: the
    // backlog's first design kept those, and a patch loaded into an instance that had a later patch
    // open would then have come out differently from the same patch loaded fresh.
    std::vector<SourceSpec> defaults;
    for (std::uint32_t i = 0; i < 4; ++i) {
        defaults.push_back(SourceSpec::lfo("LFO " + std::to_string(i), LfoShape::Sine, 1.0f + static_cast<float>(i)));
    }
    defaults.push_back(SourceSpec::envelope("Envelope", 0.01f, 0.1f, 0.5f, 0.2f)); // 4: unipolar
    defaults.push_back(SourceSpec::lfo("LFO 5", LfoShape::Triangle, 5.0f));          // 5: bipolar
    defaults.push_back(SourceSpec::math("Product", MathOp::Multiply, 4, 5));         // 6: over two of the defaults
    defaults.push_back(SourceSpec::lfo("LFO 7", LfoShape::Sine, 7.0f));
    defaults.push_back(SourceSpec::lfo("LFO 8", LfoShape::Sine, 8.0f));
    auto build = [&defaults](Matrix& matrix) {
        for (const SourceSpec& spec : defaults) {
            if (!matrix.addSource(spec).ok()) {
                return false;
            }
        }
        return true;
    };

    // A patch from the build that had four sources, each edited, with a connection from the fourth.
    Matrix older;
    for (std::uint32_t i = 0; i < 4; ++i) {
        SourceSpec spec = defaults[i];
        spec.rateHz = 10.0f + static_cast<float>(i);
        KEEL_REQUIRE(older.addSource(spec).ok());
    }
    KEEL_REQUIRE(older.addConnection(Connection{3, 0, 0.5f, Polarity::Bipolar, Curve::Linear, 0.0f, true}).ok());
    state::Tree patch;
    older.save(patch);

    Matrix built;
    KEEL_REQUIRE(build(built));
    Matrix fresh;
    KEEL_REQUIRE(build(fresh));
    KEEL_REQUIRE(fresh.load(patch, nullptr, defaults).ok());
    KEEL_REQUIRE_EQ(fresh.sources().size(), std::size_t{9});
    for (std::uint32_t i = 0; i < 4; ++i) {
        KEEL_CHECK_EQ(fresh.sources()[i].rateHz, 10.0f + static_cast<float>(i)); // the file's
    }
    for (std::uint32_t i = 4; i < 9; ++i) {
        KEEL_CHECK(fresh.sources()[i].name == defaults[i].name); // the defaults'
        KEEL_CHECK(fresh.sources()[i].scope == built.sources()[i].scope);
        KEEL_CHECK(fresh.sources()[i].bipolarResult == built.sources()[i].bipolarResult); // held as addSource holds them
    }
    KEEL_CHECK(fresh.sources()[6].bipolarResult); // the Math source takes its polarity from the LFO it reads
    KEEL_REQUIRE_EQ(fresh.connections().size(), std::size_t{1});
    KEEL_CHECK_EQ(fresh.connections()[0].source, std::uint32_t{3});

    // The same patch into an instance that had a later patch open, with its sources past the fourth
    // edited: it comes out exactly as it did fresh.
    Matrix later;
    for (std::size_t i = 0; i < defaults.size(); ++i) {
        SourceSpec spec = defaults[i];
        if (i >= 4 && spec.kind == SourceKind::Lfo) {
            spec.rateHz = 99.0f;
        }
        KEEL_REQUIRE(later.addSource(spec).ok());
    }
    state::Tree laterPatch;
    later.save(laterPatch);
    Matrix used;
    KEEL_REQUIRE(build(used));
    KEEL_REQUIRE(used.load(laterPatch, nullptr, defaults).ok());
    KEEL_CHECK_EQ(used.sources()[7].rateHz, 99.0f); // the later patch took
    KEEL_REQUIRE(used.load(patch, nullptr, defaults).ok());
    state::Tree fromFresh;
    state::Tree fromUsed;
    fresh.save(fromFresh);
    used.save(fromUsed);
    KEEL_CHECK(fromFresh == fromUsed);
    KEEL_CHECK_EQ(used.sources()[7].rateHz, 7.0f);

    // Without defaults a load still replaces the list with the file's.
    Matrix plain;
    KEEL_REQUIRE(build(plain));
    KEEL_REQUIRE(plain.load(patch).ok());
    KEEL_CHECK_EQ(plain.sources().size(), std::size_t{4});

    // A patch from a later build keeps every source it carries: defaults never shorten a list.
    Matrix newer;
    KEEL_REQUIRE(build(newer));
    KEEL_REQUIRE(newer.addSource(SourceSpec::lfo("LFO 9", LfoShape::Saw, 9.0f)).ok());
    KEEL_REQUIRE(newer.addSource(SourceSpec::lfo("LFO 10", LfoShape::Saw, 10.0f)).ok());
    state::Tree newerPatch;
    newer.save(newerPatch);
    Matrix current;
    KEEL_REQUIRE(build(current));
    KEEL_REQUIRE(current.load(newerPatch, nullptr, defaults).ok());
    KEEL_CHECK_EQ(current.sources().size(), std::size_t{11});

    // A default that is not usable fails the load, and the matrix is left as it was.
    std::vector<SourceSpec> broken = defaults;
    broken[7].rateHz = -1.0f;
    Matrix kept;
    KEEL_REQUIRE(build(kept));
    state::Tree before;
    kept.save(before);
    KEEL_CHECK(!kept.load(patch, nullptr, broken).ok());
    state::Tree after;
    kept.save(after);
    KEEL_CHECK(before == after);
}

KEEL_TEST(mod_lfo_anchor_stays_with_its_source_when_an_earlier_source_is_removed) {
    // Matrix::removeSource renumbers every source after the one it removes. The anchors follow the
    // sources' identities, so the LFOs that move down keep their phase, and a source added in the
    // same edit - at an index that held an anchored LFO - starts from the closed form. Keyed by
    // index, a moved LFO took the anchor of the one before it and jumped.
    Matrix matrix;
    const std::uint32_t a = matrix.addSource(SourceSpec::lfo("A", LfoShape::Saw, 1.0f)).value();
    std::uint32_t c = matrix.addSource(SourceSpec::lfo("C", LfoShape::Saw, 2.0f, Scope::PerVoice)).value(); // retriggers
    std::uint32_t b = matrix.addSource(SourceSpec::lfo("B", LfoShape::Saw, 3.0f)).value();
    Rig rig(4, 7);
    rig.publish(matrix);
    KEEL_REQUIRE(rig.compiled);
    rig.voices[0] = soundingSlot(kLateStart / 32 - 100, 1);
    rig.runtime.beginBlock();
    rig.runtime.noteOn(0, rig.voices[0]);
    rig.runtime.endBlock();

    constexpr std::int64_t kChange = kLateStart + 24064; // B and C change rate: their anchors move here
    constexpr std::int64_t kRemove = kLateStart + 36352; // A goes, D comes
    std::uint32_t d = Plan::kNone;
    std::vector<float> bValues;
    std::vector<float> cValues;
    std::size_t dDiffering = 0;
    std::size_t dCompared = 0;
    for (std::int64_t at = kLateStart; at < kLateStart + 48128; at += 512) {
        if (at == kChange) {
            matrix.source(b)->rateHz = 3.1f;
            matrix.source(c)->rateHz = 2.1f;
            rig.publish(matrix);
        }
        if (at == kRemove) {
            KEEL_REQUIRE(matrix.removeSource(a));
            c = 0;
            b = 1;
            d = matrix.addSource(SourceSpec::lfo("D", LfoShape::Saw, 0.5f)).value();
            KEEL_REQUIRE_EQ(d, std::uint32_t{2});
            rig.publish(matrix);
            KEEL_REQUIRE(rig.compiled);
        }
        rig.block(at, 512, [&](const params::Tick& tick) noexcept {
            bValues.push_back(rig.runtime.sourceValue(b));
            cValues.push_back(rig.runtime.voiceSource(c, 0));
            if (d != Plan::kNone) {
                const float closed = closedSaw(static_cast<double>(tick.position) / 48000.0 * static_cast<double>(0.5f), 0.0f);
                const float actual = rig.runtime.sourceValue(d);
                ++dCompared;
                dDiffering += std::memcmp(&closed, &actual, sizeof(float)) != 0 ? 1u : 0u;
            }
        });
        static_cast<void>(rig.runtime.reclaim());
    }
    KEEL_REQUIRE_EQ(bValues.size(), std::size_t{1504});
    const double bLow = 3.0 * 32.0 / 48000.0;
    const double bHigh = static_cast<double>(3.1f) * 32.0 / 48000.0;
    const double cLow = 2.0 * 32.0 / 48000.0;
    const double cHigh = static_cast<double>(2.1f) * 32.0 / 48000.0;
    std::size_t outside = 0;
    double bAtRemoval = 0.0;
    double cAtRemoval = 0.0;
    constexpr std::size_t kRemovalTick = (kRemove - kLateStart) / 32;
    for (std::size_t i = 1; i < bValues.size(); ++i) {
        const double stepB = phaseStep(sawPhase(bValues[i - 1]), sawPhase(bValues[i]));
        const double stepC = phaseStep(sawPhase(cValues[i - 1]), sawPhase(cValues[i]));
        outside += stepB < 0.5 * bLow || stepB > 1.5 * bHigh ? 1u : 0u;
        outside += stepC < 0.5 * cLow || stepC > 1.5 * cHigh ? 1u : 0u;
        if (i == kRemovalTick) {
            bAtRemoval = stepB;
            cAtRemoval = stepC;
        }
    }
    std::printf("    source 0 removed at 600.76 s: step at the removal %.6f (B, normal %.6f), %.6f (C's voice, normal %.6f); "
                "%zu steps outside; D against the closed form: %zu of %zu differ\n",
                bAtRemoval, bHigh, cAtRemoval, cHigh, outside, dDiffering, dCompared);
    KEEL_CHECK_EQ(outside, std::size_t{0});
    KEEL_CHECK_EQ(dCompared, std::size_t{368});
    KEEL_CHECK_EQ(dDiffering, std::size_t{0});
}

KEEL_TEST(mod_lfo_tempo_set_per_block_depends_on_the_block_plan_until_its_change) {
    // The products' pattern: setTempo once per block, before its ticks, with the tempo the host's
    // transport gives for the block - here 120 -> 121.37 bpm by a transport event at frame 300 of
    // a render ten minutes in, which a product applies from the start of the block that holds it.
    // A tempo-synced saw of one beat in closed form. The ticks between that block's start and the
    // change read the new tempo early, and how many depends on the block plan (the limit
    // docs/MODULATION.md §2 records); from the change's tick on, every plan reads the same, because
    // the closed form carries nothing forward. An anchor would keep the difference for good.
    constexpr std::int64_t kChange = kLateStart + 300;
    constexpr std::int64_t kFrames = 4096;
    std::vector<std::vector<float>> renders;
    for (const base::Frames blockFrames : {base::Frames{512}, base::Frames{64}, base::Frames{37}, base::Frames{1}}) {
        Matrix matrix;
        SourceSpec synced = SourceSpec::lfo("Synced", LfoShape::Saw, 1.0f);
        synced.tempoSync = true;
        synced.beats = 1.0f;
        const std::uint32_t sync = matrix.addSource(synced).value();
        Rig rig(2, 7);
        rig.publish(matrix);
        KEEL_REQUIRE(rig.compiled);
        std::vector<float> record;
        for (std::int64_t at = kLateStart; at < kLateStart + kFrames;) {
            const auto frames = static_cast<base::Frames>(std::min<std::int64_t>(blockFrames, kLateStart + kFrames - at));
            rig.runtime.setTempo(kChange < at + static_cast<std::int64_t>(frames) ? 121.37 : 120.0);
            rig.block(at, frames, [&](const params::Tick&) noexcept { record.push_back(rig.runtime.sourceValue(sync)); });
            at += static_cast<std::int64_t>(frames);
        }
        renders.push_back(std::move(record));
    }
    constexpr std::size_t kChangeTick = (kChange - kLateStart + 31) / 32; // the first tick at or after the change
    std::size_t differing[4] = {};
    std::size_t differingFirst32 = 0;
    std::size_t differingFromTheChange = 0;
    for (std::size_t plan = 1; plan < renders.size(); ++plan) {
        KEEL_REQUIRE_EQ(renders[plan].size(), renders[0].size());
        for (std::size_t i = 0; i < renders[0].size(); ++i) {
            const bool differs = std::memcmp(&renders[plan][i], &renders[0][i], sizeof(float)) != 0;
            differing[plan] += differs ? 1u : 0u;
            differingFirst32 += differs && plan == 1 && i < 32 ? 1u : 0u;
            differingFromTheChange += differs && i >= kChangeTick ? 1u : 0u;
        }
    }
    std::printf("    tempo 120 -> 121.37 at frame 300, set per block: against 512-frame blocks %zu (64), %zu (37), %zu (1) of %zu "
                "ticks differ; 64-frame blocks in the first 1024 frames %zu of 32; from the change's tick on %zu\n",
                differing[1], differing[2], differing[3], renders[0].size(), differingFirst32, differingFromTheChange);
    KEEL_CHECK_EQ(renders[0].size(), std::size_t{128});
    KEEL_CHECK(differing[1] > 0); // the limit is real: the plan decides the ticks before the change
    KEEL_CHECK_EQ(differingFromTheChange, std::size_t{0});
}

KEEL_TEST(mod_lfo_live_rate_set_from_the_tick_changes_speed_there_whatever_the_plan) {
    // EARTHQUAKE's ask (backlog row 95): an LFO's rate as a host parameter. The product sets it from
    // the tick callback, before tick(), with the tick's value, so a change lands at the tick its
    // automation lands on: 1.0 Hz, 1.7 Hz from tick 101 and 0.4 Hz from tick 251, ten minutes in -
    // ticks on which the 512-, 64- and 37-frame plans start no block. Every plan reads the same
    // values bit for bit, no change jumps the phase, and the phase ends where the rates integrate
    // to. The per-voice LFO without retrigger shares the global phase; the retriggered one follows
    // the same rates from its note.
    constexpr std::int64_t kFirstTick = kLateStart / 32;
    const auto rateAt = [&](std::int64_t index) noexcept {
        const std::int64_t i = index - kFirstTick;
        return i < 101 ? 1.0f : (i < 251 ? 1.7f : 0.4f);
    };
    constexpr std::int64_t kFrames = 16384; // 512 ticks
    std::vector<std::vector<float>> renders;
    std::size_t followMismatches = 0;
    for (const base::Frames blockFrames : {base::Frames{512}, base::Frames{64}, base::Frames{37}, base::Frames{1}}) {
        SawMatrix m(1.0f);
        KEEL_REQUIRE(m.ok);
        Rig rig(4, 7);
        rig.publish(m.matrix);
        KEEL_REQUIRE(rig.compiled);
        rig.voices[0] = soundingSlot(kFirstTick - 10, 1);
        rig.runtime.beginBlock();
        rig.runtime.noteOn(0, rig.voices[0]);
        rig.runtime.endBlock();
        std::vector<float> record;
        for (std::int64_t at = kLateStart; at < kLateStart + kFrames;) {
            const auto frames = static_cast<base::Frames>(std::min<std::int64_t>(blockFrames, kLateStart + kFrames - at));
            rig.blockAround(
                at, frames,
                [&](const params::Tick& tick) noexcept {
                    for (const std::uint32_t s : {m.global, m.follow, m.retrigger}) {
                        rig.runtime.setLfoRate(s, rateAt(tick.index));
                    }
                },
                [&](const params::Tick&) noexcept {
                    const float value = rig.runtime.sourceValue(m.global);
                    record.push_back(value);
                    record.push_back(rig.runtime.voiceSource(m.retrigger, 0));
                    followMismatches += rig.runtime.voiceSource(m.follow, 0) != value ? 1u : 0u;
                });
            at += static_cast<std::int64_t>(frames);
        }
        renders.push_back(std::move(record));
    }
    KEEL_REQUIRE_EQ(renders[0].size(), std::size_t{1024});
    std::size_t differing = 0;
    for (std::size_t plan = 1; plan < renders.size(); ++plan) {
        KEEL_REQUIRE_EQ(renders[plan].size(), renders[0].size());
        for (std::size_t i = 0; i < renders[0].size(); ++i) {
            differing += std::memcmp(&renders[plan][i], &renders[0][i], sizeof(float)) != 0 ? 1u : 0u;
        }
    }
    // The steps, global and retriggered, from the 512-frame render: one tick at the rate in force.
    const std::vector<float>& r = renders[0];
    const double slowest = 0.4 * 32.0 / 48000.0;
    const double fastest = static_cast<double>(1.7f) * 32.0 / 48000.0;
    std::size_t outside = 0;
    double atFirst = 0.0;
    double atSecond = 0.0;
    for (std::size_t t = 1; t < r.size() / 2; ++t) {
        const double global = phaseStep(sawPhase(r[2 * t - 2]), sawPhase(r[2 * t]));
        const double voice = phaseStep(sawPhase(r[2 * t - 1]), sawPhase(r[2 * t + 1]));
        for (const double step : {global, voice}) {
            outside += step < 0.5 * slowest || step > 1.5 * fastest ? 1u : 0u;
        }
        atFirst = t == 101 ? global : atFirst;
        atSecond = t == 251 ? global : atSecond;
    }
    // Where the phase must end: the rates integrated from position 0, as the anchor starts there.
    const double first = static_cast<double>(kLateStart + 101 * 32);
    const double second = static_cast<double>(kLateStart + 251 * 32);
    const double last = static_cast<double>(kLateStart + 511 * 32);
    const double cycles = 1.0 * first / 48000.0 + static_cast<double>(1.7f) * (second - first) / 48000.0 +
                          static_cast<double>(0.4f) * (last - second) / 48000.0;
    std::printf("    live rate 1.0 -> 1.7 -> 0.4 Hz from the tick callback: steps at the changes %.6f and %.6f (normal %.6f, "
                "%.6f); %zu steps outside; against 512-frame blocks %zu of %zu values differ under 64, 37 and 1; "
                "follower mismatches %zu\n",
                atFirst, atSecond, fastest, slowest, outside, differing, 3 * renders[0].size(), followMismatches);
    KEEL_CHECK_EQ(differing, std::size_t{0});
    KEEL_CHECK_EQ(outside, std::size_t{0});
    KEEL_CHECK_EQ(followMismatches, std::size_t{0});
    KEEL_CHECK_NEAR(phaseStep(cycles - std::floor(cycles), sawPhase(r[r.size() - 2])), 0.0, 1e-6);
}

KEEL_TEST(mod_lfo_live_settings_stay_with_their_source) {
    // A live setting is the product's, not the plan's: it stays through a republished plan, an edit
    // of the same setting in the matrix, a plan that moves its source to another index (by
    // identity, as the phase anchor does) and reset(), as envelope times do. It goes with a source
    // that changes kind, and with clearLfo(); a source new to a plan never inherits one. Made before
    // the first plan is adopted, it applies to the source at that index. Each read is a constant
    // rate from a fresh anchor, so each is the closed form, position x rate, bit for bit - read
    // off the whole-second grid, where integer rates all sit at phase 0, and each against the value
    // the wrong behaviour would give, which must differ, or the check could not fail.
    Matrix matrix;
    const std::uint32_t a = matrix.addSource(SourceSpec::lfo("A", LfoShape::Saw, 1.0f)).value();
    std::uint32_t b = matrix.addSource(SourceSpec::lfo("B", LfoShape::Saw, 3.0f)).value();
    Rig rig(2, 7);
    rig.runtime.setLfoRate(b, 5.0f); // before any plan
    rig.publish(matrix);
    KEEL_REQUIRE(rig.compiled);
    std::int64_t at = kLateStart + 7 * 32;
    const auto read = [&](std::uint32_t source) {
        float value = 0.0f;
        rig.block(at, 32, [&](const params::Tick&) noexcept { value = rig.runtime.sourceValue(source); });
        static_cast<void>(rig.runtime.reclaim());
        return value;
    };
    const auto closed = [&](float rate) { return closedSaw(static_cast<double>(at) / 48000.0 * static_cast<double>(rate), 0.0f); };
    std::size_t failures = 0;
    const auto expect = [&](const char* what, float actual, float expected, float wrong) {
        const bool same = std::memcmp(&actual, &expected, sizeof(float)) == 0;
        const bool tells = std::memcmp(&expected, &wrong, sizeof(float)) != 0;
        failures += same && tells ? 0u : 1u;
        std::printf("    %-52s %+.7f, expected %+.7f, wrong %+.7f%s%s\n", what, static_cast<double>(actual),
                    static_cast<double>(expected), static_cast<double>(wrong), same ? "" : "  WRONG", tells ? "" : "  CANNOT TELL");
    };
    expect("set before the first plan: 5 Hz (not the plan's 3)", read(b), closed(5.0f), closed(3.0f));
    at += 32;
    expect("A untouched: its plan's 1 Hz (not B's 5)", read(a), closed(1.0f), closed(5.0f));
    rig.publish(matrix); // the same matrix again
    at += 32;
    expect("after a republish: still 5 Hz (not 3)", read(b), closed(5.0f), closed(3.0f));
    matrix.source(b)->rateHz = 4.0f; // the matrix edits the same setting
    rig.publish(matrix);
    at += 32;
    expect("the matrix set B to 4 Hz: the live 5 Hz (not 4)", read(b), closed(5.0f), closed(4.0f));
    KEEL_REQUIRE(matrix.removeSource(a)); // B moves to index 0; C comes at index 1, where B was
    b = 0;
    const std::uint32_t c = matrix.addSource(SourceSpec::lfo("C", LfoShape::Saw, 2.0f)).value();
    KEEL_REQUIRE_EQ(c, std::uint32_t{1});
    rig.publish(matrix);
    KEEL_REQUIRE(rig.compiled);
    at += 32;
    expect("B moved to index 0: its 5 Hz moved with it (not 4)", read(b), closed(5.0f), closed(4.0f));
    at += 32;
    expect("C, new at B's old index: its plan's 2 Hz (not 5)", read(c), closed(2.0f), closed(5.0f));
    rig.runtime.reset();
    at += 32;
    expect("after reset(): still 5 Hz (not 4)", read(b), closed(5.0f), closed(4.0f));
    matrix.source(b)->kind = SourceKind::Macro; // a round trip through another kind
    rig.publish(matrix);
    at += 32;
    static_cast<void>(read(b));
    matrix.source(b)->kind = SourceKind::Lfo;
    rig.publish(matrix);
    rig.runtime.reset(); // a fresh anchor, so the read below is the closed form
    at += 32;
    expect("after a change of kind: the plan's 4 Hz (not 5)", read(b), closed(4.0f), closed(5.0f));
    rig.runtime.setLfoRate(b, 6.0f);
    rig.runtime.reset();
    at += 32;
    expect("set again: 6 Hz (not 4)", read(b), closed(6.0f), closed(4.0f));
    rig.runtime.setLfoRate(b, -1.0f);
    rig.runtime.setLfoRate(b, std::numeric_limits<float>::quiet_NaN());
    rig.runtime.setLfoSync(b, true, 0.0f);
    rig.runtime.reset();
    at += 32;
    expect("-1 Hz, a NaN and zero beats ignored: 6 Hz (not -1)", read(b), closed(6.0f), closed(-1.0f));
    KEEL_CHECK_REALTIME_SAFE("mod live LFO settings", [&]() noexcept {
        rig.runtime.setLfoShape(b, LfoShape::Saw);
        rig.runtime.setLfoSync(b, false, 1.0f);
        rig.runtime.clearLfo(b);
    });
    rig.runtime.reset();
    at += 32;
    expect("clearLfo(): the plan's 4 Hz (not 6)", read(b), closed(4.0f), closed(6.0f));
    KEEL_CHECK_EQ(failures, std::size_t{0});
}

KEEL_TEST(mod_lfo_live_shape_and_sync_override_only_their_own_settings) {
    // A product that exposes an LFO's shape, or its sync, leaves the rest to the matrix: a live
    // shape keeps the matrix's rate, an edit of which still applies. Sync puts the phase on the
    // transport's closed form, position x tempo / 60 / beats; sync off returns to hertz on the
    // closed form, position x rate. A per-voice source's voices play its live shape too. Bit for
    // bit, with a triangle (a square sits at +1 for every rate here and could not tell them apart),
    // read off the whole-second grid, and each against the value the wrong behaviour would give.
    Matrix matrix;
    const std::uint32_t lfo = matrix.addSource(SourceSpec::lfo("LFO", LfoShape::Saw, 2.0f)).value();
    const std::uint32_t voiced = matrix.addSource(SourceSpec::lfo("Voiced", LfoShape::Saw, 2.0f, Scope::PerVoice)).value();
    Rig rig(2, 7);
    rig.publish(matrix);
    KEEL_REQUIRE(rig.compiled);
    rig.runtime.setTempo(96.0);
    constexpr std::int64_t kStartTick = kLateStart / 32 - 7;
    rig.voices[0] = soundingSlot(kStartTick, 1);
    rig.runtime.beginBlock();
    rig.runtime.noteOn(0, rig.voices[0]);
    rig.runtime.endBlock();
    std::int64_t at = kLateStart + 7 * 32;
    float global = 0.0f;
    float voice = 0.0f;
    const auto read = [&] {
        rig.block(at, 32, [&](const params::Tick&) noexcept {
            global = rig.runtime.sourceValue(lfo);
            voice = rig.runtime.voiceSource(voiced, 0);
        });
        static_cast<void>(rig.runtime.reclaim());
    };
    const auto triangle = [](double cycles) {
        const auto phase = static_cast<float>(cycles - std::floor(cycles));
        return 1.0f - 4.0f * std::fabs(phase - 0.5f);
    };
    const auto saw = [](double cycles) { return closedSaw(cycles, 0.0f); };
    const auto seconds = [&] { return static_cast<double>(at) / 48000.0; };
    const auto sinceNote = [&] { return static_cast<double>(at / 32 - kStartTick) * 32.0 / 48000.0; };
    const double synced = 96.0 / 60.0 / static_cast<double>(0.5f);
    std::size_t failures = 0;
    const auto expect = [&](const char* what, float actual, float expected, float wrong) {
        const bool same = std::memcmp(&actual, &expected, sizeof(float)) == 0;
        const bool tells = std::memcmp(&expected, &wrong, sizeof(float)) != 0;
        failures += same && tells ? 0u : 1u;
        std::printf("    %-52s %+.7f, expected %+.7f, wrong %+.7f%s%s\n", what, static_cast<double>(actual),
                    static_cast<double>(expected), static_cast<double>(wrong), same ? "" : "  WRONG", tells ? "" : "  CANNOT TELL");
    };
    rig.runtime.setLfoShape(lfo, LfoShape::Triangle);
    rig.runtime.setLfoShape(voiced, LfoShape::Triangle);
    read();
    expect("live triangle at the plan's 2 Hz (not its saw)", global, triangle(seconds() * 2.0), saw(seconds() * 2.0));
    expect("the per-voice source's voice: triangle (not saw)", voice, triangle(sinceNote() * 2.0), saw(sinceNote() * 2.0));
    matrix.source(lfo)->rateHz = 3.0f; // the matrix's rate still applies under a live shape
    rig.publish(matrix);
    rig.runtime.reset(); // a fresh anchor; the note again, from its start tick
    rig.runtime.beginBlock();
    rig.runtime.noteOn(0, rig.voices[0]);
    rig.runtime.endBlock();
    at += 32;
    read();
    expect("live triangle at the matrix's new 3 Hz (not 2)", global, triangle(seconds() * 3.0), triangle(seconds() * 2.0));
    rig.runtime.setLfoSync(lfo, true, 0.5f);
    at += 32;
    read();
    expect("synced, half a beat at 96 bpm (not 3 Hz)", global, triangle(seconds() * synced), triangle(seconds() * 3.0));
    rig.runtime.setLfoSync(lfo, false, 0.5f);
    at += 32;
    read();
    expect("sync off: the closed form at 3 Hz (not synced)", global, triangle(seconds() * 3.0), triangle(seconds() * synced));
    KEEL_CHECK_EQ(failures, std::size_t{0});
}

KEEL_TEST(mod_smoothed_connections_keep_their_state_through_a_plan_adoption) {
    // A smoothed connection at its steady state, and the same matrix adopted again with a new
    // revision - saved and loaded, as an undo, a redo or a preset reload does - plus one new
    // smoothed connection. The surviving connection must not move by as much as one smoothing step
    // at the adoption tick (it dropped to zero and glided back); the new one starts from zero.
    Rig rig(2, 5);
    Matrix matrix;
    const std::uint32_t macro = matrix.addSource(SourceSpec::macroSource("Macro", 0)).value();
    KEEL_REQUIRE(matrix.addConnection(Connection{macro, 0, 0.5f, Polarity::Unipolar, Curve::Linear, 50.0f, true}).ok());
    rig.runtime.setMacro(0, 1.0f);
    rig.publish(matrix);
    KEEL_REQUIRE(rig.compiled);
    float steady = 0.0f;
    for (std::int64_t at = 0; at < 48128; at += 512) { // one second: 20 time constants
        rig.block(at, 512, [&](const params::Tick&) noexcept { steady = rig.pipeline.modulation().value(0); });
    }
    KEEL_CHECK_NEAR(steady, 0.5f, 1e-5f);

    state::Tree tree;
    matrix.save(tree);
    const std::uint64_t revision = matrix.revision();
    KEEL_REQUIRE(matrix.load(tree).ok()); // the product's own matrix reloaded, as its undo does
    KEEL_REQUIRE(matrix.addConnection(Connection{macro, 1, 0.5f, Polarity::Unipolar, Curve::Linear, 50.0f, true}).ok());
    KEEL_CHECK(matrix.revision() != revision); // else the runtime would not configure the plan at all
    rig.publish(matrix);
    float survived = 0.0f;
    float added = 0.0f;
    bool first = true;
    rig.block(48128, 512, [&](const params::Tick&) noexcept {
        if (first) {
            survived = rig.pipeline.modulation().value(0);
            added = rig.pipeline.modulation().value(1);
            first = false;
        }
    });
    const double coefficient = std::exp(-1.0 / (50.0e-3 * 48000.0 / 32.0));
    const auto oneStep = static_cast<float>(0.5 * (1.0 - coefficient)); // the first step of a glide from zero
    std::printf("    smoothed connection at the adoption tick: %.7f (steady %.7f, one step %.7f); new connection %.7f\n", static_cast<double>(survived),
                static_cast<double>(steady), static_cast<double>(oneStep), static_cast<double>(added));
    KEEL_CHECK(std::fabs(survived - steady) < oneStep);
    KEEL_CHECK_NEAR(added, oneStep, 1e-6f);
}

KEEL_TEST(mod_smoothed_connections_follow_their_source_and_parameter_through_every_adoption) {
    // Four adoptions, each of which moves the surviving smoothed terms to other indices or changes
    // what one of them connects, read at the adoption tick. Global terms are laid out in parameter
    // order, so a state kept by term index would land on the wrong connection every time.
    Rig rig(2, 5);
    Matrix matrix;
    const std::uint32_t spare = matrix.addSource(SourceSpec::lfo("Spare", LfoShape::Sine, 1.0f)).value();
    std::uint32_t m0 = matrix.addSource(SourceSpec::macroSource("M0", 0)).value();
    const std::uint32_t m1 = matrix.addSource(SourceSpec::macroSource("M1", 1)).value();
    KEEL_REQUIRE(matrix.addConnection(Connection{m0, 1, 0.5f, Polarity::Unipolar, Curve::Linear, 50.0f, true}).ok()); // S
    rig.runtime.setMacro(0, 1.0f);
    rig.runtime.setMacro(1, 0.6f);
    rig.publish(matrix);
    KEEL_REQUIRE(rig.compiled);
    std::int64_t at = 0;
    float p0 = 0.0f;
    float p1 = 0.0f;
    const auto second = [&] { // one second: 20 time constants
        for (const std::int64_t end = at + 48128; at < end; at += 512) {
            rig.block(at, 512);
        }
        static_cast<void>(rig.runtime.reclaim());
    };
    const auto adoptionTick = [&] {
        bool first = true;
        rig.block(at, 512, [&](const params::Tick&) noexcept {
            if (first) {
                p0 = rig.pipeline.modulation().value(0);
                p1 = rig.pipeline.modulation().value(1);
                first = false;
            }
        });
        at += 512;
    };
    second();
    const double c = std::exp(-1.0 / (50.0e-3 * 48000.0 / 32.0));
    const auto firstStep = [c](double target) { return static_cast<float>(target * (1.0 - c)); };

    // 1. N on a lower parameter (it takes term 0, S moves to 1) and T from another source into S's.
    KEEL_REQUIRE(matrix.addConnection(Connection{m1, 0, 0.5f, Polarity::Unipolar, Curve::Linear, 50.0f, true}).ok()); // N
    KEEL_REQUIRE(matrix.addConnection(Connection{m1, 1, 0.25f, Polarity::Unipolar, Curve::Linear, 50.0f, true}).ok()); // T
    rig.publish(matrix);
    adoptionTick();
    const float shift0 = p0;
    const float shift1 = p1;
    second();
    // 2. N disabled in place, as MatrixSurface::setEnabled does: the revision stays, S and T move down.
    const std::uint64_t revision = matrix.revision();
    matrix.connection(1)->enabled = false;
    rig.publish(matrix);
    KEEL_CHECK_EQ(matrix.revision(), revision);
    adoptionTick();
    const float disabled1 = p1;
    second();
    // 3. The source before them removed: every source index moves down, their identities stay.
    KEEL_REQUIRE(matrix.removeSource(spare));
    m0 = 0;
    rig.publish(matrix);
    adoptionTick();
    const float removed1 = p1;
    second();
    // 4. S's source changed kind in place (a controller at 0): S starts from zero, T keeps its state.
    matrix.source(m0)->kind = SourceKind::Controller;
    matrix.source(m0)->controller = 1;
    rig.publish(matrix);
    adoptionTick();
    const float kind1 = p1;

    std::printf("    at the adoption tick: N added below S %.7f (one step %.7f), S + new T %.7f (%.7f); N disabled in place "
                "%.7f; a source removed %.7f (steady 0.65); S's source a controller %.7f (T alone 0.15)\n",
                static_cast<double>(shift0), static_cast<double>(firstStep(0.3)), static_cast<double>(shift1), static_cast<double>(0.5f + firstStep(0.15)), static_cast<double>(disabled1), static_cast<double>(removed1), static_cast<double>(kind1));
    KEEL_CHECK_NEAR(shift0, firstStep(0.3), 1e-6f);
    KEEL_CHECK_NEAR(shift1, 0.5f + firstStep(0.15), 1e-4f);
    KEEL_CHECK_NEAR(disabled1, 0.65f, 1e-4f);
    KEEL_CHECK_NEAR(removed1, 0.65f, 1e-4f);
    KEEL_CHECK_NEAR(kind1, 0.15f, 1e-4f);
}

KEEL_TEST(mod_per_voice_sources_sum_per_voice) {
    Rig rig(4, 3);
    Matrix matrix;
    const std::uint32_t env = matrix.addSource(SourceSpec::envelope("Env", 0.01f, 0.05f, 0.5f, 0.02f)).value(); // 15 attack ticks
    const std::uint32_t vel = matrix.addSource(SourceSpec::note("Vel", NoteValue::Velocity)).value();
    const std::uint32_t rnd = matrix.addSource(SourceSpec::random("Rnd", 0.0f, 9, Scope::PerVoice)).value();
    const std::uint32_t key = matrix.addSource(SourceSpec::note("Key", NoteValue::Key)).value();
    KEEL_REQUIRE(matrix.addConnection(Connection{env, 0, 0.5f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    KEEL_REQUIRE(matrix.addConnection(Connection{vel, 0, 0.5f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    KEEL_REQUIRE(matrix.addConnection(Connection{rnd, 1, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    KEEL_REQUIRE(matrix.addConnection(Connection{key, 3, 500.0f / 1000.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok()); // plain-domain destination: depth in plain units would be off; see below
    rig.publish(matrix);
    rig.runtime.beginBlock();
    VoiceSlot v0;
    v0.active = true;
    v0.gate = true;
    v0.velocity = 0.2f;
    v0.key = 60.0f;
    v0.sequence = 1;
    VoiceSlot v1 = v0;
    v1.velocity = 0.8f;
    v1.key = 72.0f;
    v1.sequence = 2;
    rig.voices[0] = v0;
    rig.voices[1] = v1;
    rig.runtime.noteOn(0, v0);
    rig.runtime.noteOn(1, v1);
    rig.runtime.endBlock();

    rig.block(0, 32); // one tick
    // Envelope attack after one tick: 1/15 of the way; velocities differ per voice.
    KEEL_CHECK_NEAR(rig.runtime.voiceSource(env, 0), 1.0f / 15.0f, 1e-4f);
    KEEL_CHECK_NEAR(rig.runtime.voiceModulation(0, 0), 0.5f * (1.0f / 15.0f) + 0.5f * 0.2f, 1e-4f);
    KEEL_CHECK_NEAR(rig.runtime.voiceModulation(0, 1), 0.5f * (1.0f / 15.0f) + 0.5f * 0.8f, 1e-4f);
    KEEL_CHECK_EQ(rig.runtime.voiceModulation(0, 2), 0.0f); // idle voice
    KEEL_CHECK_EQ(rig.runtime.voiceModulation(2, 0), 0.0f); // no per-voice destination
    KEEL_CHECK_NEAR(rig.pipeline.lane(0).at(0), 0.5f, 1e-6f); // the global lane carries no per-voice sum
    // Per-note random values: in [0, 1), different per note, the same for the same note sequence.
    const float r0 = rig.runtime.voiceModulation(1, 0);
    const float r1 = rig.runtime.voiceModulation(1, 1);
    KEEL_CHECK(r0 >= 0.0f && r0 < 1.0f && r1 >= 0.0f && r1 < 1.0f);
    KEEL_CHECK(r0 != r1);
    {
        Rig again(4, 3);
        again.publish(matrix);
        again.runtime.beginBlock();
        again.voices[0] = v1; // the same sequence number on another slot draws the same value
        again.runtime.noteOn(0, v1);
        again.runtime.endBlock();
        again.block(0, 32);
        KEEL_CHECK_EQ(again.runtime.voiceModulation(1, 0), r1);
    }
    // applyVoice: normalized parameters go through the mapping, ModulatePlain ones add plain.
    const params::Spec& a = table().at(0);
    KEEL_CHECK_NEAR(rig.runtime.applyVoice(a, 0, 1, 0.5f), 0.5f + rig.runtime.voiceModulation(0, 1), 1e-6f);
    KEEL_CHECK_NEAR(rig.runtime.applyVoice(a, 0, 1, 0.9f), 1.0f, 1e-6f); // clamped
    const params::Spec& hz = table().at(3);
    KEEL_CHECK_NEAR(rig.runtime.applyVoice(hz, 3, 1, 600.0f), 600.0f + 0.5f * (72.0f / 127.0f), 1e-4f);
    KEEL_CHECK_NEAR(rig.runtime.applyVoice(hz, 3, 2, 600.0f), 600.0f, 1e-6f);

    // Sixteen more ticks: the attack completes and decays toward the sustain level.
    rig.block(32, 512);
    KEEL_CHECK(rig.runtime.voiceSource(env, 0) > 0.5f && rig.runtime.voiceSource(env, 0) <= 1.0f);
    KEEL_CHECK(rig.runtime.voiceEnvelopeActive(env, 0));
    // Note off: the release runs to idle even after the voice slot is marked inactive.
    rig.runtime.noteOff(0);
    rig.voices[0].active = false;
    rig.voices[0].gate = false;
    rig.block(544, 512);
    rig.block(1056, 512);
    KEEL_CHECK_FALSE(rig.runtime.voiceEnvelopeActive(env, 0));
    KEEL_CHECK_EQ(rig.runtime.voiceSource(env, 0), 0.0f);
    KEEL_CHECK(rig.runtime.voiceEnvelopeActive(env, 1));
    KEEL_CHECK_EQ(rig.runtime.voiceModulation(0, 0), 0.0f);
    rig.runtime.noteOff(1);
    rig.runtime.noteOff(1); // a second note off is ignored
}

KEEL_TEST(mod_controllers_random_and_global_envelope) {
    Rig rig(2, 5);
    Matrix matrix;
    const std::uint32_t wheel = matrix.addSource(SourceSpec::controllerSource("Wheel", 1)).value();
    const std::uint32_t bend = matrix.addSource(SourceSpec::controllerSource("Bend", kControllerPitchBend)).value();
    const std::uint32_t hold = matrix.addSource(SourceSpec::random("Hold", 100.0f, 1)).value();
    const std::uint32_t env = matrix.addSource(SourceSpec::envelope("Env", 0.001f, 0.001f, 1.0f, 0.001f, Scope::Global)).value();
    KEEL_REQUIRE(matrix.addConnection(Connection{wheel, 0, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    KEEL_REQUIRE(matrix.addConnection(Connection{bend, 1, 1.0f, Polarity::Bipolar, Curve::Linear, 0.0f, true}).ok());
    KEEL_REQUIRE(matrix.addConnection(Connection{env, 1, 0.25f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    rig.publish(matrix);
    rig.block(0, 32);
    KEEL_CHECK_NEAR(rig.runtime.sourceValue(wheel), 0.0f, 1e-6f);
    KEEL_CHECK_NEAR(rig.runtime.sourceValue(bend), 0.5f, 1e-6f); // centred
    KEEL_CHECK_NEAR(rig.pipeline.lane(1).at(0), 0.0f, 1e-6f);   // bipolar bend at centre adds nothing
    rig.runtime.controller(1, 0.6f);
    rig.runtime.controller(kControllerPitchBend, 1.0f);
    rig.runtime.controller(500, 1.0f); // out of range: ignored
    rig.block(32, 32);
    KEEL_CHECK_NEAR(rig.pipeline.lane(0).at(0), 1.0f, 1e-5f); // 0.5 + 0.6, clamped to the range
    KEEL_CHECK_NEAR(rig.pipeline.lane(1).at(0), 1.0f, 1e-5f); // +1 bipolar, clamped
    // Sample and hold at 100 Hz: the value changes every 480 frames (15 ticks) and is
    // reproducible from the seed alone.
    std::vector<float> values;
    for (int b = 0; b < 3; ++b) {
        rig.block(64 + 512 * b, 512, [&](const params::Tick&) noexcept { values.push_back(rig.runtime.sourceValue(hold)); });
    }
    std::uint32_t changes = 0;
    for (std::size_t i = 1; i < values.size(); ++i) {
        changes += values[i] != values[i - 1] ? 1u : 0u;
        KEEL_CHECK(values[i] >= 0.0f && values[i] < 1.0f);
    }
    KEEL_CHECK(changes >= 2 && changes <= 4);
    {
        Rig same(2, 5);
        same.publish(matrix);
        same.block(0, 32);
        same.block(32, 32);
        std::vector<float> again;
        for (int b = 0; b < 3; ++b) {
            same.block(64 + 512 * b, 512, [&](const params::Tick&) noexcept { again.push_back(same.runtime.sourceValue(hold)); });
        }
        KEEL_REQUIRE_EQ(again.size(), values.size());
        for (std::size_t i = 0; i < values.size(); ++i) {
            KEEL_CHECK_EQ(again[i], values[i]);
        }
        Rig other(2, 6);
        other.publish(matrix);
        other.block(0, 32);
        other.block(32, 32);
        std::vector<float> different;
        for (int b = 0; b < 3; ++b) {
            other.block(64 + 512 * b, 512, [&](const params::Tick&) noexcept { different.push_back(other.runtime.sourceValue(hold)); });
        }
        bool differs = false;
        for (std::size_t i = 0; i < values.size(); ++i) {
            differs = differs || different[i] != values[i];
        }
        KEEL_CHECK(differs);
    }
    // The global envelope gates on the first note and off with the last.
    VoiceSlot slot;
    slot.active = true;
    slot.gate = true;
    slot.sequence = 1;
    rig.runtime.noteOn(0, slot);
    rig.runtime.noteOn(1, slot);
    rig.block(2048, 256);
    KEEL_CHECK(rig.runtime.sourceValue(env) > 0.9f);
    rig.runtime.noteOff(0);
    rig.block(2304, 32);
    KEEL_CHECK(rig.runtime.sourceValue(env) > 0.9f); // one voice still held
    rig.runtime.noteOff(1);
    rig.block(2336, 512);
    KEEL_CHECK_EQ(rig.runtime.sourceValue(env), 0.0f);
}

KEEL_TEST(mod_same_revision_plan_swaps_rebuild_voice_terms_and_depths) {
    for (bool scalar : {false, true}) {
        Rig rig(8);
        rig.runtime.setBatching(!scalar);
        Matrix first;
        const auto velocity = first.addSource(SourceSpec::note("Velocity", NoteValue::Velocity));
        KEEL_REQUIRE(velocity.ok());
        KEEL_REQUIRE(first.addConnection(Connection{velocity.value(), 0, 0.2f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
        state::Tree one;
        first.save(one);
        KEEL_REQUIRE(first.addConnection(Connection{velocity.value(), 1, 0.6f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
        state::Tree two;
        first.save(two);
        Matrix a, b;
        KEEL_REQUIRE(a.load(one).ok() && b.load(two).ok());
        KEEL_CHECK_EQ(a.revision(), b.revision());
        for (std::uint32_t voice = 0; voice < 8; ++voice) {
            rig.voices[voice] = soundingSlot(0, voice + 1);
            rig.voices[voice].velocity = 0.75f;
        }
        rig.publish(a);
        rig.block(0, 32);
        KEEL_CHECK_NEAR(rig.runtime.voiceModulation(0, 0), 0.15f, 1e-6f);
        rig.publish(b);
        KEEL_CHECK_REALTIME_SAFE("same revision voice plan adoption", [&] { rig.block(32, 32); });
        for (std::uint32_t voice = 0; voice < 8; ++voice) {
            KEEL_CHECK_NEAR(rig.runtime.voiceModulation(0, voice), 0.15f, 1e-6f);
            KEEL_CHECK_NEAR(rig.runtime.voiceModulation(1, voice), 0.45f, 1e-6f);
        }
        const auto revision = b.revision();
        b.connection(1)->depth = -0.4f;
        KEEL_CHECK_EQ(b.revision(), revision);
        rig.publish(b);
        rig.block(64, 32);
        KEEL_CHECK_NEAR(rig.runtime.voiceModulation(1, 0), -0.3f, 1e-6f);
        rig.publish(a);
        rig.block(96, 32);
        KEEL_CHECK_EQ(rig.runtime.voiceModulation(1, 0), 0.0f);
    }
}

KEEL_TEST(mod_plans_swap_at_block_boundaries_and_persist) {
    Rig rig;
    Matrix matrix;
    const std::uint32_t macro = matrix.addSource(SourceSpec::macroSource("Macro", 2)).value();
    KEEL_REQUIRE(matrix.addConnection(Connection{macro, 0, 0.5f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    rig.runtime.setMacro(2, 1.0f);
    rig.block(0, 32); // no plan yet: nothing happens
    KEEL_CHECK(rig.runtime.plan() == nullptr);
    KEEL_CHECK_NEAR(rig.pipeline.lane(0).at(0), 0.5f, 1e-6f);
    rig.publish(matrix);
    rig.block(32, 32);
    KEEL_CHECK(rig.runtime.plan() != nullptr);
    KEEL_CHECK_NEAR(rig.pipeline.lane(0).at(0), 1.0f, 1e-6f);
    KEEL_REQUIRE(matrix.connection(0) != nullptr);
    matrix.connection(0)->depth = -0.25f;
    rig.publish(matrix);
    KEEL_CHECK_NEAR(rig.pipeline.lane(0).at(0), 1.0f, 1e-6f); // not adopted until the next block
    rig.block(64, 32);
    KEEL_CHECK_NEAR(rig.pipeline.lane(0).at(0), 0.25f, 1e-6f);
    KEEL_CHECK_EQ(rig.runtime.adoptions(), std::uint64_t{2});
    KEEL_CHECK_EQ(rig.runtime.reclaim(), 1u); // the first plan, finished with
    KEEL_CHECK_EQ(rig.runtime.reclaim(), 0u);
    // A pending plan replaced before adoption comes back to the publisher.
    auto p1 = matrix.compile(rig.nrt, table(), PlanConfig{48000.0, 32});
    auto p2 = matrix.compile(rig.nrt, table(), PlanConfig{48000.0, 32});
    KEEL_REQUIRE(p1.ok() && p2.ok());
    Plan* first = p1.value().get();
    KEEL_CHECK(rig.runtime.publish(std::move(p1.value())) == nullptr);
    std::unique_ptr<Plan> replaced = rig.runtime.publish(std::move(p2.value()));
    KEEL_CHECK(replaced.get() == first);

    // Persistence round trip.
    KEEL_REQUIRE(matrix.addSource(SourceSpec::lfo("Wobble", LfoShape::SampleHold, 4.0f, Scope::PerVoice)).ok());
    KEEL_REQUIRE(matrix.addConnection(Connection{1, 3, 0.75f, Polarity::Bipolar, Curve::Cubed, 12.5f, false}).ok());
    state::Tree tree;
    matrix.save(tree);
    Matrix loaded;
    KEEL_REQUIRE(loaded.load(tree).ok());
    KEEL_REQUIRE_EQ(loaded.sources().size(), matrix.sources().size());
    KEEL_REQUIRE_EQ(loaded.connections().size(), matrix.connections().size());
    KEEL_CHECK(loaded.sources()[1].kind == SourceKind::Lfo);
    KEEL_CHECK(loaded.sources()[1].shape == LfoShape::SampleHold);
    KEEL_CHECK(loaded.sources()[1].scope == Scope::PerVoice);
    KEEL_CHECK_EQ(loaded.sources()[1].name, std::string("Wobble"));
    KEEL_CHECK_NEAR(loaded.sources()[1].rateHz, 4.0f, 1e-6f);
    KEEL_CHECK_EQ(loaded.sources()[0].macro, 2u);
    KEEL_CHECK_NEAR(loaded.connections()[1].depth, 0.75f, 1e-6f);
    KEEL_CHECK(loaded.connections()[1].polarity == Polarity::Bipolar);
    KEEL_CHECK(loaded.connections()[1].curve == Curve::Cubed);
    KEEL_CHECK_NEAR(loaded.connections()[1].smoothingMs, 12.5f, 1e-6f);
    KEEL_CHECK_FALSE(loaded.connections()[1].enabled);
    KEEL_CHECK_EQ(loaded.connections()[1].destination, 3u);
    state::Tree corrupt;
    corrupt.child("sources").set("count", std::int64_t{1000});
    KEEL_CHECK(!loaded.load(corrupt).ok());
    state::Tree dangling;
    dangling.child("connections").set("count", std::int64_t{1});
    dangling.child("connections").child("0").set("source", std::int64_t{4});
    KEEL_CHECK(!loaded.load(dangling).ok());
    state::Tree empty;
    KEEL_REQUIRE(loaded.load(empty).ok());
    KEEL_CHECK(loaded.sources().empty());
}

KEEL_TEST(mod_mseg_holds_at_the_sustain_point_and_releases_from_its_level) {
    // Ticks are 32 frames at 48 kHz: 15 ticks are 10 ms. Attack 15 ticks to 1, decay 15 ticks to
    // the sustain point at 0.5, release 30 ticks to 0. Like the ADSR, tick k sits k + 1 steps in.
    Rig rig(2, 3);
    Matrix matrix;
    const std::vector<MsegPoint> points = {{0.0f, 0.0f}, {0.01f, 1.0f}, {0.02f, 0.5f}, {0.04f, 0.0f}};
    SourceSpec spec = SourceSpec::mseg("Env", points);
    spec.sustainPoint = 2;
    const std::uint32_t env = matrix.addSource(spec).value();
    SourceSpec global = SourceSpec::mseg("Global", points, Scope::Global);
    global.sustainPoint = 2;
    global.releaseFromLevel = false;
    const std::uint32_t shared = matrix.addSource(global).value();
    KEEL_REQUIRE(matrix.addConnection(Connection{env, 0, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    KEEL_REQUIRE(matrix.addConnection(Connection{shared, 1, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    rig.publish(matrix);
    KEEL_REQUIRE(rig.compiled);
    rig.runtime.beginBlock();
    VoiceSlot slot;
    slot.active = true;
    slot.gate = true;
    slot.sequence = 1;
    rig.voices[0] = slot;
    rig.voices[1] = slot;
    rig.voices[1].sequence = 2;
    rig.runtime.noteOn(0, rig.voices[0]);
    rig.runtime.noteOn(1, rig.voices[1]);
    rig.runtime.noteOff(0, 45); // released at tick 45, from the sustain level
    rig.runtime.noteOff(1, 8);  // released during the attack, from its level then
    rig.runtime.endBlock();
    std::vector<float> v0;
    std::vector<float> v1;
    std::vector<float> g;
    std::vector<float> sum0;
    auto capture = [&](const params::Tick&) noexcept {
        v0.push_back(rig.runtime.voiceSource(env, 0));
        v1.push_back(rig.runtime.voiceSource(env, 1));
        g.push_back(rig.runtime.sourceValue(shared));
        sum0.push_back(rig.runtime.voiceModulation(0, 0));
    };
    for (int b = 0; b < 5; ++b) { // 16 ticks per block: ticks 0..79
        if (b == 3) {
            rig.voices[1].startTick = 48; // the second voice starts a new note at tick 48
            rig.runtime.noteOn(1, rig.voices[1]);
        }
        if (b == 4) {
            rig.runtime.noteOff(1, 72); // stolen at tick 72: the pending release is void, the envelope retriggers from its level
            rig.voices[1].startTick = 72;
            rig.runtime.noteOn(1, rig.voices[1]);
        }
        rig.block(512 * b, 512, capture);
    }
    KEEL_REQUIRE_EQ(v0.size(), std::size_t{80});
    const float tolerance = 2.0e-3f;
    KEEL_CHECK_NEAR(v0[0], 1.0f / 15.0f, tolerance);
    KEEL_CHECK_NEAR(v0[14], 1.0f, tolerance);
    KEEL_CHECK_NEAR(v0[29], 0.5f, tolerance);
    KEEL_CHECK_NEAR(v0[44], 0.5f, tolerance); // held
    KEEL_CHECK_NEAR(sum0[14], 1.0f, tolerance);
    KEEL_CHECK_NEAR(v0[45], 0.5f - 0.5f / 30.0f, tolerance); // the first release step
    KEEL_CHECK_NEAR(v0[59], 0.25f, tolerance);
    KEEL_CHECK_NEAR(v0[74], 0.0f, tolerance);
    KEEL_CHECK_FALSE(rig.runtime.voiceEnvelopeActive(env, 0));
    KEEL_CHECK_EQ(v0[79], 0.0f);
    // Voice 1: released at tick 8 from 8/15, the release segment runs from there to 0 in 30 ticks.
    KEEL_CHECK_NEAR(v1[7], 8.0f / 15.0f, tolerance);
    KEEL_CHECK_NEAR(v1[8], (8.0f / 15.0f) * (1.0f - 1.0f / 30.0f), tolerance);
    KEEL_CHECK_NEAR(v1[22], 4.0f / 15.0f, tolerance);
    KEEL_CHECK_NEAR(v1[37], 0.0f, tolerance);
    KEEL_CHECK_EQ(v1[47], 0.0f); // idle
    // A new note restarts from the first point; a steal at tick 72 retriggers from the level then.
    KEEL_CHECK_NEAR(v1[48], 1.0f / 15.0f, tolerance);
    KEEL_CHECK_NEAR(v1[62], 1.0f, tolerance);
    KEEL_CHECK_NEAR(v1[71], 0.7f, tolerance);
    KEEL_CHECK_NEAR(v1[72], 0.7f + 0.3f / 15.0f, tolerance);
    KEEL_CHECK_NEAR(v1[79], 0.7f + 0.3f * 8.0f / 15.0f, tolerance);
    KEEL_CHECK(rig.runtime.voiceEnvelopeActive(env, 1));
    // The global envelope was released before the first tick (the last note off) with
    // releaseFromLevel off: the release starts at the sustain point's level, not the level then.
    KEEL_CHECK_NEAR(g[0], 0.5f - 0.5f / 30.0f, tolerance);
    KEEL_CHECK_NEAR(g[14], 0.25f, tolerance);
    KEEL_CHECK_NEAR(g[29], 0.0f, tolerance);
    KEEL_CHECK_EQ(g[40], 0.0f);
    KEEL_CHECK_NEAR(g[48], 1.0f / 15.0f, tolerance); // gated on again by the note at tick 48
    KEEL_CHECK_NEAR(g[63], 1.0f - 0.5f / 15.0f, tolerance);
    // Before the last block the last note went off and a new one on: the global envelope was
    // released and gated again at once, so tick 64 retriggers it from the level it had.
    KEEL_CHECK_NEAR(g[64], g[63] + (1.0f - g[63]) / 15.0f, tolerance);
    KEEL_CHECK_NEAR(rig.pipeline.lane(1).at(0), g[64], 1e-6f); // depth 1, unipolar: the lane is the value
    KEEL_CHECK_NEAR(rig.pipeline.lane(1).at(511), g[79], 1e-6f);
}

KEEL_TEST(mod_mseg_loops_while_held_and_bends_its_segments) {
    Rig rig(1, 3);
    Matrix matrix;
    SourceSpec loop = SourceSpec::mseg("Loop", {{0.0f, 0.0f}, {0.01f, 1.0f}, {0.02f, 0.0f}, {0.03f, 0.5f}});
    loop.loopStart = 0;
    loop.loopEnd = 2;
    const std::uint32_t looped = matrix.addSource(loop).value();
    // A fast start (bend +1) up, a slow start (bend -1) down, no sustain: one shot.
    const std::uint32_t bent = matrix.addSource(SourceSpec::mseg("Bent", {{0.0f, 0.0f}, {0.01f, 1.0f, 1.0f}, {0.02f, 0.0f, -1.0f}})).value();
    KEEL_REQUIRE(matrix.addConnection(Connection{looped, 0, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    rig.publish(matrix);
    KEEL_REQUIRE(rig.compiled);
    rig.runtime.beginBlock();
    rig.voices[0].active = true;
    rig.voices[0].gate = true;
    rig.voices[0].sequence = 1;
    rig.runtime.noteOn(0, rig.voices[0]);
    rig.runtime.noteOff(0, 45);
    rig.runtime.endBlock();
    std::vector<float> l;
    std::vector<float> f;
    auto capture = [&](const params::Tick&) noexcept {
        l.push_back(rig.runtime.voiceSource(looped, 0));
        f.push_back(rig.runtime.voiceSource(bent, 0));
    };
    for (int b = 0; b < 4; ++b) {
        rig.block(512 * b, 512, capture);
    }
    const float tolerance = 2.0e-3f;
    KEEL_CHECK_NEAR(l[14], 1.0f, tolerance);
    KEEL_CHECK_NEAR(l[29], 0.0f, tolerance); // wrapped to the loop start
    KEEL_CHECK_NEAR(l[44], 1.0f, tolerance);
    KEEL_CHECK_NEAR(l[45], 1.0f - 0.5f / 15.0f, tolerance); // released from the loop end, from its level
    KEEL_CHECK_NEAR(l[59], 0.5f, tolerance);
    KEEL_CHECK_FALSE(rig.runtime.voiceEnvelopeActive(looped, 0));
    KEEL_CHECK_NEAR(f[4], std::pow(1.0f / 3.0f, 0.25f), tolerance);
    KEEL_CHECK_NEAR(f[9], std::pow(2.0f / 3.0f, 0.25f), tolerance);
    KEEL_CHECK_NEAR(f[14], 1.0f, tolerance);
    KEEL_CHECK_NEAR(f[19], 1.0f - std::pow(1.0f / 3.0f, 4.0f), tolerance);
    KEEL_CHECK_NEAR(f[24], 1.0f - std::pow(2.0f / 3.0f, 4.0f), tolerance);
    KEEL_CHECK_NEAR(f[29], 0.0f, tolerance);
    KEEL_CHECK_EQ(f[44], 0.0f); // done, still active until the release lets it go
    KEEL_CHECK_FALSE(rig.runtime.voiceEnvelopeActive(bent, 0));
    KEEL_CHECK_FALSE(sourceBipolar(matrix.sources()[looped]));
}

KEEL_TEST(mod_follower_tracks_fed_audio_independently_of_the_block_plan) {
    // Bursts of a sine at 0.5 for 300 frames, silence for 300 frames.
    std::vector<float> signal(2048);
    for (std::size_t i = 0; i < signal.size(); ++i) {
        signal[i] = (i / 300) % 2 == 1 ? 0.5f * std::sin(static_cast<float>(i) * 0.3f) : 0.0f;
    }
    const std::vector<std::pair<std::int64_t, base::Frames>> plans[2] = {
        {{0, 512}, {512, 512}, {1024, 512}, {1536, 512}},
        {{0, 100}, {100, 28}, {128, 1}, {129, 383}, {512, 300}, {812, 212}, {1024, 512}, {1536, 512}},
    };
    std::vector<float> whole;
    std::vector<float> pieces;
    for (int variant = 0; variant < 2; ++variant) {
        Rig rig(1, 2);
        Matrix matrix;
        const std::uint32_t follower = matrix.addSource(SourceSpec::follower("Follow", FollowerMode::Peak, 1.0f, 2.0f, -60.0f)).value();
        KEEL_REQUIRE(matrix.addConnection(Connection{follower, 0, 0.5f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
        rig.publish(matrix);
        KEEL_REQUIRE(rig.compiled);
        std::vector<float>& record = variant == 0 ? whole : pieces;
        auto capture = [&](const params::Tick&) noexcept {
            record.push_back(rig.runtime.sourceValue(follower));
            record.push_back(rig.pipeline.modulation().value(0));
        };
        rig.feedSource = follower;
        for (const auto& [start, frames] : plans[variant]) {
            rig.feed = std::span<const float>(signal).subspan(static_cast<std::size_t>(start), frames);
            rig.block(start, frames, capture);
        }
    }
    KEEL_REQUIRE_EQ(whole.size(), std::size_t{128}); // 64 ticks × 2
    KEEL_REQUIRE_EQ(pieces.size(), whole.size());
    for (std::size_t i = 0; i < whole.size(); ++i) {
        KEEL_CHECK_EQ(whole[i], pieces[i]); // bit-identical
    }
    KEEL_CHECK_EQ(whole[2 * 8], 0.0f);       // frame 256: silence so far, -60 dB floor
    KEEL_CHECK(whole[2 * 16] > 0.8f);         // frame 512: inside the first burst (-6 dB is 0.9)
    KEEL_CHECK(whole[2 * 28] < whole[2 * 16] - 0.2f && whole[2 * 28] > 0.1f); // 6 ms after it, releasing
    KEEL_CHECK_NEAR(whole[2 * 16 + 1], 0.5f * whole[2 * 16], 1e-6f);

    // RMS with a linear output: a sine at 0.5 settles near 0.354; an unfed block keeps the level.
    Rig rig(1, 2);
    Matrix matrix;
    const std::uint32_t rms = matrix.addSource(SourceSpec::follower("Rms", FollowerMode::Rms, 50.0f, 50.0f, 0.0f)).value();
    KEEL_REQUIRE(matrix.addConnection(Connection{rms, 0, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    rig.publish(matrix);
    KEEL_REQUIRE(rig.compiled);
    std::vector<float> sine(512 * 94);
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = 0.5f * std::sin(2.0f * kPi * 100.0f * static_cast<float>(i) / 48000.0f);
    }
    rig.feedSource = rms;
    for (std::size_t b = 0; b < 94; ++b) {
        rig.feed = std::span<const float>(sine).subspan(512 * b, 512);
        rig.block(static_cast<std::int64_t>(512 * b), 512);
    }
    const float settled = rig.runtime.sourceValue(rms);
    KEEL_CHECK_NEAR(settled, 0.3536f, 0.01f);
    KEEL_CHECK_NEAR(rig.pipeline.lane(0).at(511), std::min(1.0f, 0.5f + settled), 1e-5f);
    rig.feedSource = Matrix::kMaxSources;
    rig.block(512 * 94, 512); // the samples after the last tick landed at endBlock: a small step
    const float held = rig.runtime.sourceValue(rms);
    KEEL_CHECK_NEAR(held, settled, 0.005f);
    rig.block(512 * 95, 512);
    KEEL_CHECK_EQ(rig.runtime.sourceValue(rms), held); // nothing fed, nothing moves
    KEEL_CHECK(matrix.sources()[rms].scope == Scope::Global);
}

KEEL_TEST(mod_a_follower_recovers_from_samples_that_are_not_finite) {
    // One NaN in a follower's feed - a host's uninitialised sidechain buffer, a broken plug-in upstream
    // - made its detector NaN for good, and every parameter it feeds sat at the bottom of its range
    // until reset() (found by reading, 2026-11-12). In both modes: followers are fed the same sine, one
    // of them with a NaN and both infinities dropped into one block, which count as silence: it is a
    // number at every tick and back beside the clean one within ten release times. A third is fed a
    // sample of 3e30, whose square is past what a float holds: it is bounded, and stays a number.
    std::vector<float> sine(512 * 40);
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = 0.5f * std::sin(2.0f * kPi * 100.0f * static_cast<float>(i) / 48000.0f);
    }
    std::vector<float> dirty = sine;
    dirty[512 * 3 + 7] = std::numeric_limits<float>::quiet_NaN();
    dirty[512 * 3 + 100] = std::numeric_limits<float>::infinity();
    dirty[512 * 3 + 200] = -std::numeric_limits<float>::infinity();
    std::vector<float> huge = sine;
    huge[512 * 3 + 300] = 3.0e30f;
    for (const FollowerMode mode : {FollowerMode::Peak, FollowerMode::Rms}) {
        float settled[3] = {0.0f, 0.0f, 0.0f};
        std::size_t notNumbers = 0;
        float worstAfter = 0.0f;
        std::vector<float> clean;
        for (int variant = 0; variant < 3; ++variant) {
            Rig rig(1, 2);
            Matrix matrix;
            const std::uint32_t follower = matrix.addSource(SourceSpec::follower("Follow", mode, 5.0f, 20.0f, 0.0f)).value();
            KEEL_REQUIRE(matrix.addConnection(Connection{follower, 0, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
            rig.publish(matrix);
            KEEL_REQUIRE(rig.compiled);
            const std::vector<float>& signal = variant == 0 ? sine : (variant == 1 ? dirty : huge);
            std::size_t index = 0;
            auto capture = [&](const params::Tick&) noexcept {
                const float value = rig.runtime.sourceValue(follower);
                const float lane = rig.pipeline.modulation().value(0);
                if (variant == 0) {
                    clean.push_back(value);
                } else {
                    notNumbers += (value == value && lane == lane) ? 0u : 1u;
                    // From 200 ms after the bad block (ten release times) the two agree again.
                    if (variant == 1 && index < clean.size() && index >= 16u * 22u) {
                        worstAfter = std::max(worstAfter, std::fabs(value - clean[index]));
                    }
                }
                ++index;
            };
            rig.feedSource = follower;
            for (std::size_t b = 0; b < 40; ++b) {
                rig.feed = std::span<const float>(signal).subspan(512 * b, 512);
                rig.block(static_cast<std::int64_t>(512 * b), 512, capture);
            }
            settled[variant] = rig.runtime.sourceValue(follower);
        }
        KEEL_CHECK_EQ(notNumbers, std::size_t{0});
        KEEL_CHECK(settled[1] == settled[1]);
        KEEL_CHECK(settled[2] == settled[2]);
        KEEL_CHECK(settled[0] > 0.2f);
        KEEL_CHECK_NEAR(settled[1], settled[0], 1.0e-3f);
        KEEL_CHECK(worstAfter < 1.0e-3f);
        std::printf("    %s follower: settles at %.4f; at %.4f after a NaN and two infinities; reads %.4f at the end, 380 ms after 3e30; %zu tick(s) not a number\n",
                    mode == FollowerMode::Peak ? "peak" : "rms", static_cast<double>(settled[0]), static_cast<double>(settled[1]),
                    static_cast<double>(settled[2]), notNumbers);
    }
}

KEEL_TEST(mod_math_sources_combine_earlier_sources) {
    Rig rig(2, 4);
    Matrix matrix;
    const std::uint32_t a = matrix.addSource(SourceSpec::macroSource("A", 0)).value();
    const std::uint32_t b = matrix.addSource(SourceSpec::macroSource("B", 1)).value();
    const std::uint32_t add = matrix.addSource(SourceSpec::math("Add", MathOp::Add, a, b)).value();
    const std::uint32_t sub = matrix.addSource(SourceSpec::math("Sub", MathOp::Subtract, a, b)).value();
    const std::uint32_t mul = matrix.addSource(SourceSpec::math("Mul", MathOp::Multiply, a, b)).value();
    const std::uint32_t mn = matrix.addSource(SourceSpec::math("Min", MathOp::Min, a, b)).value();
    const std::uint32_t mx = matrix.addSource(SourceSpec::math("Max", MathOp::Max, a, b)).value();
    const std::uint32_t diff = matrix.addSource(SourceSpec::math("Diff", MathOp::Difference, b, a)).value();
    const std::uint32_t avg = matrix.addSource(SourceSpec::math("Avg", MathOp::Average, a, b)).value();
    const std::uint32_t inv = matrix.addSource(SourceSpec::math("Inv", MathOp::Invert, a, a)).value();
    const std::uint32_t lfo = matrix.addSource(SourceSpec::lfo("Square", LfoShape::Square, 0.0f)).value(); // +1 at phase 0
    const std::uint32_t scaled = matrix.addSource(SourceSpec::math("Scaled", MathOp::Multiply, lfo, a)).value();
    const std::uint32_t flipped = matrix.addSource(SourceSpec::math("Flipped", MathOp::Invert, lfo, lfo)).value();
    const std::uint32_t chained = matrix.addSource(SourceSpec::math("Chained", MathOp::Average, add, inv)).value();
    const std::uint32_t vel = matrix.addSource(SourceSpec::note("Vel", NoteValue::Velocity)).value();
    const std::uint32_t perVoice = matrix.addSource(SourceSpec::math("VelA", MathOp::Multiply, vel, a, Scope::PerVoice)).value();
    KEEL_CHECK(!matrix.addSource(SourceSpec::math("Bad", MathOp::Add, 99, a)).ok());
    KEEL_CHECK(!matrix.addSource(SourceSpec::math("Self", MathOp::Add, a, static_cast<std::uint32_t>(matrix.sources().size()))).ok());
    KEEL_CHECK(sourceBipolar(matrix.sources()[scaled]));
    KEEL_CHECK(sourceBipolar(matrix.sources()[flipped]));
    KEEL_CHECK_FALSE(sourceBipolar(matrix.sources()[add]));
    KEEL_CHECK_FALSE(sourceBipolar(matrix.sources()[perVoice]));
    KEEL_REQUIRE(matrix.addConnection(Connection{scaled, 0, 0.5f, Polarity::Bipolar, Curve::Linear, 0.0f, true}).ok());
    KEEL_REQUIRE(matrix.addConnection(Connection{perVoice, 1, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    rig.publish(matrix);
    KEEL_REQUIRE(rig.compiled);
    rig.runtime.setMacro(0, 0.75f);
    rig.runtime.setMacro(1, 0.5f);
    rig.runtime.beginBlock();
    VoiceSlot v0;
    v0.active = true;
    v0.gate = true;
    v0.velocity = 0.2f;
    v0.sequence = 1;
    VoiceSlot v1 = v0;
    v1.velocity = 0.8f;
    v1.sequence = 2;
    rig.voices[0] = v0;
    rig.voices[1] = v1;
    rig.runtime.noteOn(0, v0);
    rig.runtime.noteOn(1, v1);
    rig.runtime.endBlock();
    rig.block(0, 32);
    KEEL_CHECK_NEAR(rig.runtime.sourceValue(add), 1.0f, 1e-6f); // 1.25 clamped to the unipolar range
    KEEL_CHECK_NEAR(rig.runtime.sourceValue(sub), 0.25f, 1e-6f);
    KEEL_CHECK_NEAR(rig.runtime.sourceValue(mul), 0.375f, 1e-6f);
    KEEL_CHECK_NEAR(rig.runtime.sourceValue(mn), 0.5f, 1e-6f);
    KEEL_CHECK_NEAR(rig.runtime.sourceValue(mx), 0.75f, 1e-6f);
    KEEL_CHECK_NEAR(rig.runtime.sourceValue(diff), 0.25f, 1e-6f);
    KEEL_CHECK_NEAR(rig.runtime.sourceValue(avg), 0.625f, 1e-6f);
    KEEL_CHECK_NEAR(rig.runtime.sourceValue(inv), 0.25f, 1e-6f);
    KEEL_CHECK_NEAR(rig.runtime.sourceValue(lfo), 1.0f, 1e-6f);
    KEEL_CHECK_NEAR(rig.runtime.sourceValue(scaled), 0.75f, 1e-6f);
    KEEL_CHECK_NEAR(rig.runtime.sourceValue(flipped), -1.0f, 1e-6f);
    KEEL_CHECK_NEAR(rig.runtime.sourceValue(chained), 0.625f, 1e-6f);
    KEEL_CHECK_NEAR(rig.pipeline.lane(0).at(0), 0.875f, 1e-5f); // 0.5 + 0.5 × 0.75
    KEEL_CHECK_NEAR(rig.runtime.voiceSource(perVoice, 0), 0.15f, 1e-6f);
    KEEL_CHECK_NEAR(rig.runtime.voiceModulation(1, 0), 0.15f, 1e-6f);
    KEEL_CHECK_NEAR(rig.runtime.voiceModulation(1, 1), 0.6f, 1e-6f);
    // A global Math source over a per-voice operand does not compile.
    KEEL_REQUIRE(matrix.addSource(SourceSpec::math("Wrong", MathOp::Add, vel, a)).ok());
    KEEL_CHECK(!matrix.compile(rig.nrt, table(), PlanConfig{48000.0, 32}).ok());
    KEEL_CHECK(matrix.removeSource(static_cast<std::uint32_t>(matrix.sources().size() - 1)));
    KEEL_CHECK(matrix.compile(rig.nrt, table(), PlanConfig{48000.0, 32}).ok());
    // Removing an operand removes the Math sources over it, transitively, and renumbers the rest.
    KEEL_CHECK_EQ(matrix.sources().size(), std::size_t{16});
    KEEL_CHECK(matrix.removeSource(a));
    KEEL_REQUIRE_EQ(matrix.sources().size(), std::size_t{4}); // B, the LFO, Flipped, Vel
    KEEL_CHECK(matrix.sources()[1].kind == SourceKind::Lfo);
    KEEL_CHECK(matrix.sources()[2].kind == SourceKind::Math);
    KEEL_CHECK_EQ(matrix.sources()[2].operandA, 1u); // the LFO moved down
    KEEL_CHECK_EQ(matrix.sources()[2].operandB, 1u);
    KEEL_CHECK(matrix.sources()[3].kind == SourceKind::NoteValue);
    KEEL_CHECK(matrix.connections().empty()); // both read removed sources
    KEEL_CHECK(matrix.compile(rig.nrt, table(), PlanConfig{48000.0, 32}).ok());
}

KEEL_TEST(mod_new_sources_persist_and_validate) {
    Matrix matrix;
    SourceSpec env = SourceSpec::mseg("Env", {{0.0f, 0.0f, 0.0f}, {0.01f, 1.0f, 0.5f}, {0.02f, 0.5f, -0.25f}, {0.04f, 0.0f, 0.0f}});
    env.sustainPoint = 2;
    env.loopStart = 1;
    env.loopEnd = 2;
    env.releaseFromLevel = false;
    const std::uint32_t e = matrix.addSource(env).value();
    const std::uint32_t f = matrix.addSource(SourceSpec::follower("Follow", FollowerMode::Rms, 3.0f, 30.0f, -48.0f)).value();
    const std::uint32_t lfo = matrix.addSource(SourceSpec::lfo("LFO", LfoShape::Saw, 2.0f)).value();
    const std::uint32_t m = matrix.addSource(SourceSpec::math("M", MathOp::Difference, lfo, f)).value();
    KEEL_CHECK_EQ(m, 3u);
    state::Tree tree;
    matrix.save(tree);
    Matrix loaded;
    KEEL_REQUIRE(loaded.load(tree).ok());
    KEEL_REQUIRE_EQ(loaded.sources().size(), std::size_t{4});
    const SourceSpec& le = loaded.sources()[e];
    KEEL_CHECK(le.kind == SourceKind::Mseg);
    KEEL_REQUIRE_EQ(le.points.size(), std::size_t{4});
    KEEL_CHECK_NEAR(le.points[1].time, 0.01f, 1e-7f);
    KEEL_CHECK_NEAR(le.points[1].level, 1.0f, 1e-7f);
    KEEL_CHECK_NEAR(le.points[1].bend, 0.5f, 1e-7f);
    KEEL_CHECK_NEAR(le.points[2].bend, -0.25f, 1e-7f);
    KEEL_CHECK_EQ(le.sustainPoint, 2);
    KEEL_CHECK_EQ(le.loopStart, 1);
    KEEL_CHECK_EQ(le.loopEnd, 2);
    KEEL_CHECK_FALSE(le.releaseFromLevel);
    const SourceSpec& lf = loaded.sources()[f];
    KEEL_CHECK(lf.kind == SourceKind::Follower);
    KEEL_CHECK(lf.followerMode == FollowerMode::Rms);
    KEEL_CHECK(lf.scope == Scope::Global);
    KEEL_CHECK_NEAR(lf.followAttackMs, 3.0f, 1e-7f);
    KEEL_CHECK_NEAR(lf.followReleaseMs, 30.0f, 1e-7f);
    KEEL_CHECK_NEAR(lf.followFloorDb, -48.0f, 1e-7f);
    const SourceSpec& lm = loaded.sources()[m];
    KEEL_CHECK(lm.kind == SourceKind::Math);
    KEEL_CHECK(lm.op == MathOp::Difference);
    KEEL_CHECK_EQ(lm.operandA, lfo);
    KEEL_CHECK_EQ(lm.operandB, f);
    KEEL_CHECK(lm.bipolarResult); // recomputed from the operands
    // Validation at add time.
    const std::vector<MsegPoint> one = {{0.0f, 1.0f}};
    KEEL_CHECK(!matrix.addSource(SourceSpec::mseg("One", one)).ok());
    const std::vector<MsegPoint> unordered = {{0.0f, 0.0f}, {0.02f, 1.0f}, {0.01f, 0.0f}};
    KEEL_CHECK(!matrix.addSource(SourceSpec::mseg("Order", unordered)).ok());
    SourceSpec badLoop = SourceSpec::mseg("Loop", {{0.0f, 0.0f}, {0.01f, 1.0f}});
    badLoop.loopStart = 1;
    badLoop.loopEnd = 0;
    KEEL_CHECK(!matrix.addSource(badLoop).ok());
    SourceSpec badSustain = SourceSpec::mseg("Sustain", {{0.0f, 0.0f}, {0.01f, 1.0f}});
    badSustain.sustainPoint = 5;
    KEEL_CHECK(!matrix.addSource(badSustain).ok());
    std::vector<MsegPoint> many(kMaxMsegPoints + 1, MsegPoint{});
    KEEL_CHECK(!matrix.addSource(SourceSpec::mseg("Many", many)).ok());
    KEEL_CHECK(!matrix.addSource(SourceSpec::follower("Neg", FollowerMode::Peak, -1.0f, 10.0f)).ok());
    KEEL_CHECK(!matrix.addSource(SourceSpec::follower("Floor", FollowerMode::Peak, 1.0f, 10.0f, 6.0f)).ok());
    SourceSpec perVoice = SourceSpec::follower("PV", FollowerMode::Peak, 1.0f, 10.0f);
    perVoice.scope = Scope::PerVoice; // followers are fed once per block: global whatever the request
    auto pv = matrix.addSource(perVoice);
    KEEL_REQUIRE(pv.ok());
    KEEL_CHECK(matrix.sources()[pv.value()].scope == Scope::Global);
    // Corrupt trees: too many points; a Math operand at or beyond its own index.
    tree.child("sources").child("0").child("points").set("count", std::int64_t{33});
    KEEL_CHECK(!loaded.load(tree).ok());
    tree.child("sources").child("0").child("points").set("count", std::int64_t{4});
    KEEL_REQUIRE(loaded.load(tree).ok());
    tree.child("sources").child("3").set("operandA", std::int64_t{3});
    KEEL_CHECK(!loaded.load(tree).ok());
}

KEEL_TEST(mod_matrix_surface_lists_edits_and_commits) {
    // The editing facet: sources and destinations as rows, connections as text, edits landing in
    // the matrix, the commit hook counted, bad indices refused.
    Matrix matrix;
    const std::uint32_t lfo = matrix.addSource(SourceSpec::lfo("Wobble", LfoShape::Sine, 2.0f)).value();
    const std::uint32_t env = matrix.addSource(SourceSpec::envelope("Env", 0.01f, 0.1f, 0.5f, 0.2f)).value();
    SourceSpec unnamed = SourceSpec::macroSource("", 1);
    const std::uint32_t macro = matrix.addSource(unnamed).value();
    std::uint32_t commits = 0;
    bool fail = false;
    MatrixSurface surface(matrix, table(), [&]() -> base::Status {
        ++commits;
        return fail ? base::baseError(base::BaseError::InvalidArgument, "refused") : base::Status::success();
    });
    const std::vector<MatrixSurface::SourceRow> sources = surface.sources();
    KEEL_REQUIRE_EQ(sources.size(), std::size_t{3});
    KEEL_CHECK_EQ(sources[lfo].name, std::string("Wobble"));
    KEEL_CHECK(sources[lfo].bipolar);
    KEEL_CHECK_EQ(sources[lfo].kind, std::string("LFO"));
    KEEL_CHECK_EQ(sources[env].name, std::string("Env"));
    KEEL_CHECK_FALSE(sources[env].bipolar);
    KEEL_CHECK(sources[env].scope == Scope::PerVoice);
    KEEL_CHECK_EQ(sources[macro].name, std::string("Macro")); // an unnamed source shows its kind
    const std::vector<MatrixSurface::DestinationRow> destinations = surface.destinations();
    KEEL_REQUIRE_EQ(destinations.size(), std::size_t{3}); // a, b, hz: the Modulatable ones
    KEEL_CHECK_EQ(destinations[0].param, 0u);
    KEEL_CHECK_EQ(destinations[0].name, std::string("A"));
    KEEL_CHECK_EQ(destinations[0].group, std::string("Test"));
    KEEL_CHECK_EQ(destinations[2].param, 3u);
    KEEL_CHECK(surface.connections().empty());
    // Connect, then read the row.
    KEEL_CHECK(!surface.connect(lfo, 2).ok()); // "fixed" is not Modulatable
    const base::Result<std::uint32_t> first = surface.connect(lfo, 0, 0.35f);
    KEEL_REQUIRE(first.ok());
    KEEL_CHECK_EQ(first.value(), 0u);
    KEEL_REQUIRE(surface.connect(env, 3, 2.0f).ok()); // clamped to +100 %
    std::vector<MatrixSurface::ConnectionRow> rows = surface.connections();
    KEEL_REQUIRE_EQ(rows.size(), std::size_t{2});
    KEEL_CHECK_EQ(rows[0].source, std::string("Wobble"));
    KEEL_CHECK_EQ(rows[0].destination, std::string("A"));
    KEEL_CHECK_EQ(rows[0].depth, std::string("+35 %"));
    KEEL_CHECK_EQ(rows[0].detail, std::string("unipolar, linear"));
    KEEL_CHECK_EQ(rows[1].depth, std::string("+100 %"));
    KEEL_CHECK(rows[1].enabled);
    // Edits.
    KEEL_CHECK(surface.setDepth(0, -0.5f));
    KEEL_CHECK(surface.setPolarity(0, Polarity::Bipolar));
    KEEL_CHECK(surface.setCurve(0, Curve::Cubed));
    KEEL_CHECK(surface.setSmoothing(0, 13.0f));
    KEEL_CHECK(surface.setEnabled(0, false));
    KEEL_CHECK(!surface.setSmoothing(0, -1.0f));
    KEEL_CHECK(!surface.setDepth(5, 0.1f));
    KEEL_CHECK(!surface.setEnabled(5, true));
    rows = surface.connections();
    KEEL_CHECK_EQ(rows[0].depth, std::string("-50 %"));
    KEEL_CHECK_EQ(rows[0].detail, std::string("bipolar, cubed, 13 ms, off"));
    KEEL_CHECK_FALSE(rows[0].enabled);
    KEEL_CHECK_NEAR(matrix.connections()[0].depth, -0.5f, 1e-6f);
    KEEL_CHECK(matrix.connections()[0].polarity == Polarity::Bipolar);
    KEEL_CHECK(MatrixSurface::nextCurve(Curve::Cubed) == Curve::Linear);
    KEEL_CHECK_EQ(std::string(MatrixSurface::formatDepth(0.0f)), std::string("0 %"));
    KEEL_CHECK_EQ(std::string(MatrixSurface::formatDepth(-1.0f)), std::string("-100 %"));
    // Commit runs the hook and counts; a failing hook reports.
    KEEL_CHECK(surface.commit().ok());
    KEEL_CHECK_EQ(commits, 1u);
    fail = true;
    KEEL_CHECK(!surface.commit().ok());
    KEEL_CHECK_EQ(surface.commits(), std::uint64_t{2});
    // Disconnect shifts the rows.
    KEEL_CHECK(surface.disconnect(0));
    KEEL_CHECK(!surface.disconnect(7));
    rows = surface.connections();
    KEEL_REQUIRE_EQ(rows.size(), std::size_t{1});
    KEEL_CHECK_EQ(rows[0].source, std::string("Env"));
    KEEL_CHECK_EQ(rows[0].destination, std::string("Hz"));
    // A surface without a hook refuses to commit but still edits.
    MatrixSurface bare(matrix, table(), {});
    KEEL_CHECK(!bare.commit().ok());
    KEEL_CHECK(bare.setDepth(0, 0.25f));
}

KEEL_TEST(mod_matrix_surface_edits_mseg_sources) {
    // The editor's edits: points move between their neighbours (the first stays at 0), points are
    // added in time order and removed with the markers following, the markers validate, and the
    // public shape and level functions are what the runtime plays.
    Matrix matrix;
    const std::uint32_t lfo = matrix.addSource(SourceSpec::lfo("LFO", LfoShape::Sine, 2.0f)).value();
    SourceSpec spec = SourceSpec::mseg("Env", {{0.0f, 0.0f}, {0.1f, 1.0f}, {0.2f, 0.5f}, {0.4f, 0.0f}});
    spec.sustainPoint = 2;
    const std::uint32_t env = matrix.addSource(spec).value();
    MatrixSurface surface(matrix, table(), {});
    KEEL_CHECK(surface.mseg(lfo) == nullptr);
    KEEL_CHECK(surface.mseg(9) == nullptr);
    KEEL_REQUIRE(surface.mseg(env) != nullptr);
    KEEL_CHECK_EQ(surface.mseg(env)->points.size(), std::size_t{4});
    // Shape and level.
    KEEL_CHECK_NEAR(msegShape(0.5f, 0.0f), 0.5f, 1e-6f);
    KEEL_CHECK_NEAR(msegShape(0.5f, 1.0f), std::pow(0.5f, 0.25f), 1e-6f);
    KEEL_CHECK_NEAR(msegShape(0.5f, -1.0f), std::pow(0.5f, 4.0f), 1e-6f);
    KEEL_CHECK_NEAR(msegShape(2.0f, 0.5f), 1.0f, 1e-6f); // clamped
    KEEL_CHECK_NEAR(msegLevel(*surface.mseg(env), 0.05), 0.5f, 1e-6f);
    KEEL_CHECK_NEAR(msegLevel(*surface.mseg(env), 0.15), 0.75f, 1e-6f);
    KEEL_CHECK_NEAR(msegLevel(*surface.mseg(env), 1.0), 0.0f, 1e-6f);
    KEEL_CHECK_NEAR(msegLevel(*surface.mseg(env), -1.0), 0.0f, 1e-6f);
    // Moving a point: clamped between its neighbours, the level and bend to their ranges.
    KEEL_CHECK(surface.setMsegPoint(env, 1, 0.3f, 1.5f, 2.0f));
    KEEL_CHECK_NEAR(surface.mseg(env)->points[1].time, 0.2f, 1e-6f);
    KEEL_CHECK_NEAR(surface.mseg(env)->points[1].level, 1.0f, 1e-6f);
    KEEL_CHECK_NEAR(surface.mseg(env)->points[1].bend, 1.0f, 1e-6f);
    KEEL_CHECK(surface.setMsegPoint(env, 1, -1.0f, 0.8f, -0.5f));
    KEEL_CHECK_NEAR(surface.mseg(env)->points[1].time, 0.0f, 1e-6f);
    KEEL_CHECK(surface.setMsegPoint(env, 1, 0.1f, 1.0f, 0.0f));
    KEEL_CHECK(surface.setMsegPoint(env, 0, 0.05f, 0.2f, 0.0f)); // the first point stays at 0
    KEEL_CHECK_NEAR(surface.mseg(env)->points[0].time, 0.0f, 1e-6f);
    KEEL_CHECK_NEAR(surface.mseg(env)->points[0].level, 0.2f, 1e-6f);
    KEEL_CHECK(surface.setMsegPoint(env, 3, 9.0f, 0.0f, 0.0f)); // the last point is free upwards
    KEEL_CHECK_NEAR(surface.mseg(env)->points[3].time, 9.0f, 1e-6f);
    KEEL_CHECK(surface.setMsegPoint(env, 3, 0.4f, 0.0f, 0.0f));
    KEEL_CHECK(!surface.setMsegPoint(env, 4, 0.1f, 0.1f, 0.0f));
    KEEL_CHECK(!surface.setMsegPoint(lfo, 0, 0.1f, 0.1f, 0.0f));
    KEEL_CHECK(!surface.setMsegPoint(env, 1, std::numeric_limits<float>::quiet_NaN(), 0.1f, 0.0f));
    // Adding: in time order, after a point at the same time; the sustain marker follows its point.
    const base::Result<std::uint32_t> added = surface.addMsegPoint(env, 0.15f, 0.9f, 0.25f);
    KEEL_REQUIRE(added.ok());
    KEEL_CHECK_EQ(added.value(), 2u);
    KEEL_CHECK_EQ(surface.mseg(env)->points.size(), std::size_t{5});
    KEEL_CHECK_NEAR(surface.mseg(env)->points[2].level, 0.9f, 1e-6f);
    KEEL_CHECK_EQ(surface.mseg(env)->sustainPoint, 3);
    const base::Result<std::uint32_t> same = surface.addMsegPoint(env, 0.1f, 0.5f);
    KEEL_REQUIRE(same.ok());
    KEEL_CHECK_EQ(same.value(), 2u); // after the point at 0.1
    KEEL_CHECK_EQ(surface.mseg(env)->sustainPoint, 4);
    KEEL_CHECK(!surface.addMsegPoint(env, -0.1f, 0.5f).ok());
    KEEL_CHECK(!surface.addMsegPoint(lfo, 0.1f, 0.5f).ok());
    // Removing: not the first, not below two; a removed marker clears, later ones move down.
    KEEL_CHECK(!surface.removeMsegPoint(env, 0));
    KEEL_CHECK(!surface.removeMsegPoint(env, 6));
    KEEL_CHECK(surface.setMsegLoop(env, 1, 3));
    KEEL_CHECK(surface.removeMsegPoint(env, 2)); // inside the loop: the loop closes in
    KEEL_CHECK_EQ(surface.mseg(env)->points.size(), std::size_t{5});
    KEEL_CHECK_EQ(surface.mseg(env)->loopStart, 1);
    KEEL_CHECK_EQ(surface.mseg(env)->loopEnd, 2);
    KEEL_CHECK_EQ(surface.mseg(env)->sustainPoint, 3);
    KEEL_CHECK(surface.removeMsegPoint(env, 2)); // the loop's end: the loop is cleared
    KEEL_CHECK_EQ(surface.mseg(env)->loopStart, -1);
    KEEL_CHECK_EQ(surface.mseg(env)->loopEnd, -1);
    KEEL_CHECK_EQ(surface.mseg(env)->sustainPoint, 2);
    KEEL_CHECK(surface.removeMsegPoint(env, 2)); // the sustain point itself
    KEEL_CHECK_EQ(surface.mseg(env)->sustainPoint, -1);
    KEEL_CHECK_EQ(surface.mseg(env)->points.size(), std::size_t{3});
    KEEL_CHECK(surface.removeMsegPoint(env, 2));
    KEEL_CHECK(!surface.removeMsegPoint(env, 1)); // two remain
    // Markers validate; the matrix compiles after every edit.
    KEEL_CHECK(surface.setMsegSustain(env, 1));
    KEEL_CHECK(!surface.setMsegSustain(env, 2));
    KEEL_CHECK(!surface.setMsegSustain(env, -2));
    KEEL_CHECK(surface.setMsegSustain(env, -1));
    KEEL_CHECK(surface.setMsegLoop(env, 0, 1));
    KEEL_CHECK(!surface.setMsegLoop(env, 1, 1));
    KEEL_CHECK(!surface.setMsegLoop(env, 0, 2));
    KEEL_CHECK(!surface.setMsegLoop(env, -1, 1));
    KEEL_CHECK(surface.setMsegLoop(env, -1, -1));
    KEEL_CHECK(surface.setMsegReleaseFromLevel(env, false));
    KEEL_CHECK_FALSE(surface.mseg(env)->releaseFromLevel);
    KEEL_CHECK(!surface.setMsegReleaseFromLevel(lfo, false));
    base::NonRealtime nrt;
    KEEL_CHECK(matrix.compile(nrt, table(), PlanConfig{48000.0, 32}).ok());
}

KEEL_TEST(mod_snapshot_feeds_global_values_and_tick_is_realtime_safe) {
    Rig rig(8, 1);
    Matrix matrix;
    for (int i = 0; i < 6; ++i) {
        KEEL_REQUIRE(matrix.addSource(SourceSpec::lfo("LFO", static_cast<LfoShape>(i % 5), 0.5f + static_cast<float>(i))).ok());
        KEEL_REQUIRE(matrix.addConnection(Connection{static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(i % 2), 0.1f, Polarity::Bipolar, Curve::Linear, 1.0f, true}).ok());
    }
    const std::uint32_t env = matrix.addSource(SourceSpec::envelope("Env", 0.01f, 0.1f, 0.5f, 0.1f)).value();
    KEEL_REQUIRE(matrix.addConnection(Connection{env, 0, 0.5f}).ok());
    rig.publish(matrix);
    for (std::uint32_t v = 0; v < 8; ++v) {
        rig.voices[v].active = true;
        rig.voices[v].gate = true;
        rig.voices[v].sequence = v + 1;
    }
    rig.block(0, 32);
    float values[8] = {};
    KEEL_CHECK_EQ(rig.runtime.snapshot(values), 7u);
    KEEL_CHECK_EQ(values[0], rig.runtime.sourceValue(0));
    KEEL_CHECK_EQ(values[5], rig.runtime.sourceValue(5));
    std::int64_t start = 32;
    KEEL_CHECK_REALTIME_SAFE("mod tick", [&]() noexcept {
        rig.runtime.beginBlock();
        rig.runtime.noteOn(3, rig.voices[3]);
        rig.pipeline.render(start, 128, params::Pipeline::TickCallback([&](const params::Tick& tick) noexcept {
            rig.runtime.tick(tick, rig.pipeline.modulation(), rig.voices);
        }));
        rig.runtime.noteOff(3);
        rig.runtime.endBlock();
        start += 128;
    });
}

KEEL_TEST(mod_tick_stamped_controllers_land_at_their_tick) {
    // A change stamped with a tick waits for it, whatever block delivered it; an unstamped change
    // lands at once. Ticks are 32 frames here: block 32..64 is tick 1, block 64..96 is tick 2.
    Rig rig(2, 5);
    Matrix matrix;
    const std::uint32_t wheel = matrix.addSource(SourceSpec::controllerSource("Wheel", 1)).value();
    KEEL_REQUIRE(matrix.addConnection(Connection{wheel, 0, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    rig.publish(matrix);
    rig.block(0, 32);
    rig.runtime.controller(1, 0.6f, 2);
    rig.runtime.controller(1, 0.3f, 3);
    rig.block(32, 32);
    KEEL_CHECK_NEAR(rig.pipeline.lane(0).at(0), 0.5f, 1e-5f); // tick 1: nothing landed
    rig.block(64, 32);
    KEEL_CHECK_NEAR(rig.pipeline.lane(0).at(0), 1.0f, 1e-5f); // tick 2: 0.5 + 0.6, clamped
    rig.block(96, 32);
    KEEL_CHECK_NEAR(rig.pipeline.lane(0).at(0), 0.8f, 1e-5f); // tick 3: 0.5 + 0.3
    rig.runtime.controller(1, 0.0f);
    rig.block(128, 32);
    KEEL_CHECK_NEAR(rig.pipeline.lane(0).at(0), 0.5f, 1e-5f); // at once
    // Two changes for the same tick land in arrival order.
    rig.runtime.controller(1, 0.9f, 5);
    rig.runtime.controller(1, 0.1f, 5);
    rig.block(160, 32);
    KEEL_CHECK_NEAR(rig.pipeline.lane(0).at(0), 0.6f, 1e-5f);
}

namespace {

/// One controller message of a score: its absolute frame, the controller and the value.
struct ControllerMessage {
    base::Frames frame = 0;
    std::uint32_t number = 0;
    float value = 0.0f;
};

/// Every tick's value of each source asked for (tick-major), and the runtime's early landings.
struct ControllerRender {
    std::vector<float> values;
    std::uint64_t landedEarly = 0;
};

/// Renders `total` frames cut by `plan` (cycled), feeding the score the way a product's
/// prepareBlock does (the poly synth and EARTHQUAKE both do it): each block's messages are queued
/// for the first tick at or after their frame, before that block's ticks run.
ControllerRender renderControllers(const Matrix& matrix, std::span<const std::uint32_t> sources,
                                   std::span<const ControllerMessage> score, base::Frames total,
                                   std::span<const base::Frames> plan) {
    constexpr base::Frames kInterval = 32;
    base::Frames largest = 1;
    for (const base::Frames size : plan) {
        largest = size > largest ? size : largest;
    }
    Rig rig(2, 5, largest);
    rig.publish(matrix);
    ControllerRender render;
    render.values.assign(static_cast<std::size_t>(total / kInterval) * sources.size(), -1.0f);
    std::size_t next = 0;
    base::Frames cursor = 0;
    for (std::size_t b = 0; cursor < total; ++b) {
        const base::Frames frames = std::min(plan[b % plan.size()], total - cursor);
        for (; next < score.size() && score[next].frame < cursor + frames; ++next) {
            const std::int64_t tick = (static_cast<std::int64_t>(score[next].frame) + kInterval - 1) / kInterval;
            rig.runtime.controller(score[next].number, score[next].value, tick);
        }
        rig.block(cursor, frames, [&](const params::Tick& tick) noexcept {
            for (std::size_t s = 0; s < sources.size(); ++s) {
                render.values[static_cast<std::size_t>(tick.index) * sources.size() + s] = rig.runtime.sourceValue(sources[s]);
            }
        });
        cursor += frames;
    }
    render.landedEarly = rig.runtime.controllersLandedEarly();
    return render;
}

/// Ticks at which two renders of `width` sources differ in any source, bit for bit.
std::size_t differingTicks(const std::vector<float>& a, const std::vector<float>& b, std::size_t width) {
    std::size_t differing = 0;
    for (std::size_t t = 0; (t + 1) * width <= a.size() && (t + 1) * width <= b.size(); ++t) {
        differing += std::memcmp(&a[t * width], &b[t * width], width * sizeof(float)) != 0 ? 1u : 0u;
    }
    return differing;
}

/// Block plans for the controller scores: the name printed, the sizes cycled.
struct NamedPlan {
    const char* name;
    std::vector<base::Frames> sizes;
};

} // namespace

KEEL_TEST(mod_a_controller_burst_in_one_block_reads_as_single_frames_do) {
    // 257 messages sweep CC1 from 0 to 1 inside one 4096-frame block, from frame 1 so that nothing
    // is due at tick 0: one more than the queue used to hold (256). The full queue wrote the 257th
    // change at once and let the 256 older changes land over it at their ticks, so that block read
    // the sweep's last value at tick 0 and ended on the one before it, until the next message: the
    // value a tick read depended on the block plan (RS-12b). Every tick must read what single
    // frames read, and the sweep must end at 1.
    Matrix matrix;
    const std::uint32_t wheel = matrix.addSource(SourceSpec::controllerSource("Wheel", 1)).value();
    KEEL_REQUIRE(matrix.addConnection(Connection{wheel, 0, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    std::vector<ControllerMessage> score;
    for (std::uint32_t k = 0; k <= 256; ++k) {
        score.push_back(ControllerMessage{1 + k * 4094u / 256u, 1, static_cast<float>(k) / 256.0f});
    }
    const std::uint32_t sources[] = {wheel};
    constexpr base::Frames kTotal = 8192; // the burst's block, then one without messages
    const base::Frames single[] = {1};
    const ControllerRender reference = renderControllers(matrix, sources, score, kTotal, single);
    KEEL_REQUIRE_EQ(reference.values.size(), std::size_t{256});
    KEEL_CHECK_EQ(reference.values.front(), 0.0f);
    KEEL_CHECK_EQ(reference.values.back(), 1.0f);
    const NamedPlan plans[] = {{"32", {32}}, {"2048", {2048}}, {"4096", {4096}}, {"1000,3,3093,4096", {1000, 3, 3093, 4096}}};
    for (const NamedPlan& plan : plans) {
        const ControllerRender render = renderControllers(matrix, sources, score, kTotal, plan.sizes);
        const std::size_t differing = differingTicks(render.values, reference.values, 1);
        std::printf("    257 CC1 changes in one 4096-frame block, plan %s: %zu of %zu ticks differ from single frames; "
                    "tick 0 reads %.6f, the last %.6f; landed early %llu\n",
                    plan.name, differing, reference.values.size(), static_cast<double>(render.values.front()),
                    static_cast<double>(render.values.back()), static_cast<unsigned long long>(render.landedEarly));
        KEEL_CHECK_EQ(differing, std::size_t{0});
        KEEL_CHECK_EQ(render.values.front(), 0.0f);
        KEEL_CHECK_EQ(render.values.back(), 1.0f);
        KEEL_CHECK_EQ(render.landedEarly, std::uint64_t{0});
    }
}

KEEL_TEST(mod_several_dense_controllers_read_as_single_frames_do) {
    // Mod wheel, aftertouch and pitch bend, each every 16 frames for 4096 frames: 768 messages,
    // under the adapters' 1024-event block, in 387 distinct controller-and-tick pairs. The pairs
    // are what the queue must hold, so replacing within a tick is not enough on its own: at the
    // old 256 entries the oldest still land early and the ticks read them too soon. Bend sweeps
    // down to 0 so a stale value is not hidden by the clamp at 1.
    Matrix matrix;
    const std::uint32_t wheel = matrix.addSource(SourceSpec::controllerSource("Wheel", 1)).value();
    const std::uint32_t touch = matrix.addSource(SourceSpec::controllerSource("Touch", kControllerAfterTouch)).value();
    const std::uint32_t bend = matrix.addSource(SourceSpec::controllerSource("Bend", kControllerPitchBend)).value();
    KEEL_REQUIRE(matrix.addConnection(Connection{wheel, 0, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    KEEL_REQUIRE(matrix.addConnection(Connection{touch, 1, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    KEEL_REQUIRE(matrix.addConnection(Connection{bend, 3, 1.0f, Polarity::Bipolar, Curve::Linear, 0.0f, true}).ok());
    std::vector<ControllerMessage> score;
    for (std::uint32_t k = 0; k < 256; ++k) {
        const float up = static_cast<float>(k) / 255.0f;
        score.push_back(ControllerMessage{16 * k, 1, up});
        score.push_back(ControllerMessage{16 * k, kControllerAfterTouch, up});
        score.push_back(ControllerMessage{16 * k, kControllerPitchBend, 1.0f - up});
    }
    // The premise: more distinct controller-and-tick pairs than the old queue's 256 entries.
    std::uint32_t pairs = 0;
    for (std::size_t i = 0; i < score.size(); ++i) {
        bool repeat = false;
        for (std::size_t j = 0; j < i && !repeat; ++j) {
            repeat = score[j].number == score[i].number && (score[j].frame + 31) / 32 == (score[i].frame + 31) / 32;
        }
        pairs += repeat ? 0u : 1u;
    }
    std::printf("    %zu messages in %u distinct controller-and-tick pairs\n", score.size(), pairs);
    KEEL_CHECK(pairs > 256u);
    const std::uint32_t sources[] = {wheel, touch, bend};
    constexpr base::Frames kTotal = 8192;
    const base::Frames single[] = {1};
    const ControllerRender reference = renderControllers(matrix, sources, score, kTotal, single);
    KEEL_REQUIRE_EQ(reference.values.size(), std::size_t{256 * 3});
    KEEL_CHECK_EQ(reference.values[255 * 3 + 0], 1.0f);
    KEEL_CHECK_EQ(reference.values[255 * 3 + 1], 1.0f);
    KEEL_CHECK_EQ(reference.values[255 * 3 + 2], 0.0f);
    const NamedPlan plans[] = {{"32", {32}}, {"2048", {2048}}, {"4096", {4096}}, {"4095,1", {4095, 1}}, {"1000,3,3093,4096", {1000, 3, 3093, 4096}}};
    for (const NamedPlan& plan : plans) {
        const ControllerRender render = renderControllers(matrix, sources, score, kTotal, plan.sizes);
        const std::size_t differing = differingTicks(render.values, reference.values, 3);
        const std::size_t last = render.values.size() - 3;
        std::printf("    CC1, aftertouch and bend every 16 frames, plan %s: %zu of %zu ticks differ from single frames; "
                    "they end at %.6f, %.6f, %.6f; landed early %llu\n",
                    plan.name, differing, reference.values.size() / 3, static_cast<double>(render.values[last]),
                    static_cast<double>(render.values[last + 1]), static_cast<double>(render.values[last + 2]),
                    static_cast<unsigned long long>(render.landedEarly));
        KEEL_CHECK_EQ(differing, std::size_t{0});
        KEEL_CHECK_EQ(render.landedEarly, std::uint64_t{0});
    }
}

KEEL_TEST(mod_controller_changes_replace_only_within_the_newest_tick_run) {
    // A change replaces a waiting one only among the newest entries due at its own tick. Stamps
    // 5, 3, 5 carrying 0.9, 0.2, 0.1, all due by the time tick 6 runs, land in arrival order and
    // leave 0.1. Replacing the first 5 instead would queue 0.1 ahead of the 3 and leave 0.2.
    Matrix matrix;
    const std::uint32_t wheel = matrix.addSource(SourceSpec::controllerSource("Wheel", 1)).value();
    const std::uint32_t volume = matrix.addSource(SourceSpec::controllerSource("Volume", 7)).value();
    KEEL_REQUIRE(matrix.addConnection(Connection{wheel, 0, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    KEEL_REQUIRE(matrix.addConnection(Connection{volume, 1, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    Rig rig(2, 5);
    rig.publish(matrix);
    rig.block(0, 32); // tick 0 adopts the plan
    rig.runtime.controller(1, 0.9f, 5);
    rig.runtime.controller(1, 0.2f, 3);
    rig.runtime.controller(1, 0.1f, 5);
    rig.block(192, 32); // tick 6, the first to run since: all three are due at once
    std::printf("    stamps 5, 3, 5 carrying 0.9, 0.2, 0.1: tick 6 reads %.6f\n", static_cast<double>(rig.runtime.sourceValue(wheel)));
    KEEL_CHECK_EQ(rig.runtime.sourceValue(wheel), 0.1f);

    // Within the run the replacement is what keeps the queue bounded: blocks shorter than a
    // control interval each bring changes for the same coming tick, here 2000 to CC1 interleaved
    // with 2000 to CC7, more than the queue holds. They take one entry per controller, land
    // nothing early, and the tick reads the last of each.
    for (std::uint32_t k = 1; k <= 2000; ++k) {
        rig.runtime.controller(1, static_cast<float>(k) / 2000.0f, 7);
        rig.runtime.controller(7, static_cast<float>(2000 - k) / 2000.0f, 7);
    }
    rig.block(224, 32); // tick 7
    std::printf("    4000 changes for tick 7: CC1 reads %.6f, CC7 %.6f; landed early %llu\n",
                static_cast<double>(rig.runtime.sourceValue(wheel)), static_cast<double>(rig.runtime.sourceValue(volume)),
                static_cast<unsigned long long>(rig.runtime.controllersLandedEarly()));
    KEEL_CHECK_EQ(rig.runtime.sourceValue(wheel), 1.0f);
    KEEL_CHECK_EQ(rig.runtime.sourceValue(volume), 0.0f);
    KEEL_CHECK_EQ(rig.runtime.controllersLandedEarly(), std::uint64_t{0});
}

KEEL_TEST(mod_a_full_controller_queue_lands_its_oldest_change_early_and_counts_it) {
    // Only a caller that stamps more distinct changes than one block can bring gets here: 46 more
    // than the queue holds, one per tick, queued at once. The 46 oldest land at once, in order,
    // and are counted (RS-13); each tick from the 46th on reads its own change, the ticks before it
    // read the 46th change early, and the last tick reads the last value sent. The old fallback
    // wrote the NEWEST change at once and then landed the older ones over it, so the controller
    // ended on the change before the overflow.
    Matrix matrix;
    const std::uint32_t wheel = matrix.addSource(SourceSpec::controllerSource("Wheel", 1)).value();
    KEEL_REQUIRE(matrix.addConnection(Connection{wheel, 0, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    Rig rig(2, 5);
    rig.publish(matrix);
    rig.block(0, 32); // tick 0 adopts the plan
    constexpr std::uint32_t kExtra = 46;
    constexpr std::uint32_t kCount = Runtime::kPendingControllers + kExtra;
    const auto valueOf = [](std::uint32_t k) { return static_cast<float>(k + 1) / static_cast<float>(kCount); };
    for (std::uint32_t k = 0; k + 1 < kCount; ++k) {
        rig.runtime.controller(1, valueOf(k), std::int64_t{1} + k); // change k is due at tick k + 1
    }
    KEEL_CHECK_REALTIME_SAFE("mod controller queue full", [&]() noexcept { rig.runtime.controller(1, valueOf(kCount - 1), kCount); });
    const std::uint64_t landed = rig.runtime.controllersLandedEarly();
    std::vector<float> read(kCount + 1, -1.0f);
    const base::Frames total = (kCount + 1) * 32;
    for (base::Frames start = 32; start < total; start += 512) {
        rig.block(start, std::min<base::Frames>(512, total - start),
                  [&](const params::Tick& tick) noexcept { read[static_cast<std::size_t>(tick.index)] = rig.runtime.sourceValue(wheel); });
    }
    std::uint32_t early = 0;
    std::uint32_t wrong = 0;
    for (std::uint32_t t = 1; t <= kCount; ++t) {
        const float expected = t < kExtra ? valueOf(kExtra - 1) : valueOf(t - 1);
        early += t < kExtra && read[t] == expected ? 1u : 0u;
        wrong += read[t] != expected ? 1u : 0u;
    }
    std::printf("    %u changes into a %u-entry queue: landed early %llu; %u ticks read a change early, %u read anything "
                "else; the last tick reads %.6f\n",
                kCount, Runtime::kPendingControllers, static_cast<unsigned long long>(landed), early, wrong,
                static_cast<double>(read[kCount]));
    KEEL_CHECK_EQ(landed, std::uint64_t{kExtra});
    KEEL_CHECK_EQ(early, kExtra - 1);
    KEEL_CHECK_EQ(wrong, 0u);
    KEEL_CHECK_EQ(read[kCount], 1.0f);
}

KEEL_TEST(mod_controller_changes_land_at_their_ticks_before_a_plan_arrives) {
    // A runtime ticks before it adopts its first plan when a product publishes late. Its ticks must
    // still land the changes that are due, or the queue fills with changes whose ticks have passed
    // and the bound kPendingControllers is derived from does not hold: 1500 ticks, one change each,
    // more than the queue holds, and the plan that finally arrives must start from the last value.
    Matrix matrix;
    const std::uint32_t wheel = matrix.addSource(SourceSpec::controllerSource("Wheel", 1)).value();
    KEEL_REQUIRE(matrix.addConnection(Connection{wheel, 0, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
    Rig rig(2, 5);
    constexpr std::uint32_t kChanges = 1500;
    constexpr base::Frames kBlock = 480;
    for (base::Frames start = 0; start < kChanges * 32; start += kBlock) {
        for (base::Frames frame = start + 16; frame < start + kBlock; frame += 32) {
            const std::uint32_t k = frame / 32; // due at the tick after its frame, k + 1
            rig.runtime.controller(1, static_cast<float>(k + 1) / static_cast<float>(kChanges), std::int64_t{1} + k);
        }
        rig.block(start, kBlock);
    }
    rig.publish(matrix);
    rig.block(kChanges * 32, 32); // adopts the plan; tick 1500 lands the last change
    std::printf("    %u changes before a plan: the plan's first tick reads %.6f; landed early %llu\n", kChanges,
                static_cast<double>(rig.runtime.sourceValue(wheel)), static_cast<unsigned long long>(rig.runtime.controllersLandedEarly()));
    KEEL_CHECK_EQ(rig.runtime.sourceValue(wheel), 1.0f);
    KEEL_CHECK_EQ(rig.runtime.controllersLandedEarly(), std::uint64_t{0});
}

KEEL_TEST(mod_batched_envelopes_and_sums_agree_with_the_scalar_path) {
    // Two runtimes over one matrix and one score: the batched one (the kernels of each target) and
    // the scalar reference edition produce every per-voice value and every per-voice sum bit for
    // bit, through staggered notes, releases over idle slots, live envelope times, a partial vector
    // of voices, and terms of every polarity and curve over per-voice and global sources.
    const simd::Target targets[] = {simd::Target::Baseline, simd::activeTarget()};
    for (const simd::Target target : targets) {
        Rig batched(27); // three vectors and a tail of three voices
        Rig scalar(27);
        batched.runtime.useKernels(target);
        scalar.runtime.setBatching(false);
        Matrix matrix;
        const std::uint32_t env = matrix.addSource(SourceSpec::envelope("Env", 0.004f, 0.05f, 0.4f, 0.08f)).value();
        const std::uint32_t slow = matrix.addSource(SourceSpec::envelope("Slow", 0.0f, 0.2f, 0.0f, 0.3f)).value();
        const std::uint32_t lfo = matrix.addSource(SourceSpec::lfo("LFO", LfoShape::Triangle, 3.0f, Scope::PerVoice)).value();
        const std::uint32_t global = matrix.addSource(SourceSpec::lfo("Global", LfoShape::Sine, 0.7f)).value();
        const std::uint32_t vel = matrix.addSource(SourceSpec::note("Vel", NoteValue::Velocity)).value();
        const std::uint32_t tune = matrix.addSource(SourceSpec::note("Tune", NoteValue::Tuning)).value();
        const std::uint32_t product = matrix.addSource(SourceSpec::math("Product", MathOp::Multiply, env, lfo, Scope::PerVoice)).value();
        KEEL_REQUIRE(matrix.addConnection(Connection{env, 0, 0.7f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
        KEEL_REQUIRE(matrix.addConnection(Connection{lfo, 0, 0.3f, Polarity::Unipolar, Curve::Squared, 0.0f, true}).ok());
        KEEL_REQUIRE(matrix.addConnection(Connection{global, 0, -0.2f, Polarity::Bipolar, Curve::Cubed, 0.0f, true}).ok());
        KEEL_REQUIRE(matrix.addConnection(Connection{slow, 1, 0.5f, Polarity::Bipolar, Curve::Squared, 0.0f, true}).ok());
        KEEL_REQUIRE(matrix.addConnection(Connection{vel, 1, 0.9f, Polarity::Unipolar, Curve::Cubed, 0.0f, true}).ok());
        KEEL_REQUIRE(matrix.addConnection(Connection{tune, 1, 0.4f, Polarity::Bipolar, Curve::Linear, 0.0f, true}).ok());
        KEEL_REQUIRE(matrix.addConnection(Connection{product, 3, 0.6f, Polarity::Unipolar, Curve::Linear, 0.0f, true}).ok());
        KEEL_REQUIRE(matrix.addConnection(Connection{env, 3, -0.8f, Polarity::Bipolar, Curve::Linear, 0.0f, true}).ok());
        batched.publish(matrix);
        scalar.publish(matrix);
        KEEL_REQUIRE(batched.compiled && scalar.compiled);
        KEEL_CHECK(batched.runtime.batching());
        KEEL_CHECK_FALSE(scalar.runtime.batching());

        const auto noteOn = [&](Rig& rig, std::uint32_t v, std::int64_t startTick, std::uint64_t sequence) {
            rig.voices[v].active = true;
            rig.voices[v].gate = true;
            rig.voices[v].velocity = 0.3f + 0.02f * static_cast<float>(v);
            rig.voices[v].expression[static_cast<int>(events::ExpressionKind::Tuning)] = static_cast<float>(v % 5) - 2.0f;
            rig.voices[v].sequence = sequence;
            rig.voices[v].startTick = startTick;
            rig.runtime.noteOn(v, rig.voices[v]);
        };
        std::uint32_t mismatches = 0;
        const auto compare = [&]() noexcept {
            for (std::uint32_t v = 0; v < 27; ++v) {
                for (std::uint32_t s = 0; s < 7; ++s) {
                    const float a = batched.runtime.voiceSource(s, v);
                    const float b = scalar.runtime.voiceSource(s, v);
                    if (std::memcmp(&a, &b, sizeof(a)) != 0) {
                        ++mismatches;
                    }
                }
                for (std::uint32_t p = 0; p < 4; ++p) {
                    const float a = batched.runtime.voiceModulation(p, v);
                    const float b = scalar.runtime.voiceModulation(p, v);
                    if (std::memcmp(&a, &b, sizeof(a)) != 0) {
                        ++mismatches;
                    }
                }
                if (batched.runtime.voiceEnvelopeActive(env, v) != scalar.runtime.voiceEnvelopeActive(env, v)) {
                    ++mismatches;
                }
            }
        };
        // The two runtimes tick in lockstep by hand (a pipeline render per rig would put one a block
        // ahead of the other at every comparison).
        params::ModulationInput& batchedInput = batched.pipeline.modulation();
        params::ModulationInput& scalarInput = scalar.pipeline.modulation();
        std::uint64_t sequence = 1;
        std::int64_t index = 0;
        std::int64_t position = 0;
        for (std::uint32_t block = 0; block < 40; ++block) {
            if (block == 20) {
                batched.runtime.setEnvelopeTimes(env, 0.001f, 0.3f, 0.0f, 0.01f);
                scalar.runtime.setEnvelopeTimes(env, 0.001f, 0.3f, 0.0f, 0.01f);
            }
            batched.runtime.beginBlock();
            scalar.runtime.beginBlock();
            // Notes start and end at ticks inside the block; some voices stay silent, some release
            // and are retriggered while their tails run over an idle slot.
            for (std::uint32_t v = 0; v < 27; ++v) {
                if ((block + v) % 6 == 0) {
                    noteOn(batched, v, index + static_cast<std::int64_t>(v % 4), sequence);
                    noteOn(scalar, v, index + static_cast<std::int64_t>(v % 4), sequence);
                    ++sequence;
                }
                if ((block + v) % 6 == 3 && batched.voices[v].gate) {
                    batched.voices[v].gate = false;
                    scalar.voices[v].gate = false;
                    batched.runtime.noteOff(v, index + 2);
                    scalar.runtime.noteOff(v, index + 2);
                }
                if ((block + v) % 6 == 5) {
                    batched.voices[v].active = false; // the slot goes idle; the tails keep ticking
                    scalar.voices[v].active = false;
                }
            }
            const std::uint32_t ticks = block % 3 == 0 ? 16 : (block % 3 == 1 ? 3 : 10);
            for (std::uint32_t k = 0; k < ticks; ++k) {
                const params::Tick tick{index, position, k * 32};
                batched.runtime.tick(tick, batchedInput, batched.voices);
                batchedInput.clear();
                scalar.runtime.tick(tick, scalarInput, scalar.voices);
                scalarInput.clear();
                compare();
                ++index;
                position += 32;
            }
            batched.runtime.endBlock();
            scalar.runtime.endBlock();
        }
        KEEL_CHECK_EQ(mismatches, 0u);
        // The batched runtime produced signal: envelopes rose, sums moved.
        bool moved = false;
        for (std::uint32_t v = 0; v < 27 && !moved; ++v) {
            moved = batched.runtime.voiceSource(env, v) != 0.0f || batched.runtime.voiceModulation(0, v) != 0.0f;
        }
        KEEL_CHECK(moved);
        std::printf("batched runtime (%s) against scalar: %u mismatches\n", batched.runtime.kernelName(), mismatches);
    }
}

KEEL_TEST(mod_midi_learn_binds_the_controller_a_person_moved) {
    // What separates a person turning a knob from a host resending a value, and what the surface
    // does with it: one source per controller, a connection to the destination, one commit.
    Rig rig;
    KEEL_REQUIRE(rig.prepared);

    // Nothing has moved yet.
    std::uint32_t number = 0;
    std::uint64_t sequence = 0;
    KEEL_CHECK_FALSE(rig.runtime.movedController(number, sequence));

    // A value arriving unchanged is not a movement: hosts resend, and a controller at rest must not
    // bind itself the moment somebody starts learning.
    rig.runtime.controller(74, 0.0f);
    KEEL_CHECK_FALSE(rig.runtime.movedController(number, sequence));
    rig.runtime.controller(74, 0.001f); // below the threshold: noise, not a person
    KEEL_CHECK_FALSE(rig.runtime.movedController(number, sequence));

    rig.runtime.controller(74, 0.6f);
    KEEL_REQUIRE(rig.runtime.movedController(number, sequence));
    KEEL_CHECK_EQ(number, std::uint32_t{74});
    KEEL_CHECK_EQ(sequence, std::uint64_t{1});
    // A second movement is a second sequence, so a reader can tell them apart.
    rig.runtime.controller(1, 0.9f);
    KEEL_REQUIRE(rig.runtime.movedController(number, sequence));
    KEEL_CHECK_EQ(number, std::uint32_t{1});
    KEEL_CHECK_EQ(sequence, std::uint64_t{2});

    // The surface, wired to the runtime the way a product wires it: the watch reports a controller
    // once per movement.
    Matrix matrix;
    std::uint64_t seen = 0;
    int commits = 0;
    MatrixSurface surface(matrix, table(), [&commits] {
        ++commits;
        return base::Status::success();
    });
    surface.setControllerWatch([&rig, &seen](std::uint32_t& out) {
        std::uint32_t n = 0;
        std::uint64_t s = 0;
        if (!rig.runtime.movedController(n, s) || s == seen) {
            return false;
        }
        seen = s;
        out = n;
        return true;
    });

    const std::uint32_t hz = table().indexOf("mod.hz").value();
    // Without a watch there is nothing to learn from; with one, a non-modulatable destination is
    // refused before anything starts listening.
    const std::uint32_t fixed = table().indexOf("mod.fixed").value();
    KEEL_CHECK_FALSE(surface.beginLearn(fixed).ok());
    KEEL_REQUIRE(surface.beginLearn(hz).ok());
    KEEL_CHECK(surface.learning());
    KEEL_CHECK_EQ(surface.learnTarget(), hz);
    // Starting to learn drains whatever moved before, so the knob somebody turned a minute ago does
    // not bind the moment they press the button.
    KEEL_CHECK_FALSE(surface.pollLearn().has_value());
    KEEL_CHECK(surface.learning());

    rig.runtime.controller(74, 0.2f);
    const std::optional<std::uint32_t> made = surface.pollLearn();
    KEEL_REQUIRE(made.has_value());
    KEEL_CHECK_FALSE(surface.learning());
    KEEL_CHECK_EQ(commits, 1);
    KEEL_REQUIRE_EQ(matrix.sources().size(), std::size_t{1});
    KEEL_CHECK(matrix.sources()[0].kind == SourceKind::Controller);
    KEEL_CHECK_EQ(matrix.sources()[0].controller, std::uint32_t{74});
    KEEL_CHECK(matrix.sources()[0].name == "CC 74");
    KEEL_REQUIRE_EQ(matrix.connections().size(), std::size_t{1});
    KEEL_CHECK_EQ(matrix.connections()[0].destination, hz);

    // The same controller learnt again onto another destination reuses its source rather than
    // leaving the matrix with two of them.
    const std::uint32_t a = table().indexOf("mod.a").value();
    KEEL_REQUIRE(surface.beginLearn(a).ok());
    rig.runtime.controller(74, 0.9f);
    KEEL_REQUIRE(surface.pollLearn().has_value());
    KEEL_CHECK_EQ(matrix.sources().size(), std::size_t{1});
    KEEL_REQUIRE_EQ(matrix.connections().size(), std::size_t{2});
    KEEL_CHECK_EQ(matrix.connections()[1].destination, a);

    // A different controller is its own source, named for what it is.
    KEEL_REQUIRE(surface.beginLearn(hz).ok());
    rig.runtime.controller(kControllerPitchBend, 0.9f);
    KEEL_REQUIRE(surface.pollLearn().has_value());
    KEEL_REQUIRE_EQ(matrix.sources().size(), std::size_t{2});
    KEEL_CHECK(matrix.sources()[1].name == "Pitch bend");

    // And cancelling stops listening: a controller moved afterwards binds nothing.
    KEEL_REQUIRE(surface.beginLearn(a).ok());
    surface.cancelLearn();
    rig.runtime.controller(20, 0.7f);
    KEEL_CHECK_FALSE(surface.pollLearn().has_value());
    KEEL_CHECK_EQ(matrix.connections().size(), std::size_t{3});
}

namespace {

/// The matrix of the reset test: a per-voice envelope and MSEG, a global envelope, a sample-and-hold,
/// a follower and two controllers, one of them pitch bend.
struct ResetMatrix {
    Matrix matrix;
    std::uint32_t voiceEnvelope = 0;
    std::uint32_t voiceSegments = 0;
    std::uint32_t globalEnvelope = 0;
    std::uint32_t hold = 0;
    std::uint32_t follower = 0;
    std::uint32_t wheel = 0;
    std::uint32_t bend = 0;
    bool ok = true;

    ResetMatrix() {
        voiceEnvelope = matrix.addSource(SourceSpec::envelope("PEnv", 0.01f, 0.05f, 0.6f, 0.08f)).value();
        voiceSegments = matrix.addSource(SourceSpec::mseg("Seg", {{0.0f, 0.0f}, {0.02f, 1.0f}, {0.05f, 0.3f}})).value();
        globalEnvelope =
            matrix.addSource(SourceSpec::envelope("GEnv", 0.005f, 0.02f, 0.7f, 0.05f, Scope::Global)).value();
        hold = matrix.addSource(SourceSpec::random("Hold", 50.0f, 3)).value();
        follower = matrix.addSource(SourceSpec::follower("Follow", FollowerMode::Peak, 5.0f, 50.0f, -60.0f)).value();
        wheel = matrix.addSource(SourceSpec::controllerSource("Wheel", 1)).value();
        bend = matrix.addSource(SourceSpec::controllerSource("Bend", kControllerPitchBend)).value();
        const Connection connections[] = {
            {voiceEnvelope, 0, 1.0f, Polarity::Unipolar, Curve::Linear, 0.0f, true},
            {voiceSegments, 3, 0.3f, Polarity::Unipolar, Curve::Linear, 0.0f, true},
            {globalEnvelope, 1, 0.5f, Polarity::Unipolar, Curve::Linear, 0.0f, true},
            {hold, 0, 0.2f, Polarity::Unipolar, Curve::Linear, 0.0f, true},
            {follower, 1, 0.3f, Polarity::Unipolar, Curve::Linear, 5.0f, true},
            {wheel, 1, 0.5f, Polarity::Unipolar, Curve::Linear, 0.0f, true},
            {bend, 3, 0.25f, Polarity::Bipolar, Curve::Linear, 0.0f, true},
        };
        for (const Connection& connection : connections) {
            const bool added = matrix.addConnection(connection).ok(); // never inside an assertion
            ok = ok && added;
        }
    }
};

/// Every runtime reading the reset test compares, per tick, from `start` for `frames` in 256-frame
/// blocks: a note on voice 0 at `start`, a follower fed `signal` from the same absolute frame.
std::vector<float> resetScript(Rig& rig, const ResetMatrix& m, std::int64_t start, base::Frames frames,
                               const std::vector<float>& signal) {
    VoiceSlot slot;
    slot.active = true;
    slot.gate = true;
    slot.sequence = 11;
    slot.velocity = 0.8f;
    slot.startTick = start / 32;
    rig.voices[0] = slot;
    rig.runtime.noteOn(0, slot);
    rig.feedSource = m.follower;
    std::vector<float> readings;
    for (base::Frames done = 0; done < frames; done += 256) {
        rig.feed = std::span<const float>(signal).subspan(static_cast<std::size_t>(start + done), 256);
        rig.block(start + done, 256, [&](const params::Tick&) noexcept {
            for (const std::uint32_t source : {m.globalEnvelope, m.hold, m.follower, m.wheel, m.bend}) {
                readings.push_back(rig.runtime.sourceValue(source));
            }
            readings.push_back(rig.runtime.voiceSource(m.voiceEnvelope, 0));
            readings.push_back(rig.runtime.voiceSource(m.voiceSegments, 0));
            readings.push_back(rig.runtime.voiceModulation(0, 0));
            readings.push_back(rig.runtime.voiceModulation(3, 0));
        });
    }
    return readings;
}

/// Drives a runtime hard for 4096 frames: two held notes (one released), controller moves (one of
/// them stamped for a tick that never comes before the reset), a loud follower feed.
void dirty(Rig& rig, const ResetMatrix& m, const std::vector<float>& signal) {
    VoiceSlot slot;
    slot.active = true;
    slot.gate = true;
    slot.sequence = 1;
    slot.startTick = 1;
    rig.voices[0] = slot;
    rig.voices[1] = slot;
    rig.runtime.noteOn(0, slot);
    rig.runtime.noteOn(1, slot);
    rig.runtime.controller(1, 0.7f);
    rig.runtime.controller(kControllerPitchBend, 0.9f);
    rig.runtime.controller(1, 0.2f, 1000);
    rig.feedSource = m.follower;
    for (base::Frames done = 32; done < 4096; done += 256) {
        rig.feed = std::span<const float>(signal).subspan(done, 256);
        rig.block(done, 256);
        if (done == 2080) {
            rig.runtime.noteOff(1, 64);
        }
    }
}

} // namespace

KEEL_TEST(mod_reset_returns_the_runtime_to_what_a_fresh_one_renders) {
    // RS-9's processor template found that a model's reset left this runtime's per-voice envelopes
    // sounding (PolySynth, 2026-09-16). A reset runtime must read, tick for tick, what a fresh one
    // with the same plan reads.
    const ResetMatrix m;
    KEEL_REQUIRE(m.ok);
    std::vector<float> signal(16384);
    for (std::size_t i = 0; i < signal.size(); ++i) {
        signal[i] = 0.8f * std::sin(0.013f * static_cast<float>(i)) * (i < 4096 ? 1.0f : 0.25f);
    }

    Rig fresh(4, 9);
    fresh.publish(m.matrix);
    KEEL_REQUIRE(fresh.compiled);
    fresh.block(0, 32); // adopts the plan, as an instance's first block does; a note before adoption gates nothing
    const std::vector<float> expected = resetScript(fresh, m, 8192, 4096, signal);

    Rig reset(4, 9);
    reset.publish(m.matrix);
    reset.block(0, 32);
    dirty(reset, m, signal);
    // The premise: the dirt is real - voice 0's envelope sounds and the controllers moved.
    KEEL_CHECK(reset.runtime.voiceEnvelopeActive(m.voiceEnvelope, 0));
    KEEL_CHECK(reset.runtime.sourceValue(m.wheel) > 0.5f);
    reset.runtime.reset();
    for (VoiceSlot& voice : reset.voices) {
        voice = VoiceSlot{}; // what the model's voice pool does at its reset
    }
    KEEL_CHECK_FALSE(reset.runtime.voiceEnvelopeActive(m.voiceEnvelope, 0));
    const std::vector<float> after = resetScript(reset, m, 8192, 4096, signal);
    KEEL_REQUIRE_EQ(after.size(), expected.size());
    std::size_t differing = 0;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        differing += std::memcmp(&after[i], &expected[i], sizeof(float)) != 0 ? 1u : 0u;
    }
    KEEL_CHECK_EQ(differing, std::size_t{0});

    // Without the reset the same readings differ, so the comparison above can fail.
    Rig kept(4, 9);
    kept.publish(m.matrix);
    kept.block(0, 32);
    dirty(kept, m, signal);
    for (VoiceSlot& voice : kept.voices) {
        voice = VoiceSlot{};
    }
    const std::vector<float> stale = resetScript(kept, m, 8192, 4096, signal);
    std::size_t staleDiffering = 0;
    for (std::size_t i = 0; i < expected.size() && i < stale.size(); ++i) {
        staleDiffering += std::memcmp(&stale[i], &expected[i], sizeof(float)) != 0 ? 1u : 0u;
    }
    std::printf("    reset runtime: %zu of %zu readings differ from a fresh one; without reset(): %zu\n", differing,
                expected.size(), staleDiffering);
    KEEL_CHECK(staleDiffering > 0);

    // Realtime safety: the reset allocates nothing and blocks on nothing.
    KEEL_CHECK_REALTIME_SAFE("mod reset", [&]() noexcept { reset.runtime.reset(); });
}
