// The standalone's settings (Spectral Scrambler's ask, KEEL_AUDIT.md §2.5): the input switch's
// defaults, the product's settings file, the controller over the null backend, and the sheet over
// a scene, where it sits above the editor and acts through the controller.

#include <keel/app/app.hpp>
#include <keel/app/device_settings.hpp>
#include <keel/app/settings_sheet.hpp>
#include <keel/base/file.hpp>
#include <keel/devices/null_backend.hpp>
#include <keel/formats/standalone/host.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/sidechain_model.hpp>
#include <keel/testing/test.hpp>

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace keel;
using namespace keel::app;

namespace {

class FakeMidiInput final : public devices::MidiInput {
public:
    explicit FakeMidiInput(devices::MidiDeviceInfo info) : info_(std::move(info)) {}
    base::Status start(const base::NonRealtime&) override {
        running_ = true;
        return {};
    }
    void stop(const base::NonRealtime&) override { running_ = false; }
    bool running() const noexcept override { return running_; }
    const devices::MidiDeviceInfo& device() const noexcept override { return info_; }
    std::uint64_t messagesReceived() const noexcept override { return 0; }

private:
    devices::MidiDeviceInfo info_;
    bool running_ = false;
};

class FakeMidiOutput final : public devices::MidiOutput {
public:
    explicit FakeMidiOutput(devices::MidiDeviceInfo info) : info_(std::move(info)) {}
    base::Status send(const devices::MidiMessage&) noexcept override { return {}; }
    const devices::MidiDeviceInfo& device() const noexcept override { return info_; }

private:
    devices::MidiDeviceInfo info_;
};

/// One MIDI input ("Keys") and one output ("Synth") that open and carry nothing.
class FakeMidiBackend final : public devices::MidiBackend {
public:
    static constexpr const char* kKeys = "fake:in:keys";
    static constexpr const char* kSynth = "fake:out:synth";

    const char* name() const noexcept override { return "fake"; }
    base::Result<std::vector<devices::MidiDeviceInfo>> enumerate(const base::NonRealtime&, devices::Direction direction) override {
        return std::vector<devices::MidiDeviceInfo>{info(direction)};
    }
    base::Result<std::unique_ptr<devices::MidiInput>> openInput(const base::NonRealtime&, std::string_view id,
                                                               devices::MidiInputClient&) override {
        if (id != kKeys) {
            return base::baseError(base::BaseError::NotFound, "no such fake MIDI input");
        }
        return std::unique_ptr<devices::MidiInput>(new FakeMidiInput(info(devices::Direction::Input)));
    }
    base::Result<std::unique_ptr<devices::MidiOutput>> openOutput(const base::NonRealtime&, std::string_view id) override {
        if (id != kSynth) {
            return base::baseError(base::BaseError::NotFound, "no such fake MIDI output");
        }
        return std::unique_ptr<devices::MidiOutput>(new FakeMidiOutput(info(devices::Direction::Output)));
    }

private:
    static devices::MidiDeviceInfo info(devices::Direction direction) {
        devices::MidiDeviceInfo d;
        d.id = direction == devices::Direction::Input ? kKeys : kSynth;
        d.name = direction == devices::Direction::Input ? "Keys" : "Synth";
        d.backend = "fake";
        d.direction = direction;
        return d;
    }
};

/// A host over the unpaced null backend and the fake MIDI ports, running the gain model (which
/// takes audio input), with its stream open as the configuration asks.
struct Rig {
    const base::NonRealtime nrt;
    std::unique_ptr<formats::standalone::Host> host;
    Config config;

    explicit Rig(bool inputOn) {
        devices::NullBackendOptions null;
        null.paced = false;
        null.bufferFrames = 256;
        auto manager = std::make_unique<devices::DeviceManager>();
        manager->addAudioBackend(std::make_unique<devices::NullAudioBackend>(null));
        manager->addMidiBackend(std::make_unique<FakeMidiBackend>());
        host = std::make_unique<formats::standalone::Host>(nrt, formats::standalone::HostOptions{}, std::move(manager));
        created = host->createInstance(&formats::standalone::makeInstance<processor::testing::GainModel>);
        host->setInputEnabled(inputOn);
        auto stream = streamConfigFor(nrt, host->devices(), config, false);
        opened = stream.ok() ? host->openStream(stream.value()) : stream.status();
    }
    base::Status created;
    base::Status opened;
};

base::Result<Options> parse(const base::NonRealtime& nrt, std::vector<const char*> args, const char* settingsFile) {
    args.insert(args.begin(), "app");
    return parseCommandLine(nrt, static_cast<int>(args.size()), args.data(), settingsFile);
}

std::string fileText(const base::NonRealtime& nrt, const char* path) {
    auto bytes = base::readFile(nrt, path);
    return bytes.ok() ? std::string(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()) : std::string();
}

} // namespace

KEEL_TEST(app_the_input_starts_off_in_a_window_for_a_model_with_an_audio_input) {
    Config unset;
    KEEL_CHECK_FALSE(inputStartsEnabled(unset, true, true)); // a window and an audio input: off
    KEEL_CHECK(inputStartsEnabled(unset, false, true));      // headless: what --input names is fed, as before
    KEEL_CHECK(inputStartsEnabled(unset, true, false));      // no audio input: nothing to protect
    Config on;
    on.inputEnabled = true;
    KEEL_CHECK(inputStartsEnabled(on, true, true));
    Config off;
    off.inputEnabled = false;
    KEEL_CHECK_FALSE(inputStartsEnabled(off, false, true));

    KEEL_CHECK(inputFollowsDefault(unset, true, true, true));
    KEEL_CHECK_FALSE(inputFollowsDefault(unset, false, true, true)); // a headless run opens only what it names
    KEEL_CHECK_FALSE(inputFollowsDefault(unset, true, true, false)); // switched off: nothing to open yet
    KEEL_CHECK_FALSE(inputFollowsDefault(unset, true, false, true));
    Config named;
    named.inputDevice = "Mic";
    KEEL_CHECK_FALSE(inputFollowsDefault(named, true, true, true));

    // The switch goes into the file only once it is set, and the flags set it.
    KEEL_CHECK(unset.toJson().find("inputEnabled") == std::string::npos);
    Config back;
    KEEL_REQUIRE(back.applyJson(on.toJson()).ok());
    KEEL_CHECK(back.inputEnabled.has_value() && *back.inputEnabled);
    KEEL_REQUIRE(back.applyJson("{\"inputEnabled\": false}").ok());
    KEEL_CHECK(back.inputEnabled.has_value() && !*back.inputEnabled);
    KEEL_REQUIRE(back.applyJson("{\"tempo\": 90}").ok());
    KEEL_CHECK(back.inputEnabled.has_value() && !*back.inputEnabled); // absent keeps what it was
    const base::NonRealtime nrt;
    auto flags = parse(nrt, {"--input-on"}, nullptr);
    KEEL_REQUIRE(flags.ok());
    KEEL_CHECK(flags.value().config.inputEnabled.has_value() && *flags.value().config.inputEnabled);
    flags = parse(nrt, {"--input-on", "--input-off"}, nullptr);
    KEEL_REQUIRE(flags.ok());
    KEEL_CHECK(flags.value().config.inputEnabled.has_value() && !*flags.value().config.inputEnabled);
    flags = parse(nrt, {}, nullptr);
    KEEL_REQUIRE(flags.ok());
    KEEL_CHECK_FALSE(flags.value().config.inputEnabled.has_value());
    KEEL_CHECK(flags.value().settingsPath.empty());
}

KEEL_TEST(app_reads_the_products_settings_file_when_no_config_is_named) {
    const base::NonRealtime nrt;
    const char* path = "keel_app_test_settings.json";
    Config kept;
    kept.outputDevice = "Kept";
    kept.bufferFrames = 128;
    kept.inputEnabled = true;
    KEEL_REQUIRE(kept.save(nrt, path).ok());
    auto options = parse(nrt, {"--buffer", "64"}, path);
    KEEL_REQUIRE(options.ok());
    KEEL_CHECK_EQ(options.value().config.outputDevice, std::string("Kept"));
    KEEL_CHECK_EQ(options.value().config.bufferFrames, 64u); // the flag wins over the file
    KEEL_CHECK(options.value().config.inputEnabled.has_value() && *options.value().config.inputEnabled);
    KEEL_CHECK_EQ(options.value().settingsPath, std::string(path));
    KEEL_CHECK(options.value().configPath.empty()); // so it is never written at exit

    // --config names the file instead, and the product's is not read.
    auto named = parse(nrt, {"--config", "keel_app_test_no_such_named.json"}, path);
    KEEL_REQUIRE(named.ok());
    KEEL_CHECK(named.value().config.outputDevice.empty());
    KEEL_CHECK_EQ(named.value().settingsPath, std::string("keel_app_test_no_such_named.json"));

    // A file that no longer parses does not stop the application: the defaults stand.
    const char broken[] = "not json";
    KEEL_REQUIRE(base::writeFile(nrt, path, std::span<const std::byte>(reinterpret_cast<const std::byte*>(broken), sizeof(broken) - 1)).ok());
    auto defaults = parse(nrt, {}, path);
    KEEL_REQUIRE(defaults.ok());
    KEEL_CHECK(defaults.value().config.outputDevice.empty());
    static_cast<void>(base::removeFile(nrt, path));

    const std::string file = settingsFileFor(processor::testing::GainModel::spec());
    std::printf("    the gain model's settings file: %s\n", file.c_str());
    KEEL_REQUIRE(file.size() > std::strlen("Standalone.json"));
    KEEL_CHECK_EQ(file.substr(file.size() - std::strlen("Standalone.json")), std::string("Standalone.json"));
    KEEL_CHECK(file.find(processor::testing::GainModel::spec().name) != std::string::npos);
}

KEEL_TEST(app_device_settings_apply_at_once_keep_what_the_device_takes_and_save_it) {
    const base::NonRealtime nrt;
    const char* path = "keel_app_test_device_settings.json";
    static_cast<void>(base::removeFile(nrt, path));
    Rig rig(true);
    KEEL_REQUIRE(rig.created.ok());
    KEEL_REQUIRE(rig.opened.ok());
    formats::standalone::Host& host = *rig.host;
    DeviceSettings settings(nrt, host, rig.config, path);
    KEEL_CHECK_EQ(settings.outputs().size(), std::size_t{1});
    KEEL_CHECK_EQ(settings.inputs().size(), std::size_t{1});
    KEEL_CHECK_EQ(settings.midiInputs().size(), std::size_t{1});
    KEEL_CHECK_EQ(settings.midiOutputs().size(), std::size_t{1});
    KEEL_CHECK_EQ(settings.outputIndex(), -1); // the default output
    KEEL_CHECK_EQ(settings.inputIndex(), -1);  // no input
    KEEL_CHECK_EQ(settings.bufferSizes().front(), 0u); // the device's own first
    KEEL_CHECK_FALSE(settings.exclusiveAvailable());

    // A buffer size the device takes: reopened at once, kept, and saved.
    KEEL_REQUIRE(settings.chooseBufferFrames(128).ok());
    KEEL_CHECK_EQ(host.streamInfo()->bufferFrames, 128u);
    KEEL_CHECK_EQ(rig.config.bufferFrames, 128u);
    KEEL_CHECK(settings.saveStatus().ok());
    const std::string saved = fileText(nrt, path);
    KEEL_CHECK(saved.find("\"bufferFrames\": 128") != std::string::npos);

    // One the device refuses - the null backend has no exclusive mode: what ran before runs again,
    // and nothing is kept.
    const base::Status refused = settings.chooseExclusive(true);
    std::printf("    refused: %s; running: %s\n", refused.ok() ? "(nothing)" : refused.error().message, settings.describe().c_str());
    KEEL_CHECK_FALSE(refused.ok());
    KEEL_CHECK_FALSE(settings.lastStatus().ok());
    KEEL_REQUIRE(host.streamRunning());
    KEEL_CHECK_EQ(host.streamInfo()->bufferFrames, 128u);
    KEEL_CHECK(host.streamInfo()->mode == devices::ShareMode::Shared);
    KEEL_CHECK_FALSE(rig.config.exclusive);
    KEEL_CHECK(fileText(nrt, path).find("\"exclusive\": false") != std::string::npos);

    // Outputs by id, and one the lists do not hold.
    KEEL_REQUIRE(settings.chooseOutput(devices::NullAudioBackend::kOutputId).ok());
    KEEL_CHECK(settings.lastStatus().ok());
    KEEL_CHECK_EQ(settings.outputIndex(), 0);
    KEEL_CHECK_FALSE(settings.chooseOutput("null:nowhere").ok());
    KEEL_CHECK(host.streamRunning());
    KEEL_CHECK_EQ(rig.config.outputDevice, std::string(devices::NullAudioBackend::kOutputId));
    KEEL_REQUIRE(settings.chooseSampleRate(96000.0).ok());
    KEEL_CHECK_EQ(host.streamInfo()->sampleRate, 96000.0);

    // MIDI, both ways, and a port that will not open.
    KEEL_REQUIRE(settings.chooseMidiInput(FakeMidiBackend::kKeys).ok());
    KEEL_CHECK(host.midiInput() != nullptr);
    KEEL_CHECK_EQ(settings.midiInputIndex(), 0);
    KEEL_REQUIRE(settings.chooseMidiInput("").ok());
    KEEL_CHECK(host.midiInput() == nullptr);
    KEEL_CHECK(rig.config.midiInput.empty());
    KEEL_REQUIRE(settings.chooseMidiOutput(FakeMidiBackend::kSynth).ok());
    KEEL_CHECK(host.midiOutput() != nullptr);
    KEEL_CHECK_FALSE(settings.chooseMidiOutput("fake:out:nowhere").ok());
    KEEL_CHECK(host.midiOutput() != nullptr); // the port that was open is open again
    KEEL_CHECK_EQ(rig.config.midiOutput, std::string(FakeMidiBackend::kSynth));

    const std::string line = settings.describe();
    std::printf("    running: %s\n", line.c_str());
    // The switch was on with no input named, so the first reopen took the default input (the rule a
    // window follows) and the line says so.
    KEEL_CHECK_EQ(line, std::string("96000 Hz, 128 frames (1.3 ms), shared; input on"));
    KEEL_CHECK_EQ(rig.config.inputDevice, std::string(devices::NullAudioBackend::kInputId));

    // What was saved opens the same devices.
    Config reread;
    KEEL_REQUIRE(reread.load(nrt, path).ok());
    KEEL_CHECK_EQ(reread.bufferFrames, 128u);
    KEEL_CHECK_EQ(reread.sampleRate, 96000.0);
    KEEL_CHECK_EQ(reread.outputDevice, std::string(devices::NullAudioBackend::kOutputId));
    KEEL_CHECK_EQ(reread.midiOutput, std::string(FakeMidiBackend::kSynth));
    static_cast<void>(base::removeFile(nrt, path));
}

KEEL_TEST(app_a_kept_device_that_is_gone_does_not_keep_the_application_from_opening) {
    // The settings sheet keeps the device a person chose. Unplug that interface and start again: the
    // start treated the kept name like a flag on a command line, said one line to a console nobody
    // sees and exited 2, before there was a window - so the person could never reach the sheet that
    // would repair the choice (found by reading, 2026-11-12). A flag still fails as it did. What a
    // file kept gives way: the device first, then the format, and the sheet is told what was refused.
    const base::NonRealtime nrt;
    devices::NullBackendOptions null;
    null.paced = false;
    null.bufferFrames = 256;
    auto manager = std::make_unique<devices::DeviceManager>();
    manager->addAudioBackend(std::make_unique<devices::NullAudioBackend>(null));
    formats::standalone::Host host(nrt, formats::standalone::HostOptions{}, std::move(manager));
    KEEL_REQUIRE(host.createInstance(&formats::standalone::makeInstance<processor::testing::GainModel>).ok());

    Config kept;
    kept.outputDevice = "An interface that was unplugged";
    kept.bufferFrames = 128;
    // Asked for on a command line: the start fails on the name, and nothing is changed.
    Config asked = kept;
    StartStream start = openStartStream(nrt, host, asked, true, false);
    KEEL_CHECK(!start.opened.ok());
    KEEL_CHECK(start.deviceMissing);
    KEEL_CHECK(start.refused.ok());
    KEEL_CHECK(host.streamInfo() == nullptr);
    KEEL_CHECK(asked.outputDevice == kept.outputDevice);
    // Kept by a file: the default output opens, in the kept format, and the refusal is carried.
    Config running = kept;
    start = openStartStream(nrt, host, running, false, false);
    KEEL_CHECK(start.opened.ok());
    KEEL_CHECK(!start.refused.ok());
    KEEL_CHECK(!start.deviceMissing);
    KEEL_REQUIRE(host.streamInfo() != nullptr);
    KEEL_CHECK(running.outputDevice.empty());
    KEEL_CHECK_EQ(running.bufferFrames, 128u);
    KEEL_CHECK_EQ(host.streamInfo()->bufferFrames, 128u);
    std::printf("    a kept output that is gone: refused with \"%s\", running on the default at %u frames\n",
                start.refused.ok() ? "(nothing)" : start.refused.error().message, host.streamInfo()->bufferFrames);
    host.closeStream();
    // A kept input that is gone as well.
    running = kept;
    running.inputDevice = "A microphone that was unplugged";
    start = openStartStream(nrt, host, running, false, false);
    KEEL_CHECK(start.opened.ok());
    KEEL_CHECK(running.outputDevice.empty());
    KEEL_CHECK(running.inputDevice.empty());
    host.closeStream();
    // A kept format the device no longer takes (the null backend has no exclusive mode): the
    // device's own format, on the device that was kept.
    Config exclusive;
    exclusive.outputDevice = "null:output";
    exclusive.exclusive = true;
    exclusive.bufferFrames = 128;
    asked = exclusive;
    start = openStartStream(nrt, host, asked, true, false);
    KEEL_CHECK(!start.opened.ok());
    KEEL_CHECK(!start.deviceMissing); // the stream's refusal, not a name's: exit code 3
    KEEL_CHECK(asked.exclusive);
    running = exclusive;
    start = openStartStream(nrt, host, running, false, false);
    KEEL_CHECK(start.opened.ok());
    KEEL_CHECK(!start.refused.ok());
    KEEL_CHECK(!running.exclusive);
    KEEL_CHECK_EQ(running.bufferFrames, 0u);
    KEEL_CHECK(running.outputDevice == "null:output");
    host.closeStream();
    // Choices that open are left exactly as they were, and nothing is reported.
    Config fine;
    fine.outputDevice = "null:output";
    fine.bufferFrames = 128;
    running = fine;
    start = openStartStream(nrt, host, running, false, false);
    KEEL_CHECK(start.opened.ok());
    KEEL_CHECK(start.refused.ok());
    KEEL_CHECK(running.outputDevice == "null:output");
    KEEL_CHECK_EQ(running.bufferFrames, 128u);
    // The sheet's controller shows what the start was refused with.
    DeviceSettings settings(nrt, host, running, "");
    KEEL_CHECK(settings.lastStatus().ok());
    settings.noteStartRefusal(base::baseError(base::BaseError::NotFound, "no audio output matches the name or id"));
    KEEL_CHECK(!settings.lastStatus().ok());
    // And the command line says which choices were asked for.
    auto flags = parse(nrt, {"--output", "null:output"}, nullptr);
    KEEL_REQUIRE(flags.ok());
    KEEL_CHECK(flags.value().devicesAsked);
    auto none = parse(nrt, {"--tempo", "100"}, nullptr);
    KEEL_REQUIRE(none.ok());
    KEEL_CHECK(!none.value().devicesAsked);
    for (const char* flag : {"--input", "--rate", "--buffer", "--channels", "--input-channels"}) {
        auto one = parse(nrt, {flag, "2"}, nullptr);
        KEEL_REQUIRE(one.ok());
        KEEL_CHECK(one.value().devicesAsked);
    }
    for (const char* flag : {"--exclusive", "--shared"}) {
        auto one = parse(nrt, {flag}, nullptr);
        KEEL_REQUIRE(one.ok());
        KEEL_CHECK(one.value().devicesAsked);
    }
}

KEEL_TEST(app_the_input_switch_opens_the_default_input_and_no_input_switches_it_off) {
    const base::NonRealtime nrt;
    Rig rig(false); // as a window starts a model with an audio input
    KEEL_REQUIRE(rig.opened.ok());
    formats::standalone::Host& host = *rig.host;
    DeviceSettings settings(nrt, host, rig.config, std::string());
    KEEL_CHECK(settings.takesAudioInput());
    KEEL_CHECK_FALSE(settings.inputEnabled());
    KEEL_CHECK_EQ(host.streamInfo()->inputChannels, 0u);

    // On with no input device: the default one opens and is named.
    KEEL_REQUIRE(settings.setInputEnabled(true).ok());
    KEEL_CHECK(host.inputEnabled());
    KEEL_CHECK_EQ(host.streamInfo()->inputChannels, 2u);
    KEEL_CHECK_EQ(rig.config.inputDevice, std::string(devices::NullAudioBackend::kInputId));
    KEEL_CHECK(rig.config.inputEnabled.has_value() && *rig.config.inputEnabled);
    KEEL_CHECK_EQ(settings.inputIndex(), 0);

    // Off: the device stays open and the host feeds silence.
    KEEL_REQUIRE(settings.setInputEnabled(false).ok());
    KEEL_CHECK_FALSE(host.inputEnabled());
    KEEL_CHECK_EQ(host.streamInfo()->inputChannels, 2u);
    KEEL_CHECK(rig.config.inputEnabled.has_value() && !*rig.config.inputEnabled);
    KEEL_CHECK_EQ(settings.describe(), std::string("48000 Hz, 256 frames (5.3 ms), shared; input off"));

    // On again, then no input at all: the switch goes off with it.
    KEEL_REQUIRE(settings.setInputEnabled(true).ok());
    KEEL_CHECK(host.inputEnabled());
    KEEL_REQUIRE(settings.chooseInput("").ok());
    KEEL_CHECK_FALSE(host.inputEnabled());
    KEEL_CHECK_EQ(host.streamInfo()->inputChannels, 0u);
    KEEL_CHECK(rig.config.inputDevice.empty());
    KEEL_CHECK(rig.config.inputEnabled.has_value() && !*rig.config.inputEnabled);
}

// COLLISION's ask (2026-09-25): silence on a sidechain looks the same whether the key is quiet or the
// bus is unreachable, and the app is the one component that knows which; it says so, in the sheet and
// in the console at start.
KEEL_TEST(app_says_where_a_sidechain_gets_its_audio_or_that_it_cannot) {
    const base::NonRealtime nrt;
    for (const std::uint32_t channels : {4u, 2u}) {
        devices::NullBackendOptions null;
        null.paced = false;
        null.channels = channels;
        auto manager = std::make_unique<devices::DeviceManager>();
        manager->addAudioBackend(std::make_unique<devices::NullAudioBackend>(null));
        manager->addMidiBackend(std::make_unique<FakeMidiBackend>());
        formats::standalone::Host host(nrt, formats::standalone::HostOptions{}, std::move(manager));
        KEEL_REQUIRE(host.createInstance(&formats::standalone::makeInstance<processor::testing::SidechainModel>).ok());
        devices::StreamConfig stream;
        stream.inputDevice = devices::NullAudioBackend::kInputId;
        KEEL_REQUIRE(host.openStream(stream).ok());
        Config config;
        DeviceSettings settings(nrt, host, config, std::string());
        const std::vector<std::string> routing = settings.inputRouting();
        KEEL_REQUIRE_EQ(routing.size(), std::size_t{1});
        std::printf("    %u-channel input: %s\n", channels, routing[0].c_str());
        KEEL_CHECK_EQ(routing[0], std::string(channels == 4 ? "sidechain: input channels 3-4"
                                                            : "sidechain: silent, the input has no channels left for it"));
#if KEEL_HAS_UI
        ui::Scene scene;
        scene.setSize(ui::Size{800.0f, 600.0f});
        SettingsSheet sheet(scene, settings, "Sidechain probe");
        KEEL_CHECK(sheet.routing().visible());
        KEEL_CHECK_EQ(sheet.routing().text(), routing[0]);
#endif
    }

    Rig gain(true); // a main input only: nothing to say
    KEEL_REQUIRE(gain.opened.ok());
    DeviceSettings settings(nrt, *gain.host, gain.config, std::string());
    KEEL_CHECK(settings.inputRouting().empty());
#if KEEL_HAS_UI
    ui::Scene scene;
    SettingsSheet sheet(scene, settings, "Gain");
    KEEL_CHECK_FALSE(sheet.routing().visible());
#endif
}

#if KEEL_HAS_UI
KEEL_TEST(app_the_settings_sheet_lies_above_the_editor_and_acts_through_the_settings) {
    const base::NonRealtime nrt;
    Rig rig(false);
    KEEL_REQUIRE(rig.opened.ok());
    formats::standalone::Host& host = *rig.host;
    DeviceSettings settings(nrt, host, rig.config, std::string());
    ui::Scene scene;
    scene.setSize(ui::Size{800.0f, 600.0f});
    ui::Panel& editor = scene.root().emplace<ui::Panel>(); // stands for the product's editor
    ui::LayoutStyle whole = editor.layout();
    whole.position = ui::Positioning::Absolute;
    whole.width = 800.0f;
    whole.height = 600.0f;
    editor.setLayout(whole);
    editor.setTooltip("an editor control's tooltip");
    const std::size_t before = scene.root().childCount();
    {
        SettingsSheet sheet(scene, settings, "Gain");
        KEEL_REQUIRE_EQ(scene.root().childCount(), before + 1);
        KEEL_CHECK(&scene.root().child(before) == &sheet.sheet()); // the last child: painted above the editor
        KEEL_CHECK_FALSE(sheet.isOpen());

        // The pointer rests on the editor and its tooltip shows; then the sheet opens from the
        // window's menu, which the scene never sees. The tooltip must not stay above the sheet.
        scene.layoutIfNeeded();
        ui::PointerEvent move;
        move.kind = ui::PointerKind::Move;
        move.scenePosition = ui::Point{400.0f, 300.0f};
        scene.pointer(move);
        static_cast<void>(scene.frame(1.0));
        static_cast<void>(scene.frame(2.0));
        KEEL_REQUIRE(scene.hovered() == &editor);
        KEEL_REQUIRE(scene.tooltipVisible());
        sheet.open();
        KEEL_CHECK(sheet.isOpen());
        KEEL_CHECK(scene.modalScope() == &sheet.sheet());
        KEEL_CHECK_FALSE(scene.tooltipVisible());
        KEEL_CHECK(scene.hovered() != &editor);
        static_cast<void>(scene.frame(3.0));
        static_cast<void>(scene.frame(4.0));
        KEEL_CHECK_FALSE(scene.tooltipVisible()); // and it does not come back while the pointer rests

        // Every control keeps its own height, whether or not the window holds the whole sheet: the
        // reference chain's 342 x 265 editor squashed every list until its text was cut in half.
        const auto natural = [](ui::Element& element) {
            return element.measure(ui::BoxConstraints::loose(ui::Size{element.bounds().width, 1.0e6f})).height;
        };
        for (const ui::Size size : {ui::Size{800.0f, 600.0f}, ui::Size{342.0f, 265.0f}}) {
            scene.setSize(size);
            scene.layoutIfNeeded();
            std::printf("    %.0f x %.0f window: controls %.0f tall in a view %.0f tall, %s\n", static_cast<double>(size.width),
                        static_cast<double>(size.height), static_cast<double>(sheet.scroll().contentHeight()),
                        static_cast<double>(sheet.scroll().bounds().height), sheet.scroll().scrollable() ? "scrolling" : "not scrolling");
            for (ui::Element* control : {static_cast<ui::Element*>(&sheet.output()), static_cast<ui::Element*>(&sheet.input()),
                                         static_cast<ui::Element*>(&sheet.sampleRate()), static_cast<ui::Element*>(&sheet.midiOutput())}) {
                KEEL_CHECK(control->bounds().height + 0.5f >= natural(*control));
            }
            if (size.height >= 600.0f) {
                // Room for the whole sheet: it is exactly as tall as its controls measure, neither
                // scrolling nor carrying the empty space a fixed height left in a roomy window.
                KEEL_CHECK_FALSE(sheet.scroll().scrollable());
                KEEL_CHECK_NEAR(sheet.scroll().bounds().height, sheet.scroll().contentHeight(), 1.0f);
            }
        }
        KEEL_CHECK(sheet.scroll().scrollable()); // the small window's sheet scrolls
        // ...and keeps the wheel while it does, so a notch cannot land on a device menu the scroll
        // brought under the pointer (the latch itself is held by ui/widgets' tests with a real Dropdown).
        KEEL_CHECK(sheet.scroll().latchesWheel());
        scene.setSize(ui::Size{800.0f, 600.0f});
        scene.layoutIfNeeded();

        KEEL_REQUIRE_EQ(sheet.output().options().size(), std::size_t{2});
        KEEL_CHECK_EQ(sheet.output().selectedText(), std::string("The system's default"));
        KEEL_CHECK_EQ(sheet.output().options()[1], std::string("Null output (default)"));
        KEEL_CHECK_EQ(sheet.input().selectedText(), std::string("None"));
        KEEL_CHECK_EQ(sheet.midiInput().options()[1], std::string("Keys"));
        KEEL_CHECK(sheet.inputSwitch().visible());
        KEEL_CHECK_FALSE(sheet.inputSwitch().checked());
        KEEL_CHECK_FALSE(sheet.exclusive().enabled()); // the null backend offers none

        // A buffer size chosen from the list reopens the stream at once.
        const auto sizes = sheet.bufferSize().options();
        std::size_t index = 0;
        while (index < sizes.size() && sizes[index] != "128 frames") {
            ++index;
        }
        KEEL_REQUIRE(index < sizes.size());
        sheet.bufferSize().selectFromUser(index);
        KEEL_CHECK_EQ(host.streamInfo()->bufferFrames, 128u);
        std::printf("    status line: %s\n", sheet.status().text().c_str());
        KEEL_CHECK(sheet.status().text().find("128 frames") != std::string::npos);

        // The switch, as a click: the default input opens and the list shows it.
        sheet.inputSwitch().activate();
        KEEL_CHECK(host.inputEnabled());
        KEEL_CHECK(sheet.inputSwitch().checked());
        KEEL_CHECK_EQ(sheet.input().selectedText(), std::string("Null input (default)"));

        // A refusal shows on the status line, and the control shows what runs.
        static_cast<void>(settings.chooseExclusive(true));
        sheet.sync();
        std::printf("    after a refusal: %s\n", sheet.status().text().c_str());
        KEEL_CHECK(sheet.status().text().rfind("Not changed: ", 0) == 0);
        KEEL_CHECK_FALSE(sheet.exclusive().checked());

        sheet.close();
        KEEL_CHECK_FALSE(sheet.isOpen());
        KEEL_CHECK(scene.modalScope() == nullptr);
    }
    KEEL_CHECK_EQ(scene.root().childCount(), before); // it leaves the scene with its owner

    ui::KeyEvent shortcut;
    shortcut.kind = ui::KeyKind::Down;
    shortcut.key = ui::Key::Comma;
    shortcut.modifiers.command = true;
    KEEL_CHECK(isSettingsShortcut(shortcut));
    ui::KeyEvent other = shortcut;
    other.modifiers.shift = true;
    KEEL_CHECK_FALSE(isSettingsShortcut(other));
    other = shortcut;
    other.kind = ui::KeyKind::Up;
    KEEL_CHECK_FALSE(isSettingsShortcut(other));
    other = shortcut;
    other.modifiers.command = false;
    KEEL_CHECK_FALSE(isSettingsShortcut(other));
    KEEL_CHECK_EQ(windowTitle("Gain", false), std::string("Gain"));
    KEEL_CHECK_EQ(windowTitle("Gain", true), std::string("Gain - input off (Ctrl+, to change)"));
}
#endif
