#pragma once

#include <keel/app/app.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/devices/device.hpp>
#include <keel/devices/manager.hpp>
#include <keel/devices/midi.hpp>
#include <keel/formats/standalone/host.hpp>

#include <cstdint>
#include <string>
#include <vector>

// The standalone's audio and MIDI choices, applied to the running host as they are made
// (docs/PLUGIN_FORMATS.md §4): the controller behind the settings sheet, with no UI of its own so
// that it is tested without one. Asked for by Spectral Scrambler (KEEL_AUDIT.md §2.5, 2026-09-24).
//
// Every choice takes effect at once. One that the device refuses leaves things as they were: the
// previous stream or port is opened again, the refusal is kept for the sheet to show, and the
// configuration does not change. A choice the device accepts goes into the running Config and the
// whole Config into the settings file (Options::settingsPath), so the next start opens the same
// devices. Threads: Control, the thread that runs the host's idle().

namespace keel::app {

/// Resolves a device choice - an exact id, or a case-insensitive fragment of a name - to an id;
/// empty stays empty. NotFound when nothing matches.
[[nodiscard]] base::Result<std::string> resolveAudioDevice(const base::NonRealtime& nrt, devices::DeviceManager& manager,
                                                           devices::Direction direction, const std::string& choice);
[[nodiscard]] base::Result<std::string> resolveMidiDevice(const base::NonRealtime& nrt, devices::DeviceManager& manager,
                                                          devices::Direction direction, const std::string& choice);
/// The platform's default device of a direction (the listing's default, else its first); empty when
/// there is none.
[[nodiscard]] std::string defaultAudioDevice(const base::NonRealtime& nrt, devices::DeviceManager& manager,
                                             devices::Direction direction);

/// The stream `config` asks for, its choices resolved. `defaultInput`: when the configuration names
/// no input device, the platform's default input instead of none (inputFollowsDefault).
[[nodiscard]] base::Result<devices::StreamConfig> streamConfigFor(const base::NonRealtime& nrt, devices::DeviceManager& manager,
                                                                  const Config& config, bool defaultInput);

/// What opening the stream at the start of a run came to (openStartStream).
struct StartStream {
    base::Status opened;        ///< success: a stream runs; otherwise why none does
    base::Status refused;       ///< success, or what the kept choices were refused with before others were taken
    bool deviceMissing = false; ///< `opened` failed because a named device is not there (the run's exit code 2, else 3)
};

/// Opens the stream a run starts with and leaves in `config` what opened. `strict`: the person named
/// a device or a format on the command line, or the run has no window - the stream is what `config`
/// asks or the start fails, as it always did. Otherwise the choices are the ones a file kept, and a
/// start must not fail on them, because the window is the only place they can be repaired: a kept
/// device that is no longer there gives way to the default one, then the kept format (rate, buffer,
/// channels, exclusive mode) to the device's own, then both. Until 2026-11-12 an interface unplugged
/// since the last run stopped the application before it had a window, on every start, until the
/// interface came back or the settings file was deleted by hand. `followDefaultInput`: with no input
/// named, the platform's default input is opened (inputFollowsDefault without its last condition).
[[nodiscard]] StartStream openStartStream(const base::NonRealtime& nrt, formats::standalone::Host& host, Config& config, bool strict,
                                          bool followDefaultInput);

/// Where an input bus other than the main one gets its audio, for a person: "sidechain: input
/// channels 3-4", or "sidechain: silent, the input has no channels left for it" - the one component
/// that knows whether a sidechain's silence is a quiet key or an unreachable bus says which it is.
[[nodiscard]] std::string describeInputFeed(const formats::standalone::Host::InputFeed& feed);

/// Whether the input switch starts on (Config::inputEnabled): as configured, else off in a window
/// for a model with an audio input and on otherwise.
[[nodiscard]] constexpr bool inputStartsEnabled(const Config& config, bool windowed, bool takesAudioInput) noexcept {
    return config.inputEnabled.has_value() ? *config.inputEnabled : !(windowed && takesAudioInput);
}
/// Whether a stream opens the platform's default input for want of a named one: in a window, for a
/// model with an audio input, with the switch on. A headless run opens only the input it names.
[[nodiscard]] constexpr bool inputFollowsDefault(const Config& config, bool windowed, bool takesAudioInput, bool inputOn) noexcept {
    return windowed && takesAudioInput && inputOn && config.inputDevice.empty();
}

class DeviceSettings {
public:
    /// `config` is the running configuration and outlives this; `settingsPath` (UTF-8, empty: none)
    /// is where accepted choices are kept. The input rules are a window's (inputFollowsDefault).
    DeviceSettings(const base::NonRealtime& nrt, formats::standalone::Host& host, Config& config, std::string settingsPath);

    /// Lists every device again: when the sheet opens, and when the host reports a change.
    void refresh();
    [[nodiscard]] const std::vector<devices::DeviceInfo>& outputs() const noexcept { return outputs_; }
    [[nodiscard]] const std::vector<devices::DeviceInfo>& inputs() const noexcept { return inputs_; }
    [[nodiscard]] const std::vector<devices::MidiDeviceInfo>& midiInputs() const noexcept { return midiInputs_; }
    [[nodiscard]] const std::vector<devices::MidiDeviceInfo>& midiOutputs() const noexcept { return midiOutputs_; }

    /// The current choice as an index into its list; -1 for the default output, or for no input,
    /// MIDI input or MIDI output (and for a configured device the lists no longer hold).
    [[nodiscard]] int outputIndex() const;
    [[nodiscard]] int inputIndex() const;
    [[nodiscard]] int midiInputIndex() const;
    [[nodiscard]] int midiOutputIndex() const;

    /// The rates worth offering, the device's own (0) first; the buffer sizes likewise, from the
    /// output device's smallest period up.
    [[nodiscard]] std::vector<double> sampleRates() const;
    [[nodiscard]] std::vector<std::uint32_t> bufferSizes() const;
    [[nodiscard]] double sampleRate() const noexcept { return config_->sampleRate; }         ///< 0: the device's
    [[nodiscard]] std::uint32_t bufferFrames() const noexcept { return config_->bufferFrames; } ///< 0: the device's
    [[nodiscard]] bool exclusive() const noexcept { return config_->exclusive; }
    /// Whether the chosen output device offers exclusive mode at all.
    [[nodiscard]] bool exclusiveAvailable() const;

    /// Each reopens what it changes; an empty id is the default output, or no input or MIDI port.
    base::Status chooseOutput(const std::string& id);
    /// No input switches the input off too: there is nothing left to feed.
    base::Status chooseInput(const std::string& id);
    base::Status chooseSampleRate(double rate);
    base::Status chooseBufferFrames(std::uint32_t frames);
    base::Status chooseExclusive(bool exclusive);
    base::Status chooseMidiInput(const std::string& id);
    base::Status chooseMidiOutput(const std::string& id);
    /// The input switch (Host::setInputEnabled). On with no input device open, the platform's
    /// default input is opened and chosen.
    base::Status setInputEnabled(bool enabled);
    [[nodiscard]] bool inputEnabled() const noexcept { return host_->inputEnabled(); }
    [[nodiscard]] bool takesAudioInput() const noexcept { return host_->modelTakesAudioInput(); }

    /// What the running stream got, in one short line ("48000 Hz, 480 frames (10.0 ms), shared; input
    /// off"), or that there is none. The devices' names are in the lists.
    [[nodiscard]] std::string describe() const;
    /// describeInputFeed for every input bus but the main one (a sidechain), in Spec order; empty
    /// for a model with at most a main input, or with no stream.
    [[nodiscard]] std::vector<std::string> inputRouting() const;
    /// The last choice's outcome: success, or what the device said when it refused.
    [[nodiscard]] const base::Status& lastStatus() const noexcept { return last_; }
    /// What the start of the run was refused with before it took other choices (StartStream::refused):
    /// shown where a refused choice is shown, until the next choice.
    void noteStartRefusal(const base::Status& refused) { last_ = refused; }
    /// The settings file's last write, when there is one.
    [[nodiscard]] const base::Status& saveStatus() const noexcept { return saved_; }

private:
    base::Status reopen(const Config& candidate, bool inputOn);
    base::Status finish(base::Status status);
    void persist();

    const base::NonRealtime* nrt_;
    formats::standalone::Host* host_;
    Config* config_;
    std::string settingsPath_;
    std::vector<devices::DeviceInfo> outputs_;
    std::vector<devices::DeviceInfo> inputs_;
    std::vector<devices::MidiDeviceInfo> midiInputs_;
    std::vector<devices::MidiDeviceInfo> midiOutputs_;
    base::Status last_{};
    base::Status saved_{};
};

} // namespace keel::app
