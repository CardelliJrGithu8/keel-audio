// Modulation engine costs: a control tick with many global connections, a tick with many voices
// and per-voice connections, note storms, per-voice multi-segment envelopes, a fed follower and
// math sources.

#include <keel/bench/bench.hpp>
#include <keel/mod/matrix.hpp>
#include <keel/mod/runtime.hpp>
#include <keel/params/pipeline.hpp>
#include <keel/params/table.hpp>
#include <keel/params/value_store.hpp>

#include <cmath>
#include <memory>
#include <vector>

using namespace keel;
using namespace keel::mod;

namespace {

const params::Table& table() {
    static const params::Table kTable = [] {
        params::Table::Builder builder;
        builder.group("Bench");
        static char names[64][16];
        static char ids[64][24];
        for (int i = 0; i < 64; ++i) {
            std::snprintf(names[i], sizeof(names[i]), "P%d", i);
            std::snprintf(ids[i], sizeof(ids[i]), "bench.p%d", i);
            builder.add(params::Spec{.id = params::Id{params::hashIdText(ids[i]), ids[i]},
                                     .name = names[i],
                                     .shortName = names[i],
                                     .unit = "",
                                     .mapping = params::Mapping::linear(0.0f, 1.0f),
                                     .defaultPlain = 0.5f,
                                     .smoothing = {params::Smoothing::None, 0.0f},
                                     .flags = params::Automatable | params::Modulatable});
        }
        return builder.build();
    }();
    return kTable;
}

struct Rig {
    const base::NonRealtime nrt;
    params::ValueStore store;
    params::Pipeline pipeline;
    Runtime runtime;
    std::vector<VoiceSlot> voices;

    explicit Rig(std::uint32_t maxVoices)
        : store(nrt, table()), pipeline(store), runtime(nrt, RuntimeConfig{48000.0, 32, maxVoices, table().size(), 1}), voices(maxVoices) {
        params::PipelineConfig config;
        config.sampleRate = 48000.0;
        config.maxFrames = 512;
        config.controlInterval = 32;
        static_cast<void>(pipeline.prepare(nrt, config));
    }
    void publish(const Matrix& matrix) {
        auto plan = matrix.compile(nrt, table(), PlanConfig{48000.0, 32});
        if (plan.ok()) {
            static_cast<void>(runtime.publish(std::move(plan.value())));
        }
    }
};

} // namespace

KEEL_BENCH(mod_tick_32_global_lfos_to_32_params) {
    Rig rig(1);
    Matrix matrix;
    for (std::uint32_t i = 0; i < 32; ++i) {
        static_cast<void>(matrix.addSource(SourceSpec::lfo("LFO", static_cast<LfoShape>(i % 4), 0.5f + static_cast<float>(i) * 0.25f)));
        static_cast<void>(matrix.addConnection(Connection{i, i, 0.5f, Polarity::Bipolar, Curve::Linear, 5.0f, true}));
    }
    rig.publish(matrix);
    rig.runtime.beginBlock();
    rig.runtime.endBlock();
    params::Tick tick{0, 0, 0};
    params::ModulationInput& input = rig.pipeline.modulation();
    state.setItems(32);
    state.measure([&]() noexcept {
        rig.runtime.tick(tick, input, rig.voices);
        input.clear();
        ++tick.index;
        tick.position += 32;
    });
}

/// 64 voices, eight per-voice connections over an envelope, a per-voice LFO, note values and a
/// per-note random value; the batched edition (the default) or the scalar reference edition.
static void tick64Voices8Connections(bench::State& state, bool batching) {
    Rig rig(64);
    rig.runtime.setBatching(batching);
    Matrix matrix;
    const std::uint32_t env = matrix.addSource(SourceSpec::envelope("Env", 0.01f, 0.1f, 0.5f, 0.2f)).value();
    const std::uint32_t lfo = matrix.addSource(SourceSpec::lfo("VLFO", LfoShape::Sine, 5.0f, Scope::PerVoice)).value();
    const std::uint32_t vel = matrix.addSource(SourceSpec::note("Vel", NoteValue::Velocity)).value();
    const std::uint32_t key = matrix.addSource(SourceSpec::note("Key", NoteValue::Key)).value();
    const std::uint32_t pressure = matrix.addSource(SourceSpec::note("Press", NoteValue::Pressure)).value();
    const std::uint32_t rnd = matrix.addSource(SourceSpec::random("Rnd", 0.0f, 3, Scope::PerVoice)).value();
    const std::uint32_t sources[] = {env, lfo, vel, key, pressure, rnd, env, lfo};
    for (std::uint32_t i = 0; i < 8; ++i) {
        static_cast<void>(matrix.addConnection(Connection{sources[i], i, 0.5f, Polarity::Unipolar, Curve::Linear, 0.0f, true}));
    }
    rig.publish(matrix);
    rig.runtime.beginBlock();
    for (std::uint32_t v = 0; v < 64; ++v) {
        rig.voices[v].active = true;
        rig.voices[v].gate = true;
        rig.voices[v].velocity = 0.5f;
        rig.voices[v].sequence = v + 1;
        rig.runtime.noteOn(v, rig.voices[v]);
    }
    rig.runtime.endBlock();
    params::Tick tick{0, 0, 0};
    params::ModulationInput& input = rig.pipeline.modulation();
    state.setItems(64 * 8);
    state.measure([&]() noexcept {
        rig.runtime.tick(tick, input, rig.voices);
        input.clear();
        ++tick.index;
        tick.position += 32;
    });
}

KEEL_BENCH(mod_tick_64_voices_8_per_voice_connections) { tick64Voices8Connections(state, true); }
KEEL_BENCH(mod_tick_64_voices_8_per_voice_connections_scalar) { tick64Voices8Connections(state, false); }

/// 64 voices, four per-voice envelopes into 16 connections of every polarity and curve: the
/// batched lanes and sums against the scalar edition.
static void tick64Voices4Envelopes16Connections(bench::State& state, bool batching) {
    Rig rig(64);
    rig.runtime.setBatching(batching);
    Matrix matrix;
    std::uint32_t envelopes[4];
    for (std::uint32_t i = 0; i < 4; ++i) {
        envelopes[i] = matrix.addSource(SourceSpec::envelope("Env", 0.01f + 0.01f * static_cast<float>(i), 0.1f, 0.5f, 0.2f + 0.1f * static_cast<float>(i))).value();
    }
    for (std::uint32_t i = 0; i < 16; ++i) {
        static_cast<void>(matrix.addConnection(Connection{envelopes[i % 4], i, 0.5f, i % 2 == 0 ? Polarity::Unipolar : Polarity::Bipolar,
                                                          static_cast<Curve>(i % 3), 0.0f, true}));
    }
    rig.publish(matrix);
    rig.runtime.beginBlock();
    for (std::uint32_t v = 0; v < 64; ++v) {
        rig.voices[v].active = true;
        rig.voices[v].gate = true;
        rig.voices[v].velocity = 0.5f;
        rig.voices[v].sequence = v + 1;
        rig.runtime.noteOn(v, rig.voices[v]);
    }
    rig.runtime.endBlock();
    params::Tick tick{0, 0, 0};
    params::ModulationInput& input = rig.pipeline.modulation();
    state.setItems(64 * 16);
    state.measure([&]() noexcept {
        rig.runtime.tick(tick, input, rig.voices);
        input.clear();
        ++tick.index;
        tick.position += 32;
    });
}

KEEL_BENCH(mod_tick_64_voices_4_envelopes_16_connections) { tick64Voices4Envelopes16Connections(state, true); }
KEEL_BENCH(mod_tick_64_voices_4_envelopes_16_connections_scalar) { tick64Voices4Envelopes16Connections(state, false); }

KEEL_BENCH(mod_note_storm_64_on_off) {
    Rig rig(64);
    Matrix matrix;
    static_cast<void>(matrix.addSource(SourceSpec::envelope("Env", 0.01f, 0.1f, 0.5f, 0.2f)));
    static_cast<void>(matrix.addSource(SourceSpec::random("Rnd", 0.0f, 3, Scope::PerVoice)));
    static_cast<void>(matrix.addConnection(Connection{0, 0, 0.5f}));
    static_cast<void>(matrix.addConnection(Connection{1, 1, 0.5f}));
    rig.publish(matrix);
    rig.runtime.beginBlock();
    rig.runtime.endBlock();
    std::uint64_t sequence = 1;
    state.setItems(64);
    state.measure([&]() noexcept {
        for (std::uint32_t v = 0; v < 64; ++v) {
            rig.voices[v].sequence = sequence++;
            rig.runtime.noteOn(v, rig.voices[v]);
        }
        for (std::uint32_t v = 0; v < 64; ++v) {
            rig.runtime.noteOff(v);
        }
    });
}

KEEL_BENCH(mod_tick_64_voices_4_msegs_to_4_params) {
    Rig rig(64);
    Matrix matrix;
    for (std::uint32_t i = 0; i < 4; ++i) {
        std::vector<MsegPoint> points;
        for (std::uint32_t p = 0; p < 8; ++p) {
            points.push_back(MsegPoint{static_cast<float>(p) * 0.05f, p % 2 == 0 ? 0.2f : 1.0f, 0.3f});
        }
        SourceSpec spec = SourceSpec::mseg("Mseg", std::move(points));
        spec.sustainPoint = 6;
        const std::uint32_t source = matrix.addSource(spec).value();
        static_cast<void>(matrix.addConnection(Connection{source, i, 0.5f, Polarity::Unipolar, Curve::Linear, 0.0f, true}));
    }
    rig.publish(matrix);
    rig.runtime.beginBlock();
    for (std::uint32_t v = 0; v < 64; ++v) {
        rig.voices[v].active = true;
        rig.voices[v].gate = true;
        rig.voices[v].sequence = v + 1;
        rig.runtime.noteOn(v, rig.voices[v]);
    }
    rig.runtime.endBlock();
    params::Tick tick{0, 0, 0};
    params::ModulationInput& input = rig.pipeline.modulation();
    state.setItems(64 * 4);
    state.measure([&]() noexcept {
        rig.runtime.tick(tick, input, rig.voices);
        input.clear();
        ++tick.index;
        tick.position += 32;
    });
}

KEEL_BENCH(mod_follower_feed_512_frames_16_ticks) {
    Rig rig(1);
    Matrix matrix;
    const std::uint32_t follower = matrix.addSource(SourceSpec::follower("Follow", FollowerMode::Peak, 2.0f, 40.0f)).value();
    static_cast<void>(matrix.addConnection(Connection{follower, 0, 0.5f}));
    rig.publish(matrix);
    std::vector<float> buffer(512);
    for (std::size_t i = 0; i < buffer.size(); ++i) {
        buffer[i] = 0.5f * std::sin(static_cast<float>(i) * 0.05f);
    }
    params::Tick tick{0, 0, 0};
    params::ModulationInput& input = rig.pipeline.modulation();
    state.setItems(512);
    state.measure([&]() noexcept {
        rig.runtime.beginBlock();
        rig.runtime.feedFollower(follower, buffer);
        for (std::uint32_t t = 0; t < 16; ++t) {
            tick.frame = t * 32;
            rig.runtime.tick(tick, input, rig.voices);
            input.clear();
            ++tick.index;
            tick.position += 32;
        }
        rig.runtime.endBlock();
    });
}

KEEL_BENCH(mod_tick_16_math_over_32_lfos) {
    Rig rig(1);
    Matrix matrix;
    for (std::uint32_t i = 0; i < 32; ++i) {
        static_cast<void>(matrix.addSource(SourceSpec::lfo("LFO", static_cast<LfoShape>(i % 4), 0.5f + static_cast<float>(i) * 0.25f)));
    }
    for (std::uint32_t i = 0; i < 16; ++i) {
        const std::uint32_t source = matrix.addSource(SourceSpec::math("Math", static_cast<MathOp>(i % 7), i, 31 - i)).value();
        static_cast<void>(matrix.addConnection(Connection{source, i, 0.5f, Polarity::Bipolar, Curve::Linear, 0.0f, true}));
    }
    rig.publish(matrix);
    rig.runtime.beginBlock();
    rig.runtime.endBlock();
    params::Tick tick{0, 0, 0};
    params::ModulationInput& input = rig.pipeline.modulation();
    state.setItems(48);
    state.measure([&]() noexcept {
        rig.runtime.tick(tick, input, rig.voices);
        input.clear();
        ++tick.index;
        tick.position += 32;
    });
}
