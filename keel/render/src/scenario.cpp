#include <keel/render/scenario.hpp>

#include <keel/base/path.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/state/tree.hpp>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace keel::render {
namespace {

using state::Tree;
using state::Value;

[[nodiscard]] bool number(const Tree& tree, const char* key, double& out) {
    const Value* value = tree.find(key);
    if (value == nullptr) {
        return false;
    }
    if (const double* d = value->asDouble()) {
        out = *d;
        return true;
    }
    if (const std::int64_t* i = value->asInt()) {
        out = static_cast<double>(*i);
        return true;
    }
    if (const bool* b = value->asBool()) {
        out = *b ? 1.0 : 0.0;
        return true;
    }
    return false;
}

[[nodiscard]] bool integer(const Tree& tree, const char* key, std::int64_t fallback, std::int64_t& out, std::string& error) {
    double value = static_cast<double>(fallback);
    if (tree.has(key) && !number(tree, key, value)) {
        error = std::string("'") + key + "' must be a number";
        return false;
    }
    if (!std::isfinite(value) || value != std::floor(value)) {
        error = std::string("'") + key + "' must be an integer";
        return false;
    }
    out = static_cast<std::int64_t>(value);
    return true;
}

[[nodiscard]] bool parseBlocks(const Tree& b, Frames maxFrames, BlockPlan& plan, std::string& error) {
    const std::string kind = b.get<std::string>("kind", "fixed");
    std::int64_t value = 0;
    if (kind == "fixed") {
        plan.kind = BlockPlan::Kind::Fixed;
        if (!integer(b, "size", maxFrames, value, error)) {
            return false;
        }
        plan.size = static_cast<Frames>(value < 0 ? 0 : value);
    } else if (kind == "sequence") {
        plan.kind = BlockPlan::Kind::Sequence;
        plan.sizes.clear();
        const state::Array* sizes = b.findArray("sizes");
        if (sizes == nullptr) {
            error = "blocks.sequence needs a 'sizes' array";
            return false;
        }
        for (const Value& entry : *sizes) {
            const std::int64_t* i = entry.asInt();
            const double* d = entry.asDouble();
            const double size = i != nullptr ? static_cast<double>(*i) : (d != nullptr ? *d : -1.0);
            if (size < 0.0 || size != std::floor(size)) {
                error = "blocks.sizes entries must be non-negative integers";
                return false;
            }
            plan.sizes.push_back(static_cast<Frames>(size));
        }
    } else if (kind == "random") {
        plan.kind = BlockPlan::Kind::Random;
        std::int64_t minSize = 1;
        std::int64_t maxSize = maxFrames;
        std::int64_t seed = 1;
        if (!integer(b, "min", 1, minSize, error) || !integer(b, "max", maxFrames, maxSize, error) ||
            !integer(b, "seed", 1, seed, error)) {
            return false;
        }
        plan.minSize = static_cast<Frames>(minSize < 0 ? 0 : minSize);
        plan.maxSize = static_cast<Frames>(maxSize < 0 ? 0 : maxSize);
        plan.seed = static_cast<std::uint64_t>(seed);
    } else if (kind == "pathological") {
        plan.kind = BlockPlan::Kind::Pathological;
        if (!integer(b, "max", maxFrames, value, error)) {
            return false;
        }
        plan.maxSize = static_cast<Frames>(value < 0 ? 0 : value);
    } else {
        error = "unknown blocks.kind '" + kind + "' (fixed, sequence, random, pathological)";
        return false;
    }
    return true;
}

[[nodiscard]] bool parseControls(const Tree& c, ControlMap& controls, std::string& error) {
    for (std::size_t i = 0; i < c.size(); ++i) {
        double value = 0.0;
        if (!number(c, std::string(c.keyAt(i)).c_str(), value)) {
            error = "control '" + std::string(c.keyAt(i)) + "' must be a number";
            return false;
        }
        controls[std::string(c.keyAt(i))] = value;
    }
    return true;
}

[[nodiscard]] bool parseNotes(const state::Array& notes, std::vector<ScenarioNote>& out, std::string& error) {
    for (const Value& entry : notes) {
        const Tree* n = entry.asTree();
        if (n == nullptr || !n->has("at")) {
            error = "every note needs an 'at' time in seconds";
            return false;
        }
        ScenarioNote note;
        if (!number(*n, "at", note.seconds) || !std::isfinite(note.seconds) || note.seconds < 0.0) {
            error = "notes: 'at' must be a finite, non-negative number of seconds";
            return false;
        }
        const bool on = n->has("on");
        const bool off = n->has("off");
        if (on == off) {
            error = "every note needs exactly one of 'on' or 'off' (a key number)";
            return false;
        }
        std::int64_t key = 0;
        if (!integer(*n, on ? "on" : "off", 0, key, error) || key < 0 || key > 127) {
            error = "note keys must be within [0, 127]";
            return false;
        }
        note.on = on;
        note.key = static_cast<std::int16_t>(key);
        double velocity = on ? 1.0 : 0.5;
        if (n->has("velocity") && !number(*n, "velocity", velocity)) {
            error = "note velocity must be a number";
            return false;
        }
        note.velocity = static_cast<float>(velocity);
        std::int64_t channel = 0;
        std::int64_t id = -1;
        if (!integer(*n, "channel", 0, channel, error) || channel < 0 || channel > 15) {
            error = "note channels must be within [0, 15]";
            return false;
        }
        if (!integer(*n, "id", -1, id, error)) {
            return false;
        }
        note.channel = static_cast<std::int16_t>(channel);
        note.id = static_cast<std::int32_t>(id);
        out.push_back(note);
    }
    return true;
}

[[nodiscard]] bool parseAutomation(const state::Array& lanes, std::vector<ScenarioLane>& out, std::string& error) {
    for (const Value& entry : lanes) {
        const Tree* lane = entry.asTree();
        if (lane == nullptr || !lane->has("param") || lane->findArray("points") == nullptr) {
            error = "every automation lane needs 'param' and 'points'";
            return false;
        }
        ScenarioLane parsed;
        if (const std::string* text = lane->find("param")->asString()) {
            parsed.param = *text;
        } else if (const std::int64_t* index = lane->find("param")->asInt()) {
            parsed.param = std::to_string(*index);
        } else {
            error = "automation param must be an id text or a parameter index";
            return false;
        }
        for (const Value& pointValue : *lane->findArray("points")) {
            const state::Array* pair = pointValue.asArray();
            if (pair == nullptr || pair->size() != 2) {
                error = "automation points must be [seconds, value] pairs";
                return false;
            }
            ScenarioPoint point;
            const auto asNumber = [](const Value& v, double& outValue) {
                if (const double* d = v.asDouble()) {
                    outValue = *d;
                    return true;
                }
                if (const std::int64_t* i = v.asInt()) {
                    outValue = static_cast<double>(*i);
                    return true;
                }
                return false;
            };
            if (!asNumber((*pair)[0], point.seconds) || !asNumber((*pair)[1], point.value) ||
                !std::isfinite(point.seconds) || point.seconds < 0.0) {
                error = "automation: times must be finite, non-negative seconds and values numbers";
                return false;
            }
            parsed.points.push_back(point);
        }
        out.push_back(std::move(parsed));
    }
    return true;
}

[[nodiscard]] bool parseTransport(const Tree& t, events::Transport& transport, std::string& error) {
    transport = events::Transport{};
    transport.hasTempo = true;
    transport.hasPosition = true;
    // A scenario states a tempo and a position in quarter notes, so the musical fields are meaningful; the
    // renderer advances them per block (renderer.cpp).
    transport.hasMusicalPosition = true;
    transport.hasBarPosition = true;
    transport.hasTimeSignature = true;
    double value = 0.0;
    if (number(t, "bpm", value)) {
        transport.bpm = value;
    }
    transport.playing = t.get<bool>("playing", transport.playing);
    transport.recording = t.get<bool>("recording", transport.recording);
    transport.looping = t.get<bool>("looping", transport.looping);
    if (number(t, "ppq", value)) {
        transport.ppqPosition = value;
    }
    if (number(t, "barStartPpq", value)) {
        transport.barStartPpq = value;
    }
    if (number(t, "loopStartPpq", value)) {
        transport.loopStartPpq = value;
        transport.hasLoop = true;
    }
    if (number(t, "loopEndPpq", value)) {
        transport.loopEndPpq = value;
        transport.hasLoop = true;
    }
    if (number(t, "samplePosition", value)) {
        transport.samplePosition = static_cast<base::SamplePosition>(value);
    }
    if (const state::Array* signature = t.findArray("timeSignature")) {
        if (signature->size() != 2 || (*signature)[0].asInt() == nullptr || (*signature)[1].asInt() == nullptr) {
            error = "transport.timeSignature must be [numerator, denominator]";
            return false;
        }
        transport.timeSignature.numerator = static_cast<std::int16_t>(*(*signature)[0].asInt());
        transport.timeSignature.denominator = static_cast<std::int16_t>(*(*signature)[1].asInt());
    }
    if (!(transport.bpm > 0.0) || !std::isfinite(transport.bpm)) {
        error = "transport.bpm must be positive";
        return false;
    }
    return true;
}

} // namespace

bool parseLayout(std::string_view text, audio::ChannelLayout& out) {
    if (text == "mono") {
        out = audio::ChannelLayout::mono();
    } else if (text == "stereo") {
        out = audio::ChannelLayout::stereo();
    } else if (text == "lcr") {
        out = audio::ChannelLayout::lcr();
    } else if (text == "quad") {
        out = audio::ChannelLayout::quad();
    } else if (text == "5.0") {
        out = audio::ChannelLayout::surround50();
    } else if (text == "5.1") {
        out = audio::ChannelLayout::surround51();
    } else if (text == "7.0") {
        out = audio::ChannelLayout::surround70();
    } else if (text == "7.1") {
        out = audio::ChannelLayout::surround71();
    } else if (text == "7.1.4") {
        out = audio::ChannelLayout::surround714();
    } else if (text.starts_with("discrete-") || text.starts_with("ambisonic-")) {
        const bool discrete = text.starts_with("discrete-");
        const std::string_view digits = text.substr(discrete ? 9 : 10);
        if (digits.empty()) {
            return false;
        }
        std::uint32_t n = 0;
        for (const char c : digits) {
            if (c < '0' || c > '9' || n > 1000) {
                return false;
            }
            n = n * 10 + static_cast<std::uint32_t>(c - '0');
        }
        if (n == 0) {
            return false;
        }
        out = discrete ? audio::ChannelLayout::discrete(n) : audio::ChannelLayout::ambisonic(static_cast<std::uint8_t>(n));
    } else {
        return false;
    }
    return true;
}

bool parseScenario(std::string_view jsonText, const std::string& baseDir, Scenario& out, std::string& error) {
    const base::Result<Tree> decoded = state::json::decode(jsonText);
    if (!decoded.ok()) {
        error = std::string("scenario JSON is invalid: ") + decoded.error().message;
        return false;
    }
    const Tree& j = decoded.value();
    Scenario s;
    s.baseDir = baseDir;
    s.model = j.get<std::string>("model", s.model);

    double sampleRate = s.sampleRate;
    if (j.has("sampleRate") && (!number(j, "sampleRate", sampleRate) || !(sampleRate > 0.0) || !std::isfinite(sampleRate))) {
        error = "sampleRate must be a positive number";
        return false;
    }
    s.sampleRate = sampleRate;
    std::int64_t maxFrames = s.maxFrames;
    if (!integer(j, "maxFrames", s.maxFrames, maxFrames, error)) {
        return false;
    }
    if (maxFrames < 1 || maxFrames > 65536) {
        error = "maxFrames must be within [1, 65536]";
        return false;
    }
    s.maxFrames = static_cast<Frames>(maxFrames);
    if (j.has("layout")) {
        s.layout = j.get<std::string>("layout", s.layout);
        audio::ChannelLayout layout;
        if (!parseLayout(s.layout, layout)) {
            error = "unknown layout '" + s.layout + "'";
            return false;
        }
        s.layoutGiven = true;
    }

    s.blocks = BlockPlan::fixed(s.maxFrames);
    s.blocks.maxSize = s.maxFrames;
    if (const Tree* blocks = j.findChild("blocks")) {
        if (!parseBlocks(*blocks, s.maxFrames, s.blocks, error)) {
            return false;
        }
    }
    if (!s.blocks.validate(s.maxFrames, error)) {
        return false;
    }

    double duration = s.durationSeconds;
    if (j.has("duration") && (!number(j, "duration", duration) || !std::isfinite(duration) || duration < 0.0)) {
        error = "duration must be a non-negative number of seconds";
        return false;
    }
    s.durationSeconds = duration;
    if (const Tree* inputs = j.findChild("inputs")) {
        // One file per input bus kind (ADR-0049 rule 5). An unknown name is refused rather than
        // ignored: a misspelt "sidchain" that renders silently is worse than a failed render.
        std::string unknown;
        inputs->forEach([&unknown](std::string_view key, const state::Value&) {
            if (unknown.empty() && key != "main" && key != "sidechain") {
                unknown.assign(key);
            }
        });
        if (!unknown.empty()) {
            error = "inputs: unknown input '" + unknown + "' (expected \"main\" or \"sidechain\")";
            return false;
        }
        s.inputPath = inputs->get<std::string>("main", "");
        s.sidechainPath = inputs->get<std::string>("sidechain", "");
    }
    if (const Tree* controls = j.findChild("controls")) {
        if (!parseControls(*controls, s.controls, error)) {
            return false;
        }
    }
    if (j.has("notes")) {
        const state::Array* notes = j.findArray("notes");
        if (notes == nullptr) {
            error = "notes must be an array";
            return false;
        }
        if (!parseNotes(*notes, s.notes, error)) {
            return false;
        }
    }
    if (j.has("automation")) {
        const state::Array* lanes = j.findArray("automation");
        if (lanes == nullptr) {
            error = "automation must be an array";
            return false;
        }
        if (!parseAutomation(*lanes, s.automation, error)) {
            return false;
        }
    }
    if (const Tree* transport = j.findChild("transport")) {
        events::Transport parsed;
        if (!parseTransport(*transport, parsed, error)) {
            return false;
        }
        s.transport = parsed;
    } else if (j.has("transport")) {
        error = "transport must be an object";
        return false;
    }
    if (j.has("parameters")) {
        const state::Array* ids = j.findArray("parameters");
        if (ids == nullptr) {
            error = "parameters must be an array of parameter ids";
            return false;
        }
        for (const Value& entry : *ids) {
            const std::string* text = entry.asString();
            if (text == nullptr || text->empty()) {
                error = "every entry of parameters must be a non-empty parameter id";
                return false;
            }
            s.parameters.push_back(*text);
        }
    }
    out = std::move(s);
    return true;
}

bool loadScenario(const std::string& path, Scenario& out, std::string& error) {
    const std::filesystem::path p = base::pathFromUtf8(path); // UTF-8, keel/base/path.hpp
    std::ifstream in(p, std::ios::binary);
    if (!in) {
        error = "cannot open scenario " + path;
        return false;
    }
    std::stringstream text;
    text << in.rdbuf();
    return parseScenario(text.str(), base::utf8FromPath(p.parent_path()), out, error);
}

} // namespace keel::render
