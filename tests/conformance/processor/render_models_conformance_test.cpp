// The processor conformance template (RS-9) instantiated for the renderer's example models
// (keel/render/examples): the feedback echo and the position-hashed noise. Neither has parameters of
// its own (their controls are constructor arguments from render::ControlMap), so their scripts carry
// the framework bypass alone, and neither reads events.

#include "processor_conformance.hpp"

#include <keel/render/examples/echo_model.hpp>
#include <keel/render/examples/noise_model.hpp>
#include <keel/render/registry.hpp>

using namespace keel;

namespace {

// ---- Echo -----------------------------------------------------------------------------------------

/// A fractional spacing of 590.4 frames (the Hermite read between samples) with feedback high enough
/// that several echoes of the noise input pile up, and bypass across the dry path in between.
conformance::Script shortEchoScript() {
    conformance::Script script;
    script.name = "EchoModel (12.3 ms, feedback 0.7, mix 0.8)";
    script.bypassToggles = {5000, 6000};
    script.total = 8192;
    script.start = 3;
    script.liveness.reasonOff = "the echo takes its spacing, feedback and mix at construction and declares no "
                                "parameters at all, so there is no control to sweep";
    return script;
}

/// The documented defaults: 12 000 frames of spacing, longer than any block, so the first echo
/// arrives after bypass has come and gone.
conformance::Script defaultEchoScript() {
    conformance::Script script;
    script.name = "EchoModel (defaults: 250 ms, feedback 0.4, mix 0.5)";
    script.bypassToggles = {3000, 3700};
    script.total = 16384;
    script.start = 3;
    script.liveness.reasonOff = "the echo takes its spacing, feedback and mix at construction and declares no "
                                "parameters at all, so there is no control to sweep";
    return script;
}

// ---- Noise ----------------------------------------------------------------------------------------

/// A pure function of the absolute position (noise_model.hpp): an unaligned start, and bypass, which
/// fades to silence because the model has no input.
conformance::Script noiseScript(const char* name) {
    conformance::Script script;
    script.name = name;
    script.bypassToggles = {3000, 3500};
    script.total = 4096;
    script.start = 123457;
    script.liveness.reasonOff = "the noise model takes its level and seed at construction and declares no parameters, "
                                "so there is no control to sweep";
    return script;
}

} // namespace

KEEL_TEST(conformance_processor_echo_model) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    const render::ControlMap shortEcho{{"delaySeconds", 0.0123}, {"feedback", 0.7}, {"mix", 0.8}};
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<render::examples::EchoModel>(nrt, link, shortEcho); },
        shortEchoScript());
    const render::ControlMap defaults{};
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<render::examples::EchoModel>(nrt, link, defaults); },
        defaultEchoScript());
}

KEEL_TEST(conformance_processor_noise_model) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    const render::ControlMap defaults{};
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<render::examples::NoiseModel>(nrt, link, defaults); },
        noiseScript("NoiseModel (defaults: level 0.5, seed 1)"));
    const render::ControlMap seeded{{"level", 0.8}, {"seed", 7.0}};
    conformance::runProcessorConformance(
        ctx, nrt, [&]() { return processor::Instance::create<render::examples::NoiseModel>(nrt, link, seeded); },
        noiseScript("NoiseModel (level 0.8, seed 7)"));
}
