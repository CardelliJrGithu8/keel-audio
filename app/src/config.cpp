#include <keel/app/app.hpp>

#include <keel/base/file.hpp>
#include <keel/base/path.hpp>
#include <keel/presets/library.hpp>
#include <keel/state/json_codec.hpp>

#include <cstdlib>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>

namespace keel::app {

namespace {

constexpr const char* kUsage =
    "Usage: <app> [options]\n"
    "  --list-devices           print every audio and MIDI device and exit\n"
    "  --config <file>          read settings from a JSON file (flags after it override; written at exit when new)\n"
    "  --output <id|name>       output device (default: the platform's default output)\n"
    "  --input <id|name>        input device (default: none)\n"
    "  --input-on, --input-off  whether the input reaches the product (default: off in a window when it\n"
    "                           takes audio input, on otherwise)\n"
    "  --rate <hz>              sample rate (default: the device's)\n"
    "  --buffer <frames>        buffer size in frames (default: the device's period)\n"
    "  --channels <n>           output channels (default: all the device has)\n"
    "  --input-channels <n>     input channels\n"
    "  --exclusive              exclusive mode (WASAPI): the device's native format, other applications cut off\n"
    "  --midi-in <id|name>      MIDI input port\n"
    "  --midi-out <id|name>     MIDI output port\n"
    "  --tempo <bpm>            transport tempo (default 120)\n"
    "  --workers <n>            realtime worker threads offered to the product (default 0: none)\n"
    "  --session <file>         session file: loaded at start when present, saved at exit\n"
    "  --preset <file>          load a preset file (.keelpreset) after the session, before --param\n"
    "  --param <id>=<value>     set a parameter by id text, in its own value text (repeatable)\n"
    "  --headless               no window, even when the product has an editor\n"
    "  --profile                block-time report every second (headless) or in the window title\n"
    "  --seconds <n>            stop after n seconds (default: until the window closes or Ctrl+C)\n"
    "  --help                   this text\n";

bool parseDouble(const char* text, double& out) noexcept {
    char* end = nullptr;
    const double value = std::strtod(text, &end);
    if (end == text || *end != '\0') {
        return false;
    }
    out = value;
    return true;
}

bool parseUnsigned(const char* text, std::uint32_t& out) noexcept {
    if (text[0] < '0' || text[0] > '9') {
        return false; // strtoul would accept a sign
    }
    char* end = nullptr;
    const unsigned long value = std::strtoul(text, &end, 10);
    if (end == text || *end != '\0' || value > 0xFFFFFFFFul) {
        return false;
    }
    out = static_cast<std::uint32_t>(value);
    return true;
}

} // namespace

void Config::writeTo(state::Tree& tree) const {
    tree.set("output", outputDevice);
    tree.set("input", inputDevice);
    tree.set("sampleRate", sampleRate);
    tree.set("bufferFrames", static_cast<std::int64_t>(bufferFrames));
    tree.set("outputChannels", static_cast<std::int64_t>(outputChannels));
    tree.set("inputChannels", static_cast<std::int64_t>(inputChannels));
    tree.set("exclusive", exclusive);
    tree.set("midiInput", midiInput);
    tree.set("midiOutput", midiOutput);
    tree.set("tempo", tempo);
    tree.set("workers", static_cast<std::int64_t>(workers));
    tree.set("session", session);
    if (inputEnabled.has_value()) {
        tree.set("inputEnabled", *inputEnabled); // unset stays unset: the shell's default decides
    }
}

void Config::readFrom(const state::Tree& tree) {
    outputDevice = tree.get<std::string>("output", outputDevice);
    inputDevice = tree.get<std::string>("input", inputDevice);
    sampleRate = tree.get<double>("sampleRate", sampleRate);
    if (const std::int64_t* rate = tree.find("sampleRate") != nullptr ? tree.find("sampleRate")->asInt() : nullptr) {
        sampleRate = static_cast<double>(*rate); // a hand-written integer rate
    }
    bufferFrames = tree.get<std::uint32_t>("bufferFrames", bufferFrames);
    outputChannels = tree.get<std::uint32_t>("outputChannels", outputChannels);
    inputChannels = tree.get<std::uint32_t>("inputChannels", inputChannels);
    exclusive = tree.get<bool>("exclusive", exclusive);
    midiInput = tree.get<std::string>("midiInput", midiInput);
    midiOutput = tree.get<std::string>("midiOutput", midiOutput);
    tempo = tree.get<double>("tempo", tempo);
    workers = static_cast<std::uint32_t>(std::max<std::int64_t>(0, tree.get<std::int64_t>("workers", workers)));
    if (const std::int64_t* bpm = tree.find("tempo") != nullptr ? tree.find("tempo")->asInt() : nullptr) {
        tempo = static_cast<double>(*bpm);
    }
    session = tree.get<std::string>("session", session);
    if (tree.has("inputEnabled")) {
        inputEnabled = tree.get<bool>("inputEnabled", inputEnabled.value_or(false));
    }
}

std::string Config::toJson() const {
    state::Tree tree;
    writeTo(tree);
    return state::json::encode(tree, true);
}

base::Status Config::applyJson(std::string_view text) {
    base::Result<state::Tree> tree = state::json::decode(text);
    if (!tree.ok()) {
        return tree.error();
    }
    readFrom(tree.value());
    return {};
}

base::Status Config::load(const base::NonRealtime& nrt, const char* path) {
    base::Result<std::vector<std::byte>> bytes = base::readFile(nrt, path);
    if (!bytes.ok()) {
        return bytes.error();
    }
    return applyJson(std::string_view(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()));
}

base::Status Config::save(const base::NonRealtime& nrt, const char* path) const {
    const std::string text = toJson();
    // Whole or not at all: a crash while the settings are saved leaves the last ones, not an empty file.
    return base::writeFileAtomic(nrt, path, std::span<const std::byte>(reinterpret_cast<const std::byte*>(text.data()), text.size()));
}

const char* usage() noexcept { return kUsage; }

std::string settingsFileFor(const processor::Spec& spec) {
    const std::string preset = presets::defaultUserDirectory(spec.vendor != nullptr ? spec.vendor : "",
                                                             spec.name != nullptr ? spec.name : "");
    if (preset.empty()) {
        return {};
    }
    // Beside the product's Presets folder: <data>/<vendor>/<product>/Standalone.json, the names made
    // safe for a path the same way.
    const std::filesystem::path presetsFolder = base::pathFromUtf8(preset);
    return base::utf8FromPath(presetsFolder.parent_path() / "Standalone.json");
}

base::Result<Options> parseCommandLine(const base::NonRealtime& nrt, int argc, const char* const* argv, const char* settingsFile) {
    Options options;
    // The configuration file first, wherever it appears, so that every flag overrides it.
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--config") == 0) {
            options.configPath = argv[i + 1];
            if (base::fileExists(nrt, argv[i + 1])) {
                KEEL_TRY(options.config.load(nrt, argv[i + 1]));
            }
            break;
        }
    }
    if (!options.configPath.empty()) {
        options.settingsPath = options.configPath;
    } else if (settingsFile != nullptr && *settingsFile != '\0') {
        // What the settings sheet kept last time. A file that no longer parses is not a reason to
        // refuse to start: the defaults stand, and the sheet writes a good one over it.
        options.settingsPath = settingsFile;
        if (base::fileExists(nrt, settingsFile)) {
            Config kept;
            if (kept.load(nrt, settingsFile).ok()) {
                options.config = kept;
            }
        }
    }
    auto value = [&](int& i) -> const char* {
        if (i + 1 >= argc) {
            return nullptr;
        }
        return argv[++i];
    };
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (std::strcmp(arg, "--list-devices") == 0) {
            options.listDevices = true;
        } else if (std::strcmp(arg, "--headless") == 0) {
            options.headless = true;
        } else if (std::strcmp(arg, "--profile") == 0) {
            options.profile = true;
        } else if (std::strcmp(arg, "--help") == 0 || std::strcmp(arg, "-h") == 0) {
            options.help = true;
        } else if (std::strcmp(arg, "--input-on") == 0) {
            options.config.inputEnabled = true;
        } else if (std::strcmp(arg, "--input-off") == 0) {
            options.config.inputEnabled = false;
        } else if (std::strcmp(arg, "--exclusive") == 0) {
            options.config.exclusive = true;
            options.devicesAsked = true;
        } else if (std::strcmp(arg, "--shared") == 0) {
            options.config.exclusive = false;
            options.devicesAsked = true;
        } else if (std::strcmp(arg, "--config") == 0) {
            if (value(i) == nullptr) {
                return base::baseError(base::BaseError::InvalidArgument, "--config needs a file");
            }
        } else if (std::strcmp(arg, "--output") == 0) {
            const char* v = value(i);
            if (v == nullptr) {
                return base::baseError(base::BaseError::InvalidArgument, "--output needs a device");
            }
            options.config.outputDevice = v;
            options.devicesAsked = true;
        } else if (std::strcmp(arg, "--input") == 0) {
            const char* v = value(i);
            if (v == nullptr) {
                return base::baseError(base::BaseError::InvalidArgument, "--input needs a device");
            }
            options.config.inputDevice = v;
            options.devicesAsked = true;
        } else if (std::strcmp(arg, "--rate") == 0) {
            const char* v = value(i);
            if (v == nullptr || !parseDouble(v, options.config.sampleRate) || options.config.sampleRate < 0.0) {
                return base::baseError(base::BaseError::InvalidArgument, "--rate needs a number of hertz");
            }
            options.devicesAsked = true;
        } else if (std::strcmp(arg, "--buffer") == 0) {
            const char* v = value(i);
            if (v == nullptr || !parseUnsigned(v, options.config.bufferFrames)) {
                return base::baseError(base::BaseError::InvalidArgument, "--buffer needs a frame count");
            }
            options.devicesAsked = true;
        } else if (std::strcmp(arg, "--channels") == 0) {
            const char* v = value(i);
            if (v == nullptr || !parseUnsigned(v, options.config.outputChannels)) {
                return base::baseError(base::BaseError::InvalidArgument, "--channels needs a count");
            }
            options.devicesAsked = true;
        } else if (std::strcmp(arg, "--input-channels") == 0) {
            const char* v = value(i);
            if (v == nullptr || !parseUnsigned(v, options.config.inputChannels)) {
                return base::baseError(base::BaseError::InvalidArgument, "--input-channels needs a count");
            }
            options.devicesAsked = true;
        } else if (std::strcmp(arg, "--midi-in") == 0) {
            const char* v = value(i);
            if (v == nullptr) {
                return base::baseError(base::BaseError::InvalidArgument, "--midi-in needs a port");
            }
            options.config.midiInput = v;
        } else if (std::strcmp(arg, "--midi-out") == 0) {
            const char* v = value(i);
            if (v == nullptr) {
                return base::baseError(base::BaseError::InvalidArgument, "--midi-out needs a port");
            }
            options.config.midiOutput = v;
        } else if (std::strcmp(arg, "--workers") == 0) {
            const char* v = value(i);
            if (v == nullptr || !parseUnsigned(v, options.config.workers)) {
                return base::baseError(base::BaseError::InvalidArgument, "--workers needs a count");
            }
            if (options.config.workers > 63) {
                return base::baseError(base::BaseError::InvalidArgument, "--workers: at most 63");
            }
        } else if (std::strcmp(arg, "--tempo") == 0) {
            const char* v = value(i);
            if (v == nullptr || !parseDouble(v, options.config.tempo) || options.config.tempo <= 0.0) {
                return base::baseError(base::BaseError::InvalidArgument, "--tempo needs beats per minute");
            }
        } else if (std::strcmp(arg, "--session") == 0) {
            const char* v = value(i);
            if (v == nullptr) {
                return base::baseError(base::BaseError::InvalidArgument, "--session needs a file");
            }
            options.config.session = v;
        } else if (std::strcmp(arg, "--preset") == 0) {
            const char* v = value(i);
            if (v == nullptr) {
                return base::baseError(base::BaseError::InvalidArgument, "--preset needs a file");
            }
            options.preset = v;
        } else if (std::strcmp(arg, "--seconds") == 0) {
            const char* v = value(i);
            if (v == nullptr || !parseDouble(v, options.seconds) || options.seconds < 0.0) {
                return base::baseError(base::BaseError::InvalidArgument, "--seconds needs a duration");
            }
        } else if (std::strcmp(arg, "--param") == 0) {
            const char* v = value(i);
            const char* equals = v != nullptr ? std::strchr(v, '=') : nullptr;
            if (equals == nullptr || equals == v) {
                return base::baseError(base::BaseError::InvalidArgument, "--param needs id=value");
            }
            options.parameters.push_back(ParameterSetting{std::string(v, static_cast<std::size_t>(equals - v)), std::string(equals + 1)});
        } else {
            return base::baseError(base::BaseError::InvalidArgument, "unknown option");
        }
    }
    return options;
}

} // namespace keel::app
