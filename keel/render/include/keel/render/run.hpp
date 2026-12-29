#pragma once

#include <keel/render/audio_file.hpp>
#include <keel/render/renderer.hpp>
#include <keel/render/scenario.hpp>

#include <string>
#include <vector>

// Renders a scenario end to end: creates the model from the registry, configures and activates
// an Instance, loads a state file if asked, builds the timeline, runs the block loop, saves state
// if asked. Non-realtime.

namespace keel::render {

struct RunOptions {
    RenderOptions render;
    /// Instance state or a keel-preset envelope read before activation through Instance::loadBytes.
    /// The codec is detected from the leading bytes (binary magic or JSON). Empty = none.
    std::string loadStatePath;
    /// Instance state written after the render: ".bin"/".chunk"/".klst" select the binary codec,
    /// anything else pretty JSON. Empty = none.
    std::string saveStatePath;
    /// A scenario that lists its "parameters" is always refused when the hosted model lacks one of
    /// them. With this set, a parameter the model has that the scenario does not list refuses it
    /// too, instead of being noted.
    bool strictParameters = false;
};

struct RenderResult {
    AudioFile output;
    RenderStats stats;
    bool stateLoaded = false;
    bool stateSaved = false;
    std::string stateModuleId;
    std::vector<std::string> notes; ///< human-readable remarks (unresolved automation lanes, ...)
};

/// Renders the scenario, loading its input file if it names one.
[[nodiscard]] bool runScenario(const Scenario& scenario, const RunOptions& options, RenderResult& out, std::string& error);

/// Renders the scenario against an in-memory input (tests). An input with zero channels means
/// "no input": silence of scenario.durationSeconds is rendered.
[[nodiscard]] bool runScenario(const Scenario& scenario, const AudioFile& input, const RunOptions& options,
                               RenderResult& out, std::string& error);

/// Renders the scenario against in-memory inputs by bus kind (tests): `main` is the main path and
/// `sidechain` feeds the model's sidechain input bus, as the scenario's "inputs" object does
/// (docs/adr/0049-sidechain-inputs.md rule 5). A sidechain given to a model that has no sidechain
/// bus is an error, not a silent omission.
[[nodiscard]] bool runScenario(const Scenario& scenario, const AudioFile& main, const AudioFile& sidechain,
                               const RunOptions& options, RenderResult& out, std::string& error);

} // namespace keel::render
