#include <keel/render/run.hpp>

#include <keel/base/path.hpp>
#include <keel/render/registry.hpp>
#include <keel/state/binary_codec.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/state/tree.hpp>

#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <sstream>
#include <string_view>

namespace keel::render {
namespace {

// Paths are UTF-8 text (keel/base/path.hpp); a command line's in the code page reads as before.
std::string resolvePath(const Scenario& scenario, const std::string& path) {
    const std::filesystem::path p = base::pathFromUtf8(path);
    if (p.is_absolute() || scenario.baseDir.empty()) {
        return base::utf8FromPath(p);
    }
    return base::utf8FromPath(base::pathFromUtf8(scenario.baseDir) / p);
}

bool wantsBinary(const std::string& path) {
    std::string extension = base::utf8FromPath(base::pathFromUtf8(path).extension());
    for (char& c : extension) {
        c = static_cast<char>((c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c);
    }
    return extension == ".bin" || extension == ".chunk" || extension == ".klst";
}

bool loadInstanceState(processor::Instance& instance, const std::string& path, RenderResult& out, std::string& error) {
    std::ifstream stream(base::pathFromUtf8(path), std::ios::binary);
    if (!stream) {
        error = "cannot open state file '" + path + "'";
        return false;
    }
    std::stringstream buffer;
    buffer << stream.rdbuf();
    const std::string bytes = buffer.str();
    // Use the product's shared loader, including preset-envelope validation and schema migration.
    const auto raw = std::as_bytes(std::span(bytes));
    if (const base::Status loaded = instance.loadBytes(raw, processor::StateContext::Preset); !loaded.ok()) {
        error = "cannot apply state from '" + path + "': " + loaded.error().message;
        return false;
    }
    out.stateLoaded = true;
    return true;
}

bool saveInstanceState(const processor::Instance& instance, const std::string& path, RenderResult& out, std::string& error) {
    state::Tree tree;
    instance.save(tree, processor::StateContext::Preset);
    std::ofstream stream(base::pathFromUtf8(path), std::ios::binary | std::ios::trunc);
    if (!stream) {
        error = "cannot open state file '" + path + "' for writing";
        return false;
    }
    if (wantsBinary(path)) {
        const std::vector<std::byte> bytes = state::binary::encode(tree);
        stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    } else {
        const std::string text = state::json::encode(tree, true);
        stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    stream.flush();
    if (!stream) {
        error = "cannot write state file '" + path + "'";
        return false;
    }
    out.stateSaved = true;
    return true;
}

bool resolveParam(const processor::Instance& instance, const std::string& text, std::uint32_t& index) {
    if (!text.empty() && text.find_first_not_of("0123456789") == std::string::npos && text.size() <= 9) {
        index = static_cast<std::uint32_t>(std::stoul(text));
        return index < instance.parameters().size();
    }
    const std::optional<std::uint32_t> found = instance.parameters().indexOf(std::string_view(text));
    if (!found.has_value()) {
        return false;
    }
    index = *found;
    return true;
}

[[nodiscard]] base::SamplePosition toFrames(double seconds, double sampleRate) {
    return static_cast<base::SamplePosition>(std::llround(seconds * sampleRate));
}

/// "2 parameters: gain.gain, gain.mute" - what the hosted model's table holds, for a refusal.
std::string describeTable(const params::Table& table) {
    std::string text = std::to_string(table.size()) + (table.size() == 1 ? " parameter" : " parameters");
    const char* separator = ": ";
    for (const auto& parameter : table.descriptors()) {
        text += separator;
        text += parameter.id.text;
        separator = ", ";
    }
    return text;
}

/// The repair a refusal names. keel-render carries every registered model's parameter table from
/// link time, so after a model change a build of the product and its tests alone leaves the binary
/// hosting the old model; its one tell used to be a note that an automation lane matched nothing,
/// which reads as a scenario typo (Bad Memory, 2026-09-19).
constexpr const char* kStaleRenderer =
    "If the model has it in source, this keel-render was linked before the change: rebuild the keel_render_tool "
    "target (keel_render is the renderer library, keel_render_tool the binary)";

} // namespace

bool runScenario(const Scenario& scenario, const RunOptions& options, RenderResult& out, std::string& error) {
    AudioFile input;
    if (!scenario.inputPath.empty()) {
        if (!readWav(resolvePath(scenario, scenario.inputPath), input, error)) {
            return false;
        }
    }
    AudioFile sidechain;
    if (!scenario.sidechainPath.empty()) {
        if (!readWav(resolvePath(scenario, scenario.sidechainPath), sidechain, error)) {
            return false;
        }
    }
    return runScenario(scenario, input, sidechain, options, out, error);
}

bool runScenario(const Scenario& scenario, const AudioFile& input, const RunOptions& options, RenderResult& out,
                 std::string& error) {
    const AudioFile none;
    return runScenario(scenario, input, none, options, out, error);
}

bool runScenario(const Scenario& scenario, const AudioFile& input, const AudioFile& sidechain,
                 const RunOptions& options, RenderResult& out, std::string& error) {
    out = RenderResult{};
    registerBuiltinModels();
    const base::NonRealtime nrt;
    processor::HostLink& host = processor::nullHostLink();
    std::unique_ptr<processor::Instance> instance = createInstance(scenario.model, nrt, host, scenario.controls);
    if (!instance) {
        error = "unknown model '" + scenario.model + "' (use --list)";
        return false;
    }
    const processor::Spec& spec = instance->spec();
    out.stateModuleId = spec.stateSchema.moduleId;

    // A scenario written against a table the hosted model does not have is refused, not rendered:
    // an audition of the wrong model is worse than none.
    if (!scenario.parameters.empty()) {
        const params::Table& table = instance->parameters();
        std::string missing;
        for (const std::string& id : scenario.parameters) {
            if (!table.indexOf(std::string_view(id)).has_value()) {
                missing += missing.empty() ? "" : ", ";
                missing += id;
            }
        }
        if (!missing.empty()) {
            error = "the scenario names parameters the hosted model '" + scenario.model + "' does not have: " + missing +
                    "; the model has " + describeTable(table) + ". " + kStaleRenderer;
            return false;
        }
        std::string extra;
        for (const auto& parameter : table.descriptors()) {
            const std::string_view id(parameter.id.text);
            if (id.starts_with("keel.")) {
                continue; // the Instance's own (the bypass): the same in every binary, so never a tell
            }
            bool listed = false;
            for (const std::string& wanted : scenario.parameters) {
                listed = listed || wanted == id;
            }
            if (!listed) {
                extra += extra.empty() ? "" : ", ";
                extra += id;
            }
        }
        if (!extra.empty()) {
            const std::string message =
                "the hosted model '" + scenario.model + "' has parameters the scenario does not list: " + extra;
            if (options.strictParameters) {
                error = message + " (refused under strict parameters; the scenario predates them, or the binary does). " + kStaleRenderer;
                return false;
            }
            out.notes.push_back(message + "; the scenario predates them, or the binary does");
        }
    }

    const bool haveInput = input.numChannels() > 0;
    const double sampleRate = haveInput && input.sampleRate > 0.0 && !scenario.layoutGiven ? input.sampleRate : scenario.sampleRate;
    audio::ChannelLayout layout = audio::ChannelLayout::stereo();
    if (scenario.layoutGiven) {
        static_cast<void>(parseLayout(scenario.layout, layout));
    } else if (haveInput) {
        layout = input.numChannels() == 1 ? audio::ChannelLayout::mono()
                 : input.numChannels() == 2 ? audio::ChannelLayout::stereo()
                                            : audio::ChannelLayout::discrete(input.numChannels());
    }

    std::vector<processor::BusConfig> buses;
    for (const processor::BusSpec& bus : spec.buses) {
        buses.push_back(processor::BusConfig{bus.supports(layout) ? layout : bus.defaultLayout(), true});
    }
    // Paired buses follow their partner.
    for (std::size_t i = 0; i < spec.buses.size(); ++i) {
        if (spec.buses[i].pairedWith != processor::BusSpec::kNoPair) {
            const audio::ChannelLayout& partner = buses[spec.buses[i].pairedWith].layout;
            buses[i].layout = spec.buses[i].supports(partner) ? partner : spec.buses[i].defaultLayout();
        }
    }
    processor::Configure configure;
    configure.sampleRate = sampleRate;
    configure.maxFrames = scenario.maxFrames;
    configure.buses = std::span<const processor::BusConfig>(buses.data(), buses.size());
    configure.mode = processor::RenderMode::Offline;
    configure.nrt = &nrt;
    if (const base::Status configured = instance->configure(configure); !configured.ok()) {
        error = std::string("configure failed: ") + configured.error().message;
        return false;
    }
    if (!options.loadStatePath.empty() && !loadInstanceState(*instance, options.loadStatePath, out, error)) {
        return false;
    }
    if (const base::Status activated = instance->activate(); !activated.ok()) {
        error = std::string("activate failed: ") + activated.error().message;
        return false;
    }

    const std::int64_t totalFrames = haveInput ? input.numFrames() : static_cast<std::int64_t>(std::llround(scenario.durationSeconds * sampleRate));
    Timeline timeline;
    for (const ScenarioNote& note : scenario.notes) {
        if (note.on) {
            timeline.noteOn(toFrames(note.seconds, sampleRate), note.key, note.velocity, note.channel, note.id);
        } else {
            timeline.noteOff(toFrames(note.seconds, sampleRate), note.key, note.velocity, note.channel, note.id);
        }
    }
    for (const ScenarioLane& lane : scenario.automation) {
        std::uint32_t index = 0;
        if (!resolveParam(*instance, lane.param, index)) {
            // Not a note and a render of whatever the binary hosts: a refusal naming everything
            // needed to see which of the two is stale.
            error = "automation lane '" + lane.param + "' matches no parameter of the hosted model '" + scenario.model +
                    "', which has " + describeTable(instance->parameters()) + ". " + kStaleRenderer;
            return false;
        }
        for (const ScenarioPoint& point : lane.points) {
            timeline.point(toFrames(point.seconds, sampleRate), index, static_cast<float>(point.value));
        }
    }
    timeline.transport = scenario.transport;
    timeline.sort();

    // The input feeds the main input bus; a model without one (an instrument) renders `duration`.
    AudioFile source;
    const std::uint32_t mainInputChannels = [&] {
        for (std::size_t i = 0; i < spec.buses.size(); ++i) {
            if (spec.buses[i].direction == processor::BusDirection::Input && spec.buses[i].kind == processor::BusKind::Main) {
                return buses[i].layout.channelCount();
            }
        }
        return std::uint32_t{0};
    }();
    if (haveInput && mainInputChannels > 0) {
        source.sampleRate = sampleRate;
        source.resize(mainInputChannels, totalFrames);
        for (std::uint32_t c = 0; c < mainInputChannels && c < input.numChannels(); ++c) {
            source.channels[c] = input.channels[c];
        }
    }

    // One file per input bus, in the Spec order of the input buses (ADR-0049 rule 5): the main path
    // first, the model's sidechain bus where the scenario named one.
    std::vector<const AudioFile*> inputs;
    std::uint32_t sidechainOrdinal = processor::BusSpec::kNoPair;
    for (std::size_t i = 0; i < spec.buses.size(); ++i) {
        if (spec.buses[i].direction != processor::BusDirection::Input) {
            continue;
        }
        if (spec.buses[i].kind == processor::BusKind::Sidechain && sidechainOrdinal == processor::BusSpec::kNoPair) {
            sidechainOrdinal = static_cast<std::uint32_t>(inputs.size());
        }
        inputs.push_back(nullptr);
    }
    if (!inputs.empty()) {
        inputs[0] = &source;
    }
    if (sidechain.numChannels() != 0) {
        if (sidechainOrdinal == processor::BusSpec::kNoPair) {
            error = "the scenario gives a sidechain input, but model '" + scenario.model + "' has no sidechain bus";
            instance->deactivate();
            return false;
        }
        inputs[sidechainOrdinal] = &sidechain;
    }

    const bool ok = render(*instance, scenario.blocks, timeline, options.render, std::span<const AudioFile* const>(inputs.data(), inputs.size()), totalFrames, out.output, out.stats, error);
    const bool saved = ok && !options.saveStatePath.empty() ? saveInstanceState(*instance, options.saveStatePath, out, error) : true;
    instance->deactivate();
    return ok && saved;
}

} // namespace keel::render
