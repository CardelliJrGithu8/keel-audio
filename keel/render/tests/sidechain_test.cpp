// A render with a sidechain (docs/adr/0049-sidechain-inputs.md rule 5): one file per input bus by
// kind, refused when it does not fit, padded or trimmed to the render's length, and bit-identical
// under every block plan.

#include <keel/audio/ops.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/processor/testing/sidechain_model.hpp>
#include <keel/render/host_simulator.hpp>
#include <keel/render/registry.hpp>
#include <keel/render/run.hpp>
#include <keel/render/scenario.hpp>
#include <keel/testing/test.hpp>

#include <memory>
#include <string>
#include <vector>

using namespace keel;
using keel::processor::testing::SidechainModel;
using keel::render::AudioFile;
using keel::render::BlockPlan;
using keel::render::RenderResult;
using keel::render::RunOptions;
using keel::render::Scenario;

namespace {

constexpr double kRate = 48000.0;
constexpr std::int64_t kFrames = 4096;

std::unique_ptr<processor::Instance> makeSidechain(const base::NonRealtime& nrt, processor::HostLink& host,
                                                   const render::ControlMap&) {
    return processor::Instance::create<SidechainModel>(nrt, host);
}

/// The probe model under a scenario name. Registration replaces an earlier one, so repeating it
/// across tests is harmless.
void registerProbe() {
    render::registerModel("test.Sidechain", "Adds its sidechain to the main path (ADR-0049 probe)", &makeSidechain);
}

Scenario probeScenario(BlockPlan plan = BlockPlan::fixed(512)) {
    Scenario scenario;
    scenario.model = "test.Sidechain";
    scenario.sampleRate = kRate;
    scenario.maxFrames = 512;
    scenario.layout = "stereo";
    scenario.layoutGiven = true;
    scenario.blocks = plan;
    return scenario;
}

AudioFile file(std::uint32_t channels, std::int64_t frames, float value, double rate = kRate) {
    AudioFile audio;
    audio.sampleRate = rate;
    audio.resize(channels, frames);
    for (std::uint32_t c = 0; c < channels; ++c) {
        for (std::int64_t f = 0; f < frames; ++f) {
            audio.channels[c][static_cast<std::size_t>(f)] = value + static_cast<float>(c);
        }
    }
    return audio;
}

} // namespace

KEEL_TEST(render_a_sidechain_file_feeds_the_sidechain_bus_under_every_block_plan) {
    registerProbe();
    const AudioFile main = file(2, kFrames, 0.25f);
    const AudioFile key = file(2, kFrames, 1.0f);

    RenderResult fixed;
    std::string error;
    KEEL_REQUIRE_EQ(render::runScenario(probeScenario(), main, key, RunOptions{}, fixed, error), true);
    KEEL_REQUIRE(error.empty());
    KEEL_REQUIRE_EQ(fixed.output.numFrames(), kFrames);
    KEEL_CHECK_EQ(fixed.output.channels[0][10], 1.25f); // 0.25 main + 1.0 sidechain
    KEEL_CHECK_EQ(fixed.output.channels[1][10], 3.25f); // 1.25 main + 2.0 sidechain

    // The same render under a block plan that cuts everywhere a host might: bit-identical, because
    // a sidechain is read frame by frame like the main path (RS-12b).
    RenderResult pathological;
    KEEL_REQUIRE_EQ(render::runScenario(probeScenario(BlockPlan::pathological(512)), main, key, RunOptions{},
                                        pathological, error),
                    true);
    RenderResult random;
    KEEL_REQUIRE_EQ(render::runScenario(probeScenario(BlockPlan::random(1, 512, 7)), main, key, RunOptions{}, random,
                                        error),
                    true);
    KEEL_REQUIRE_EQ(pathological.output.numFrames(), kFrames);
    KEEL_REQUIRE_EQ(random.output.numFrames(), kFrames);
    std::int64_t differing = 0;
    for (std::uint32_t c = 0; c < fixed.output.numChannels(); ++c) {
        for (std::int64_t f = 0; f < kFrames; ++f) {
            const std::size_t at = static_cast<std::size_t>(f);
            differing += fixed.output.channels[c][at] != pathological.output.channels[c][at] ? 1 : 0;
            differing += fixed.output.channels[c][at] != random.output.channels[c][at] ? 1 : 0;
        }
    }
    KEEL_CHECK_EQ(differing, std::int64_t{0});
    KEEL_CHECK_EQ(fixed.stats.rtViolations, std::uint64_t{0});
}

KEEL_TEST(render_pads_a_short_sidechain_and_trims_a_long_one) {
    registerProbe();
    const AudioFile main = file(2, kFrames, 0.0f);
    std::string error;

    const AudioFile shortKey = file(2, 1000, 1.0f);
    RenderResult padded;
    KEEL_REQUIRE_EQ(render::runScenario(probeScenario(), main, shortKey, RunOptions{}, padded, error), true);
    KEEL_CHECK_EQ(padded.output.numFrames(), kFrames);      // the main path sets the length
    KEEL_CHECK_EQ(padded.output.channels[0][999], 1.0f);    // the file's last frame
    KEEL_CHECK_EQ(padded.output.channels[0][1000], 0.0f);   // zeros after it, not a repeat or a read past the end
    KEEL_CHECK_EQ(padded.output.channels[0][kFrames - 1], 0.0f);

    const AudioFile longKey = file(2, kFrames * 2, 1.0f);
    RenderResult trimmed;
    KEEL_REQUIRE_EQ(render::runScenario(probeScenario(), main, longKey, RunOptions{}, trimmed, error), true);
    KEEL_CHECK_EQ(trimmed.output.numFrames(), kFrames);
    KEEL_CHECK_EQ(trimmed.output.channels[0][kFrames - 1], 1.0f);
}

KEEL_TEST(render_refuses_a_sidechain_that_does_not_fit_the_bus) {
    registerProbe();
    const AudioFile main = file(2, kFrames, 0.0f);
    RenderResult out;
    std::string error;

    const AudioFile mono = file(1, kFrames, 1.0f);
    KEEL_CHECK_FALSE(render::runScenario(probeScenario(), main, mono, RunOptions{}, out, error));
    KEEL_CHECK(error.find("channels") != std::string::npos);

    const AudioFile wrongRate = file(2, kFrames, 1.0f, 44100.0);
    error.clear();
    KEEL_CHECK_FALSE(render::runScenario(probeScenario(), main, wrongRate, RunOptions{}, out, error));
    KEEL_CHECK(error.find("44100") != std::string::npos);

    // A model without a sidechain bus is told so, rather than rendering as if the file were not there.
    Scenario gain = probeScenario();
    gain.model = "keel.Gain";
    const AudioFile key = file(2, kFrames, 1.0f);
    error.clear();
    KEEL_CHECK_FALSE(render::runScenario(gain, main, key, RunOptions{}, out, error));
    KEEL_CHECK(error.find("no sidechain bus") != std::string::npos);
}

KEEL_TEST(render_scenario_reads_inputs_by_bus_kind_and_refuses_an_unknown_one) {
    Scenario parsed;
    std::string error;
    const std::string good = R"({"model":"test.Sidechain","inputs":{"main":"a.wav","sidechain":"key.wav"}})";
    KEEL_REQUIRE_EQ(render::parseScenario(good, "base", parsed, error), true);
    KEEL_CHECK(parsed.inputPath == "a.wav");
    KEEL_CHECK(parsed.sidechainPath == "key.wav");

    const std::string misspelt = R"({"model":"test.Sidechain","inputs":{"main":"a.wav","sidchain":"key.wav"}})";
    error.clear();
    KEEL_CHECK_FALSE(render::parseScenario(misspelt, "base", parsed, error));
    KEEL_CHECK(error.find("sidchain") != std::string::npos);
}

KEEL_TEST(render_host_simulation_switches_an_optional_bus_off_and_on) {
    // What `keel-render --validate` runs for a model with a sidechain: the bus is deactivated at one
    // reconfiguration and reactivated at the next, with the host feeding it throughout.
    const base::NonRealtime nrt;
    processor::testing::Host host(nrt,
                                  processor::Instance::create<SidechainModel>(nrt, processor::nullHostLink()));
    render::SimulationReport report;
    render::simulateAll(host, kRate, 256, report);
    for (const std::string& failure : report.failures) {
        KEEL_FAIL(failure.c_str());
    }
    KEEL_CHECK(report.ok());
    KEEL_CHECK(report.checks > 0);

    // And the simulation is the reason the model saw both states: a run with the bus off reports a
    // deactivated sidechain to the model.
    host.setBusActive(1, false);
    KEEL_REQUIRE(host.configure(kRate, 256).ok());
    audio::fill(host.input(0), 0.5f);
    audio::fill(host.input(1), 1.0f);
    KEEL_CHECK(host.process(64, 0) != processor::ProcessStatus::Error);
    const SidechainModel* model = host.instance().modelAs<SidechainModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_CHECK_FALSE(model->seen().active);
    KEEL_CHECK_EQ(model->seen().channels, 2u);
    KEEL_CHECK_EQ(model->seen().absoluteSum, 0.0f);
}
