#pragma once

#include <keel/base/platform.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/devices/manager.hpp>
#include <keel/formats/standalone/host.hpp>
#include <keel/presets/library.hpp>
#include <keel/processor/model.hpp>
#include <keel/processor/spec.hpp>
#include <keel/state/tree.hpp>
#if KEEL_HAS_UI
#include <keel/ui/bind/binding.hpp>
#endif

#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The standalone application shell (docs/PLUGIN_FORMATS.md §4): one product model as an
// executable. A configuration file and the command line choose devices, rates, buffer sizes,
// MIDI ports and a session file; the shell runs the product's editor in a window when the UI is
// built (unless --headless) or a headless loop otherwise, and prints device lists and run
// statistics. Products get a main through KEEL_STANDALONE_APP (app/main.cpp.in via
// keel_add_standalone_app). Threads: the main thread; the audio and MIDI threads belong to the
// standalone Host.

namespace keel::ui {
class Editor;
namespace text {
class FontLibrary;
}
} // namespace keel::ui

namespace keel::app {

/// The persisted configuration (JSON through the state codec). Device fields hold ids or
/// case-insensitive name fragments, resolved against the device lists at start.
struct Config {
    std::string outputDevice;      ///< empty: the platform's default output
    std::string inputDevice;       ///< empty: no input
    double sampleRate = 0.0;       ///< 0: the device's default
    std::uint32_t bufferFrames = 0; ///< 0: the device's default period
    std::uint32_t outputChannels = 0;
    std::uint32_t inputChannels = 0;
    bool exclusive = false;
    std::string midiInput;         ///< empty: none
    std::string midiOutput;
    double tempo = 120.0;
    std::uint32_t workers = 0;     ///< realtime worker threads for the product (0: none)
    std::string session;           ///< session file: loaded at start, saved at exit
    /// Whether the input device reaches the model (formats::standalone::Host::setInputEnabled).
    /// Unset: off in a window when the model has an audio input - the person switches it on from
    /// the window's menu or the settings sheet, and an effect never starts by feeding the speakers
    /// back into the microphone - and on otherwise, so a headless run feeds what --input names as
    /// it always did. Set by --input-on and --input-off, and by the sheet, which keeps it.
    std::optional<bool> inputEnabled;

    void writeTo(state::Tree& tree) const;
    /// Keys absent from `tree` keep their value in `*this`.
    void readFrom(const state::Tree& tree);
    [[nodiscard]] std::string toJson() const;
    /// Applies a JSON document over `*this`; Corrupt when the text is not a JSON object.
    [[nodiscard]] base::Status applyJson(std::string_view text);
    [[nodiscard]] base::Status load(const base::NonRealtime& nrt, const char* path);
    [[nodiscard]] base::Status save(const base::NonRealtime& nrt, const char* path) const;
};

struct ParameterSetting {
    std::string id;    ///< parameter id text ("chain.gain")
    std::string value; ///< in the parameter's text form ("-6")
};

struct Options {
    Config config;
    std::string configPath;   ///< --config: read before the flags, written at exit when new
    /// Where the settings sheet keeps what the person chooses: --config's file, or else the
    /// product's own settings file (settingsFileFor), which is read at start when it exists and
    /// never written at exit. Empty: the choices last until the application closes.
    std::string settingsPath;
    std::vector<ParameterSetting> parameters;
    /// A flag named an audio device or a stream format (--output, --input, --rate, --buffer,
    /// --channels, --input-channels, --exclusive, --shared): the person asked for exactly that, and a
    /// start that cannot give it fails with an exit code. False when those choices are the ones a
    /// settings or configuration file kept: then a device that has gone since must not keep the
    /// application from opening its window (openStartStream).
    bool devicesAsked = false;
    bool listDevices = false;
    bool headless = false;
    bool help = false;
    bool profile = false;     ///< --profile: block-time report every second (headless) or in the window title
    std::string preset;       ///< --preset: a preset file loaded after the session, before the parameters
    double seconds = 0.0;     ///< --seconds: stop after this long (0: until closed or Ctrl+C)
};

/// Parses the command line. The configuration file named by --config is read first so that the
/// flags after it override its values; without --config, `settingsFile` (the product's settings
/// file, or null) is read in its place when it exists, and becomes Options::settingsPath either
/// way. Errors point at static messages; usage() lists the flags.
[[nodiscard]] base::Result<Options> parseCommandLine(const base::NonRealtime& nrt, int argc, const char* const* argv,
                                                     const char* settingsFile = nullptr);
[[nodiscard]] const char* usage() noexcept;

/// The product's settings file: <per-user data directory>/<vendor>/<product>/Standalone.json
/// (presets::userDataDirectory), UTF-8; empty without a data directory.
[[nodiscard]] std::string settingsFileFor(const processor::Spec& spec);

using EditorFactory = std::unique_ptr<ui::Editor> (*)(const base::NonRealtime& nrt, processor::Instance& instance,
                                                      ui::text::FontLibrary& fonts);

/// One product as the shell sees it.
struct Product {
    const processor::Spec* spec = nullptr;
    formats::standalone::InstanceFactory create = nullptr;
    EditorFactory createEditor = nullptr; ///< null: headless only
    presets::FactoryPresetsFn factoryPresets = nullptr; ///< the model's factory presets, or null (--preset by name)
};

template <processor::Model M>
[[nodiscard]] Product productFor() {
    Product product;
    product.spec = &M::spec();
    product.create = &formats::standalone::makeInstance<M>;
    product.factoryPresets = presets::factoryPresetsOf<M>();
    return product;
}

#if KEEL_HAS_UI
template <processor::Model M, class E>
[[nodiscard]] Product productFor() {
    Product product = productFor<M>();
    product.createEditor = &ui::makeEditor<E>;
    return product;
}
#endif

/// What a run did, for tests and the exit summary.
struct RunSummary {
    devices::StreamInfo stream;
    devices::StreamStats streamStats;
    formats::standalone::HostStats hostStats;
    bool streamOpened = false;
    bool windowShown = false;
    int exitCode = 0;
};

/// Prints every audio and MIDI device of `manager` (`out` null: stdout).
void listDevices(const base::NonRealtime& nrt, devices::DeviceManager& manager, std::FILE* out);

/// Runs the application for parsed options. `shouldStop` (null: Ctrl+C only) is polled from the
/// idle loop; `summary` (optional) receives the run's statistics. Returns the process exit code:
/// 0 success, 1 usage, 2 device or configuration error, 3 the stream could not be opened.
int runWithOptions(const base::NonRealtime& nrt, const Product& product, const Options& options, bool (*shouldStop)() = nullptr,
                   RunSummary* summary = nullptr);

/// The product's main: parses the command line and runs.
int run(const Product& product, int argc, const char* const* argv);

/// Installs the Ctrl+C / SIGINT handler that stopRequested() reports. Idempotent.
void installStopHandler() noexcept;
[[nodiscard]] bool stopRequested() noexcept;
void requestStop() noexcept;

} // namespace keel::app

#define KEEL_STANDALONE_APP(ModelType)                                                                       \
    int main(int argc, char** argv) { return ::keel::app::run(::keel::app::productFor<ModelType>(), argc, argv); }

#if KEEL_HAS_UI
#define KEEL_STANDALONE_APP_WITH_EDITOR(ModelType, EditorType)                                               \
    int main(int argc, char** argv) {                                                                        \
        return ::keel::app::run(::keel::app::productFor<ModelType, EditorType>(), argc, argv);                \
    }
#else
#define KEEL_STANDALONE_APP_WITH_EDITOR(ModelType, EditorType) KEEL_STANDALONE_APP(ModelType)
#endif
