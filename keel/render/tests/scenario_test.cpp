// Scenario parsing and the end-to-end scenario runner.

#include <keel/render/run.hpp>
#include <keel/render/scenario.hpp>
#include <keel/state/binary_codec.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/testing/test.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>

using namespace keel;
using keel::render::AudioFile;
using keel::render::Scenario;

namespace {

std::string scratchPath(const char* name) {
    // One file set per test process: suites of two build legs run side by side and must not race
    // on the same names (as keel/ui/hotreload/tests/reload_test.cpp).
    static const std::string suffix = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    return (std::filesystem::temp_directory_path() / (suffix + "-" + name)).string();
}

} // namespace

KEEL_TEST(render_loads_preset_envelopes_before_activation) {
    // The same preset envelope that the app and plug-ins accept, in both supported codecs.
    auto preset = state::json::decode(R"({"format":"keel-preset","formatVersion":1,
        "meta":{"name":"Quiet"},"modules":{"format":"keel-instance","formatVersion":1,
        "parameters":{"gain.gain":0.375},"gain":{"version":1}}})");
    KEEL_REQUIRE(preset.ok());
    Scenario scenario;
    scenario.model = "keel.Gain";
    AudioFile input;
    input.sampleRate = 48000.0;
    input.resize(2, 1000);
    for (auto& channel : input.channels) {
        for (auto& sample : channel) {
            sample = 0.25f;
        }
    }
    render::RunOptions options;
    options.loadStatePath = scratchPath("keel-render-envelope.keelpreset");
    const auto write = [&](bool binary) {
        std::ofstream file(options.loadStatePath, std::ios::binary | std::ios::trunc);
        if (binary) {
            const auto bytes = state::binary::encode(preset.value());
            file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        } else {
            file << state::json::encode(preset.value(), false);
        }
        file.flush();
        return file.good();
    };
    for (const bool binary : {false, true}) {
        preset.value().set("formatVersion", std::int64_t{1});
        KEEL_REQUIRE(write(binary));
        render::RenderResult result;
        std::string error;
        KEEL_REQUIRE(render::runScenario(scenario, input, options, result, error));
        KEEL_CHECK(result.stateLoaded);
        KEEL_REQUIRE_EQ(result.output.numFrames(), 1000);
        KEEL_CHECK_EQ(result.output.at(0, 0), 0.25f * 0.375f);
        KEEL_CHECK_EQ(result.output.at(1, 999), 0.25f * 0.375f);
        KEEL_CHECK_EQ(result.stats.nonFiniteSamples, 0u);

        preset.value().set("formatVersion", std::int64_t{99});
        KEEL_REQUIRE(write(binary));
        KEEL_CHECK_FALSE(render::runScenario(scenario, input, options, result, error));
        KEEL_CHECK_FALSE(result.stateLoaded);
        KEEL_CHECK(!error.empty());
    }
    std::filesystem::remove(options.loadStatePath);
}

KEEL_TEST(render_full_scenario_parses) {
    const char* text = R"({
        "model": "keel.Echo",
        "sampleRate": 44100, "maxFrames": 256, "layout": "mono",
        "blocks": { "kind": "sequence", "sizes": [256, 0, 100] },
        "duration": 1.5,
        "inputs": { "main": "audio/in.wav" },
        "controls": { "delaySeconds": 0.1, "feedback": 0.5, "flag": true },
        "notes": [ { "at": 0.1, "on": 60, "velocity": 0.8, "channel": 2, "id": 7 }, { "at": 2.0, "off": 60 } ],
        "automation": [ { "param": "gain.gain", "points": [[0.0, 0.5], [3.0, 1]] }, { "param": 2, "points": [] } ],
        "transport": { "bpm": 120, "playing": true, "ppq": 4.5, "timeSignature": [3, 4], "loopStartPpq": 0, "loopEndPpq": 8 }
    })";
    Scenario s;
    std::string error;
    KEEL_REQUIRE(render::parseScenario(text, "base", s, error));
    KEEL_CHECK(s.model == "keel.Echo");
    KEEL_CHECK_EQ(s.sampleRate, 44100.0);
    KEEL_CHECK_EQ(s.maxFrames, 256u);
    KEEL_CHECK(s.layout == "mono");
    KEEL_CHECK(s.layoutGiven);
    KEEL_CHECK(s.blocks.kind == render::BlockPlan::Kind::Sequence);
    KEEL_REQUIRE_EQ(s.blocks.sizes.size(), 3u);
    KEEL_CHECK_EQ(s.blocks.sizes[1], 0u);
    KEEL_CHECK_EQ(s.durationSeconds, 1.5);
    KEEL_CHECK(s.inputPath == "audio/in.wav");
    KEEL_CHECK(s.baseDir == "base");
    KEEL_CHECK_EQ(s.controls.at("delaySeconds"), 0.1);
    KEEL_CHECK_EQ(s.controls.at("flag"), 1.0);
    KEEL_REQUIRE_EQ(s.notes.size(), 2u);
    KEEL_CHECK(s.notes[0].on);
    KEEL_CHECK_EQ(s.notes[0].key, 60);
    KEEL_CHECK_EQ(s.notes[0].channel, 2);
    KEEL_CHECK_EQ(s.notes[0].id, 7);
    KEEL_CHECK_NEAR(s.notes[0].velocity, 0.8f, 1e-6f);
    KEEL_CHECK_FALSE(s.notes[1].on);
    KEEL_REQUIRE_EQ(s.automation.size(), 2u);
    KEEL_CHECK(s.automation[0].param == "gain.gain");
    KEEL_REQUIRE_EQ(s.automation[0].points.size(), 2u);
    KEEL_CHECK_EQ(s.automation[0].points[1].value, 1.0);
    KEEL_CHECK(s.automation[1].param == "2");
    KEEL_REQUIRE(s.transport.has_value());
    KEEL_CHECK_EQ(s.transport->bpm, 120.0);
    KEEL_CHECK(s.transport->playing);
    KEEL_CHECK_EQ(s.transport->ppqPosition, 4.5);
    KEEL_CHECK_EQ(s.transport->timeSignature.numerator, 3);
    KEEL_CHECK(s.transport->hasLoop);
    KEEL_CHECK_EQ(s.transport->loopEndPpq, 8.0);
}

KEEL_TEST(render_minimal_scenario_takes_defaults_and_bad_ones_are_rejected) {
    Scenario s;
    std::string error;
    KEEL_REQUIRE(render::parseScenario("{}", "", s, error));
    KEEL_CHECK(s.model == "keel.Gain");
    KEEL_CHECK_EQ(s.sampleRate, 48000.0);
    KEEL_CHECK_EQ(s.maxFrames, 512u);
    KEEL_CHECK_FALSE(s.layoutGiven);
    KEEL_CHECK(s.blocks.kind == render::BlockPlan::Kind::Fixed);
    KEEL_CHECK_EQ(s.blocks.size, 512u);
    KEEL_CHECK(s.notes.empty());
    KEEL_CHECK_FALSE(s.transport.has_value());

    const char* bad[] = {
        "not json",
        "[1, 2]",
        R"({"blocks": {"kind": "spiral"}})",
        R"({"blocks": {"kind": "sequence", "sizes": [0, 0]}})",
        R"({"blocks": {"kind": "fixed", "size": 9999}})",
        R"({"maxFrames": 0})",
        R"({"layout": "octophonic"})",
        R"({"duration": -1})",
        R"({"notes": [{"at": 0.1}]})",
        R"({"notes": [{"at": -1, "on": 60}]})",
        R"({"notes": [{"at": 0, "on": 200}]})",
        R"({"automation": [{"param": "x"}]})",
        R"({"automation": [{"param": "x", "points": [[1]]}]})",
        R"({"controls": {"a": "text"}})",
        R"({"transport": {"bpm": 0}})",
        R"({"transport": {"timeSignature": [4]}})",
        R"({"transport": 5})",
        R"({"parameters": 5})",
        R"({"parameters": [""]})",
        R"({"parameters": [1]})",
    };
    for (const char* text : bad) {
        error.clear();
        KEEL_CHECK_FALSE(render::parseScenario(text, "", s, error));
        KEEL_CHECK(!error.empty());
    }
}

KEEL_TEST(render_layout_names_parse) {
    audio::ChannelLayout layout;
    KEEL_CHECK(render::parseLayout("stereo", layout));
    KEEL_CHECK(layout == audio::ChannelLayout::stereo());
    KEEL_CHECK(render::parseLayout("5.1", layout));
    KEEL_CHECK_EQ(layout.channelCount(), 6u);
    KEEL_CHECK(render::parseLayout("discrete-4", layout));
    KEEL_CHECK_EQ(layout.channelCount(), 4u);
    KEEL_CHECK(render::parseLayout("ambisonic-1", layout));
    KEEL_CHECK_EQ(layout.channelCount(), 4u);
    KEEL_CHECK_FALSE(render::parseLayout("discrete-", layout));
    KEEL_CHECK_FALSE(render::parseLayout("discrete-0", layout));
    KEEL_CHECK_FALSE(render::parseLayout("quadraphonic", layout));
}

KEEL_TEST(render_scenario_runs_end_to_end_with_automation_state_and_files) {
    Scenario scenario;
    std::string error;
    KEEL_REQUIRE(render::parseScenario(
        R"({"model": "keel.Gain", "maxFrames": 128, "controls": {"latency": 8},
            "automation": [{"param": "gain.gain", "points": [[0.0, 2.0]]}]})",
        "", scenario, error));

    AudioFile input;
    input.sampleRate = 48000.0;
    input.resize(2, 1000);
    for (std::int64_t f = 0; f < 1000; ++f) {
        input.channels[0][static_cast<std::size_t>(f)] = static_cast<float>(f) * 0.0005f;
        input.channels[1][static_cast<std::size_t>(f)] = 0.25f;
    }
    render::RunOptions options;
    options.saveStatePath = scratchPath("keel-render-state.json");
    render::RenderResult result;
    KEEL_REQUIRE(render::runScenario(scenario, input, options, result, error));
    KEEL_REQUIRE_EQ(result.output.numChannels(), 2u);
    KEEL_REQUIRE_EQ(result.output.numFrames(), 1000);
    KEEL_CHECK_NEAR(result.output.at(0, 100), input.at(0, 92) * 2.0f, 1e-6f); // delayed by 8, doubled
    KEEL_CHECK_EQ(result.output.at(1, 7), 0.0f);                              // inside the latency
    KEEL_CHECK_EQ(result.stats.latency, 8u);
    KEEL_CHECK_EQ(result.notes.size(), 0u);
    KEEL_CHECK(result.stateSaved);
    KEEL_CHECK(result.stateModuleId == "gain");

    // The saved state carries the host value; loading it reproduces the doubled render without
    // any automation, in both codecs.
    Scenario plain;
    KEEL_REQUIRE(render::parseScenario(R"({"model": "keel.Gain", "maxFrames": 128, "controls": {"latency": 8}})", "", plain, error));
    render::RunOptions load;
    load.loadStatePath = options.saveStatePath;
    load.saveStatePath = scratchPath("keel-render-state.bin");
    render::RenderResult reloaded;
    KEEL_REQUIRE(render::runScenario(plain, input, load, reloaded, error));
    KEEL_CHECK(reloaded.stateLoaded);
    KEEL_CHECK_NEAR(reloaded.output.at(0, 100), input.at(0, 92) * 2.0f, 1e-6f);
    render::RunOptions loadBinary;
    loadBinary.loadStatePath = load.saveStatePath;
    render::RenderResult fromBinary;
    KEEL_REQUIRE(render::runScenario(plain, input, loadBinary, fromBinary, error));
    KEEL_CHECK(fromBinary.stateLoaded);
    KEEL_CHECK_NEAR(fromBinary.output.at(0, 500), input.at(0, 492) * 2.0f, 1e-6f);
    std::filesystem::remove(options.saveStatePath);
    std::filesystem::remove(load.saveStatePath);

    // No input: the duration decides the length; unknown models are reported.
    Scenario noise;
    KEEL_REQUIRE(render::parseScenario(R"({"model": "keel.Noise", "duration": 0.5, "layout": "mono", "controls": {"level": 0.25}})", "", noise, error));
    render::RenderResult generated;
    KEEL_REQUIRE(render::runScenario(noise, AudioFile{}, render::RunOptions{}, generated, error));
    KEEL_CHECK_EQ(generated.output.numChannels(), 1u);
    KEEL_CHECK_EQ(generated.output.numFrames(), 24000);
    KEEL_CHECK(generated.stats.peak <= 0.25f);
    KEEL_CHECK(generated.stats.rms > 0.05);

    Scenario unknown;
    KEEL_REQUIRE(render::parseScenario(R"({"model": "keel.Missing"})", "", unknown, error));
    render::RenderResult none;
    KEEL_CHECK_FALSE(render::runScenario(unknown, AudioFile{}, render::RunOptions{}, none, error));
    KEEL_CHECK(error.find("unknown model") != std::string::npos);
}

namespace {

AudioFile shortInput() {
    AudioFile input;
    input.sampleRate = 48000.0;
    input.resize(2, 256);
    return input;
}

} // namespace

KEEL_TEST(render_refuses_an_automation_lane_the_hosted_model_cannot_resolve) {
    // Used to be a note and a render. keel-render carries a model's parameter table from link time,
    // so a lane that matches nothing is the one tell of a binary hosting an old model, and a render
    // of that model is an audition of the wrong thing: refused, naming the lane, the model, its
    // table and the target to rebuild (Bad Memory, 2026-09-19).
    Scenario scenario;
    std::string error;
    KEEL_REQUIRE(render::parseScenario(
        R"({"model": "keel.Gain", "automation": [{"param": "gain.gain", "points": [[0.0, 2.0]]}, {"param": "no.such", "points": [[0, 1]]}]})",
        "", scenario, error));
    render::RenderResult result;
    KEEL_CHECK_FALSE(render::runScenario(scenario, shortInput(), render::RunOptions{}, result, error));
    KEEL_CHECK(error.find("'no.such'") != std::string::npos);
    KEEL_CHECK(error.find("'keel.Gain'") != std::string::npos);
    KEEL_CHECK(error.find("3 parameters: gain.gain, gain.mute, keel.bypass") != std::string::npos); // the Instance adds the bypass
    KEEL_CHECK(error.find("keel_render_tool") != std::string::npos);
}

KEEL_TEST(render_checks_a_scenario_parameter_list_against_the_hosted_table) {
    std::string error;
    render::RenderResult result;

    // Every product id listed: a render and no note, whether or not the list carries the bypass
    // the Instance adds to every table (the CLI's lists do; a hand-written one need not).
    for (const char* text : {R"({"model": "keel.Gain", "parameters": ["gain.gain", "gain.mute"]})",
                             R"({"model": "keel.Gain", "parameters": ["gain.gain", "gain.mute", "keel.bypass"]})"}) {
        Scenario complete;
        KEEL_REQUIRE(render::parseScenario(text, "", complete, error));
        KEEL_REQUIRE(complete.parameters.size() >= 2u);
        KEEL_REQUIRE(render::runScenario(complete, shortInput(), render::RunOptions{}, result, error));
        KEEL_CHECK_EQ(result.notes.size(), 0u);
    }

    // An id the model lacks: refused, whatever the options, naming it, the model and the table.
    Scenario stale;
    KEEL_REQUIRE(render::parseScenario(R"({"model": "keel.Gain", "parameters": ["gain.gain", "gain.width"]})", "", stale, error));
    KEEL_CHECK_FALSE(render::runScenario(stale, shortInput(), render::RunOptions{}, result, error));
    KEEL_CHECK(error.find("gain.width") != std::string::npos);
    KEEL_CHECK(error.find("'keel.Gain'") != std::string::npos);
    KEEL_CHECK(error.find("3 parameters: gain.gain, gain.mute, keel.bypass") != std::string::npos);
    KEEL_CHECK(error.find("keel_render_tool") != std::string::npos);

    // A product parameter the model has that the scenario does not list: a note and a render, or a
    // refusal under strict parameters. The bypass is never counted: it is in every binary alike.
    Scenario partial;
    KEEL_REQUIRE(render::parseScenario(R"({"model": "keel.Gain", "parameters": ["gain.gain"]})", "", partial, error));
    KEEL_REQUIRE(render::runScenario(partial, shortInput(), render::RunOptions{}, result, error));
    KEEL_REQUIRE_EQ(result.notes.size(), 1u);
    KEEL_CHECK(result.notes[0].find("gain.mute") != std::string::npos);
    KEEL_CHECK(result.notes[0].find("gain.gain") == std::string::npos);
    KEEL_CHECK(result.notes[0].find("keel.bypass") == std::string::npos);
    render::RunOptions strict;
    strict.strictParameters = true;
    KEEL_CHECK_FALSE(render::runScenario(partial, shortInput(), strict, result, error));
    KEEL_CHECK(error.find("gain.mute") != std::string::npos);
    KEEL_CHECK(error.find("strict") != std::string::npos);
}
