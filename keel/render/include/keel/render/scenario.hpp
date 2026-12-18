#pragma once

#include <keel/base/types.hpp>
#include <keel/events/transport.hpp>
#include <keel/render/block_plan.hpp>
#include <keel/render/registry.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// A render description (ported from Substrate's offline host; parsed with the state JSON codec).
//
//   {
//     "model": "keel.Gain",
//     "sampleRate": 48000, "maxFrames": 512, "layout": "stereo",      // or "mono", "discrete-4", ...
//     "blocks": { "kind": "sequence", "sizes": [512, 0, 100] },       // fixed | sequence | random | pathological
//     "duration": 1.5,                                                 // seconds, when there is no input
//     "inputs": { "main": "audio/in.wav",                               // relative to the scenario file
//                 "sidechain": "audio/key.wav" },                       // the model's sidechain bus
//     "controls": { "latency": 16 },                                   // plain values for the factory
//     "notes": [ { "at": 0.1, "on": 60, "velocity": 0.8, "channel": 0, "id": 7 },
//                { "at": 2.0, "off": 60 } ],                           // "at" in seconds
//     "automation": [ { "param": "gain.gain", "points": [[0.0, 0.5], [3.0, 1.0]] } ],
//     "transport": { "bpm": 120, "playing": true, "ppq": 0, "timeSignature": [4, 4] }
//   }
//
// Automation points are plain values applied at their time (the pipeline's tick rule); "param"
// is an id text or a parameter index, resolved against the instance's table when the scenario
// runs.

namespace keel::render {

struct ScenarioNote {
    double seconds = 0.0;
    bool on = true;
    std::int16_t key = 60;
    float velocity = 1.0f;
    std::int16_t channel = 0;
    std::int32_t id = -1;
};

struct ScenarioPoint {
    double seconds = 0.0;
    double value = 0.0;
};

struct ScenarioLane {
    std::string param;
    std::vector<ScenarioPoint> points;
};

struct Scenario {
    std::string model = "keel.Gain";
    double sampleRate = 48000.0;
    Frames maxFrames = 512;
    std::string layout = "stereo";
    bool layoutGiven = false;       ///< false: an input file's channel count picks the layout
    BlockPlan blocks{};
    double durationSeconds = 1.0;   ///< used when there is no input file
    std::string inputPath;          ///< optional; the main input bus's file, relative to baseDir
    std::string sidechainPath;      ///< optional; the model's sidechain input bus's file (ADR-0049)
    std::string baseDir;
    ControlMap controls;
    std::vector<ScenarioNote> notes;
    std::vector<ScenarioLane> automation;
    /// The parameter ids the scenario was written against, optional; the CLI writes them into every
    /// scenario it generates. runScenario refuses a scenario naming an id the hosted model lacks (a
    /// stale keel-render carrying an old table) and notes ids the model has that the scenario does
    /// not (a model that grew; RunOptions::strictParameters makes that a refusal too).
    std::vector<std::string> parameters;
    std::optional<events::Transport> transport;
};

[[nodiscard]] bool parseScenario(std::string_view jsonText, const std::string& baseDir, Scenario& out, std::string& error);
[[nodiscard]] bool loadScenario(const std::string& path, Scenario& out, std::string& error);

/// "stereo", "mono", "5.1", "7.1", "discrete-N", "ambisonic-N" to a layout; false for others.
[[nodiscard]] bool parseLayout(std::string_view text, audio::ChannelLayout& out);

} // namespace keel::render
