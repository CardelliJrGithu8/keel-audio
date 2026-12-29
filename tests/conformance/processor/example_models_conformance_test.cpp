// The processor conformance template (RS-9) instantiated for the example products under examples/:
// each script plays what the product's header documents that it reads (notes, parameters, its input)
// and says why anything else is left out.

#include "processor_conformance.hpp"

#include <keel/events/event.hpp>
#include <keel/examples/granular_sketch.hpp>
#include <keel/examples/poly_synth.hpp>
#include <keel/examples/reference_chain.hpp>
#include <keel/examples/spectral_freeze.hpp>

#include <cstdint>

using namespace keel;

namespace {

[[nodiscard]] std::uint32_t parameterIndex(const params::Table& table, params::Id id) {
    return table.indexOf(id).value_or(0);
}

} // namespace

// ---- Reference chain ------------------------------------------------------------------------------

namespace {

/// The chain is free-running and ignores notes (reference_chain.hpp), so the script carries no
/// events. Every parameter moves, most of them between two control ticks, from an unaligned start:
/// control-rate values land on the absolute grid and the gain ramps per sample.
conformance::Script referenceChainScript() {
    using examples::ReferenceChain;
    const params::Table& table = ReferenceChain::table();
    const std::uint32_t waveform = parameterIndex(table, ReferenceChain::kWaveformId);
    const std::uint32_t frequency = parameterIndex(table, ReferenceChain::kFrequencyId);
    const std::uint32_t gain = parameterIndex(table, ReferenceChain::kGainId);
    const std::uint32_t cutoff = parameterIndex(table, ReferenceChain::kCutoffId);
    const std::uint32_t resonance = parameterIndex(table, ReferenceChain::kResonanceId);
    const std::uint32_t mode = parameterIndex(table, ReferenceChain::kModeId);
    conformance::Script script;
    script.name = "ReferenceChain";
    script.automation = {{5, frequency, 330.0f},  {700, gain, -6.0f},     {1500, cutoff, 800.0f},
                         {2300, resonance, 4.0f}, {3100, waveform, 2.0f}, {3900, mode, 3.0f},
                         {5000, waveform, 3.0f},  {5001, frequency, 1100.0f}, {6000, mode, 0.0f},
                         {6500, gain, -20.0f}};
    script.bypassToggles = {4400, 5600};
    script.total = 8192;
    script.start = 37;
    // Liveness (check 7): the gain is in decibels, so the level must follow it. No floor against
    // bypass is declared because the chain is free-running - bypassing it leaves the dry path,
    // which for a model with no input is silence, and the check says so rather than passing on it.
    script.liveness.control = gain;
    script.liveness.sweepPlain = {-24.0f, -12.0f, -6.0f, 0.0f, 6.0f};
    script.movingControls.gate = true; // check 9: the framework's own models gate it
    return script;
}

} // namespace

KEEL_TEST(conformance_processor_reference_chain) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<examples::ReferenceChain>(nrt, link); },
        referenceChainScript());
}

// ---- Granular sketch ------------------------------------------------------------------------------

namespace {

/// An effect of its live input (granular_sketch.hpp), so the script carries no events. The cloud reads
/// 20 ms behind the write head from the first control tick, so it sounds early; pitch and its
/// randomisation, reverse probability, the window, its shape and the pan spread move, the freeze
/// engages and releases, and the mix and gain move between control ticks.
conformance::Script granularSketchScript() {
    using examples::GranularSketch;
    const params::Table& table = GranularSketch::table();
    conformance::Script script;
    script.name = "GranularSketch";
    script.automation = {{0, parameterIndex(table, GranularSketch::kDelayId), 20.0f},
                         {0, parameterIndex(table, GranularSketch::kSprayId), 10.0f},
                         {0, parameterIndex(table, GranularSketch::kDensityId), 150.0f},
                         {0, parameterIndex(table, GranularSketch::kSizeId), 40.0f},
                         {3000, parameterIndex(table, GranularSketch::kPitchId), 7.0f},
                         {3001, parameterIndex(table, GranularSketch::kPitchRandomId), 5.0f},
                         {4000, parameterIndex(table, GranularSketch::kReverseId), 0.5f},
                         {4500, parameterIndex(table, GranularSketch::kWindowId), 2.0f},
                         {4501, parameterIndex(table, GranularSketch::kShapeId), 0.8f},
                         {5000, parameterIndex(table, GranularSketch::kPanRandomId), 1.0f},
                         {6000, parameterIndex(table, GranularSketch::kFreezeId), 1.0f},
                         {7003, parameterIndex(table, GranularSketch::kMixId), 0.6f},
                         {9000, parameterIndex(table, GranularSketch::kFreezeId), 0.0f},
                         {9517, parameterIndex(table, GranularSketch::kGainId), -6.0f}};
    script.bypassToggles = {10000, 11000};
    script.total = 12000;
    script.start = 13;
    // Liveness (check 7): a cloud of grains is a stochastic thing, so the tolerance is wider than a
    // gain's - what is being asserted is that turning the output up does not turn the cloud down.
    // The sweep renders twice as long as the script, which moves its window past the freeze and
    // thaw rather than lengthening it: the cloud reads 20 ms behind the write head and the script
    // freezes it at 6000 and releases at 9000, so the last 4096 frames of 24000 are well clear of
    // both. This is the field that lets a slow model put its window late without making the other
    // five checks render the same length.
    script.liveness.control = parameterIndex(table, GranularSketch::kGainId);
    script.liveness.sweepPlain = {-24.0f, -12.0f, -6.0f, 0.0f};
    script.liveness.maxFallDb = 2.0;
    script.liveness.total = 24000;
    script.movingControls.gate = true; // check 9: the framework's own models gate it
    return script;
}

} // namespace

KEEL_TEST(conformance_processor_granular_sketch) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<examples::GranularSketch>(nrt, link); },
        granularSketchScript());
}

// ---- Spectral freeze ------------------------------------------------------------------------------

namespace {

/// An effect of its input with 2 047 frames of latency (spectral_freeze.hpp), so the script carries
/// no events and engages bypass only once the delayed input has sounded; the framework's dry path is
/// delayed by that latency too. The freeze engages and releases, the shift moves the held and the
/// live spectrum, and the mix and gain move between control ticks.
conformance::Script spectralFreezeScript() {
    using examples::SpectralFreeze;
    const params::Table& table = SpectralFreeze::table();
    conformance::Script script;
    script.name = "SpectralFreeze";
    script.automation = {{4000, parameterIndex(table, SpectralFreeze::kFreezeId), 1.0f},
                         {5500, parameterIndex(table, SpectralFreeze::kShiftId), 7.0f},
                         {7001, parameterIndex(table, SpectralFreeze::kMixId), 0.5f},
                         {9000, parameterIndex(table, SpectralFreeze::kFreezeId), 0.0f},
                         {9500, parameterIndex(table, SpectralFreeze::kShiftId), -5.0f},
                         {10003, parameterIndex(table, SpectralFreeze::kGainId), -6.0f}};
    script.bypassToggles = {11000, 12500};
    script.total = 14000;
    script.start = 29;
    // Liveness (check 7): the output gain, not the freeze or the mix. Freeze and mix change what
    // the spectrum IS rather than how much of it there is, so a level sweep over them would be
    // asserting something that is not true of this model.
    script.liveness.control = parameterIndex(table, SpectralFreeze::kGainId);
    script.liveness.sweepPlain = {-24.0f, -12.0f, -6.0f, 0.0f};
    script.movingControls.gate = true; // check 9: the framework's own models gate it
    return script;
}

} // namespace

KEEL_TEST(conformance_processor_spectral_freeze) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<examples::SpectralFreeze>(nrt, link); },
        spectralFreezeScript());
}

// ---- Poly synth -----------------------------------------------------------------------------------

namespace {

/// A note address with a host note id on channel 0 (`key` -1 addresses the id alone).
[[nodiscard]] events::NoteId synthNote(std::int16_t key, std::int32_t id) noexcept {
    return conformance::Script::noteOf(key, id);
}

/// What poly_synth.hpp documents that the synth reads, landing on the control grid: notes with ids,
/// a note shorter than a block, per-note tuning, the modulation wheel, pitch bend and channel
/// pressure, a twelve-note chord that fills more than one voice chunk, and a burst of 36 notes into
/// 32 voices that steals; unison, detune and spread, the waveform, the filter and the envelope times
/// move under automation. The state round trip also carries a matrix edit, the synth's own state.
conformance::Script polySynthScript() {
    using examples::PolySynth;
    const params::Table& table = PolySynth::table();
    conformance::Script script;
    script.name = "PolySynth";
    script.noteOn(100, 60, 0.8f, 1);
    script.noteOn(130, 67, 0.6f, 2);
    script.events.push_back(events::Event::makeExpression(700, synthNote(-1, 2), events::ExpressionKind::Tuning, 1.5));
    script.noteOff(900, 60, 0.5f, 1);
    script.noteOn(1500, 72, 0.9f, 3);
    script.noteOff(1517, 72, 0.5f, 3);
    script.noteOff(2400, 67, 0.5f, 2);
    script.events.push_back(events::Event::makeMidi1(2600, 0xB0, 1, 100, 3));
    for (std::int16_t k = 0; k < 12; ++k) {
        script.noteOn(3000, static_cast<std::int16_t>(48 + k), 0.7f, 10 + k);
    }
    script.events.push_back(events::Event::makeMidi1(3500, 0xE0, 0x00, 0x50, 3));
    for (std::int16_t k = 0; k < 12; ++k) {
        script.noteOff(static_cast<base::Frames>(4700 + 25 * k), static_cast<std::int16_t>(48 + k), 0.5f, 10 + k);
    }
    for (std::int16_t k = 0; k < 36; ++k) {
        script.noteOn(static_cast<base::Frames>(5200 + 3 * k), static_cast<std::int16_t>(36 + k), 0.5f + 0.01f * static_cast<float>(k), 100 + k);
    }
    script.events.push_back(events::Event::makeMidi1(6100, 0xD0, 90, 0, 2));
    for (std::int16_t k = 0; k < 36; ++k) {
        script.noteOff(static_cast<base::Frames>(7000 + 7 * k), static_cast<std::int16_t>(36 + k), 0.4f, 100 + k);
    }
    script.automation = {{1234, parameterIndex(table, PolySynth::kCutoffId), 600.0f},
                         {2000, parameterIndex(table, PolySynth::kUnisonId), 3.0f},
                         {2001, parameterIndex(table, PolySynth::kDetuneId), 30.0f},
                         {2002, parameterIndex(table, PolySynth::kSpreadId), 1.0f},
                         {4000, parameterIndex(table, PolySynth::kWaveformId), 2.0f},
                         {4100, parameterIndex(table, PolySynth::kResonanceId), 3.0f},
                         {4200, parameterIndex(table, PolySynth::kFilterEnvId), -2.0f},
                         {4300, parameterIndex(table, PolySynth::kAttackId), 0.05f},
                         {4400, parameterIndex(table, PolySynth::kDecayId), 0.5f},
                         {4401, parameterIndex(table, PolySynth::kSustainId), 0.4f},
                         {4402, parameterIndex(table, PolySynth::kReleaseId), 0.1f},
                         {8000, parameterIndex(table, PolySynth::kGainId), -3.0f}};
    script.bypassToggles = {9000, 10000};
    script.editState = [](processor::Instance& instance) {
        examples::PolySynth* synth = instance.modelAs<examples::PolySynth>();
        if (synth != nullptr && synth->matrix().connection(1) != nullptr) {
            synth->matrix().connection(1)->depth = 0.25f; // the LFO into the cutoff
            static_cast<void>(synth->commitMatrix());
        }
    };
    script.total = 12000;
    script.start = 11;
    // Liveness (check 7): the tail of this script is 36 notes releasing, so the level there is the
    // release tail rather than a steady state - which is exactly where a synth that stopped
    // sounding would still pass "some sample is non-zero". Turning the output gain up must raise
    // it. Both band edges are declared here rather than left to the defaults, because a model whose
    // content sits in a bounded band - a formant, a body resonance - is the case the pair exists
    // for, and this script's notes run from 36 to 83, whose fundamentals and first harmonics are
    // inside 50 to 8000 Hz.
    script.liveness.control = parameterIndex(table, PolySynth::kGainId);
    script.liveness.sweepPlain = {-24.0f, -12.0f, -6.0f, 0.0f};
    script.liveness.lowHz = 50.0;
    script.liveness.highHz = 8000.0;
    script.movingControls.gate = true; // check 9: the framework's own models gate it
    return script;
}

} // namespace

// The poly synth was RS-9's first finding (2026-09-16): its reset() left mod::Runtime's per-voice
// envelopes sounding, so the note after a reset attacked from the old level and reset determinism
// failed at the first sample of the first note (frame 117). mod::Runtime::reset() fixed it.
KEEL_TEST(conformance_processor_poly_synth) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<examples::PolySynth>(nrt, link); }, polySynthScript());
}

namespace {

/// Routes the three performance controllers the synth reads into its sound - the modulation wheel into
/// the cutoff, channel pressure into the gain, pitch bend into the resonance - so that a change landing
/// at the wrong tick is heard: the default matrix routes none of them. False when the matrix refuses an
/// edit. Before configure, which compiles the matrix.
[[nodiscard]] bool routeControllers(examples::PolySynth& synth) {
    using examples::PolySynth;
    struct Route {
        const char* name;
        std::uint32_t controller;
        params::Id destination;
        float depth;
        mod::Polarity polarity;
    };
    const Route routes[] = {{"Mod wheel", 1, PolySynth::kCutoffId, 0.5f, mod::Polarity::Unipolar},
                            {"Pressure", mod::kControllerAfterTouch, PolySynth::kGainId, 0.2f, mod::Polarity::Unipolar},
                            {"Bend", mod::kControllerPitchBend, PolySynth::kResonanceId, 0.3f, mod::Polarity::Bipolar}};
    for (const Route& route : routes) {
        const base::Result<std::uint32_t> source =
            synth.matrix().addSource(mod::SourceSpec::controllerSource(route.name, route.controller));
        if (!source.ok()) {
            return false;
        }
        const base::Result<std::uint32_t> connection = synth.matrix().addConnection(
            mod::Connection{source.value(), parameterIndex(PolySynth::table(), route.destination), route.depth, route.polarity,
                            mod::Curve::Linear, 0.0f, true});
        if (!connection.ok()) {
            return false;
        }
    }
    return true;
}

/// A block of controller traffic (backlog row 116): the modulation wheel rising, channel pressure falling
/// and pitch bend in a triangle, each every 16 frames through the first 4096 frames, over a held chord -
/// 768 messages, under the 1024 events a VST3 or CLAP host block brings (events::kBlockEventCapacity).
/// The synth stamps each with its control tick as the block arrives (PolySynth::prepareBlock), so one
/// maximum block queues three changes for each of its 128 ticks in mod::Runtime, 384, where single
/// frames queue three. Until 2026-09-23 that queue held 256 and landed the rest early, so the
/// maximum-block plans heard the controllers ahead of their ticks; the script was written against
/// that queue and fails block-partition independence on it.
conformance::Script polySynthControllerScript() {
    using examples::PolySynth;
    const params::Table& table = PolySynth::table();
    conformance::Script script;
    script.name = "PolySynth with its controllers every 16 frames";
    for (std::int16_t k = 0; k < 4; ++k) {
        script.noteOn(0, static_cast<std::int16_t>(48 + 7 * k), 0.8f, 1 + k);
    }
    for (std::uint32_t k = 0; k < 256; ++k) {
        const auto frame = static_cast<base::Frames>(16 * k);
        const auto rising = static_cast<std::uint8_t>(k * 127 / 255);
        const std::uint32_t bend = (k < 128 ? k : 255 - k) * 128;
        script.events.push_back(events::Event::makeMidi1(frame, 0xB0, 1, rising, 3));
        script.events.push_back(events::Event::makeMidi1(frame, 0xD0, static_cast<std::uint8_t>(127 - rising), 0, 2));
        script.events.push_back(events::Event::makeMidi1(frame, 0xE0, static_cast<std::uint8_t>(bend & 0x7F),
                                                         static_cast<std::uint8_t>(bend >> 7), 3));
    }
    for (std::int16_t k = 0; k < 4; ++k) {
        script.noteOff(6000, static_cast<std::int16_t>(48 + 7 * k), 0.5f, 1 + k);
    }
    // Two values off the tick grid, so the state round trip has something to carry, and the host's flush
    // (check 3) lands among the controllers.
    script.automation = {{1003, parameterIndex(table, PolySynth::kCutoffId), 900.0f},
                         {5003, parameterIndex(table, PolySynth::kResonanceId), 2.0f}};
    script.maxFrames = 4096;
    script.total = 8192;
    script.start = 11;
    script.liveness.reasonOff = "the PolySynth script sweeps the gain; this one holds the controller path under block plans";
    script.movingControls.reasonOff = "the PolySynth script moves every control; this one moves the controllers";
    return script;
}

} // namespace

KEEL_TEST(conformance_processor_poly_synth_controllers) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    {
        std::unique_ptr<processor::Instance> probe = processor::Instance::create<examples::PolySynth>(nrt, link);
        examples::PolySynth* synth = probe->modelAs<examples::PolySynth>();
        KEEL_REQUIRE(synth != nullptr && routeControllers(*synth));
    }
    conformance::runProcessorConformance(
        ctx, nrt,
        [&]() {
            std::unique_ptr<processor::Instance> instance = processor::Instance::create<examples::PolySynth>(nrt, link);
            static_cast<void>(routeControllers(*instance->modelAs<examples::PolySynth>()));
            return instance;
        },
        polySynthControllerScript());
}
