#include <keel/app/device_settings.hpp>

#include <keel/base/path.hpp>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <system_error>
#include <utility>

namespace keel::app {

namespace {

constexpr double kRates[] = {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0};
constexpr std::uint32_t kBufferSizes[] = {32, 64, 128, 256, 512, 1024, 2048};

void applyFormat(const Config& config, devices::StreamConfig& stream) noexcept {
    stream.sampleRate = config.sampleRate;
    stream.bufferFrames = config.bufferFrames;
    stream.outputChannels = config.outputChannels;
    stream.inputChannels = config.inputChannels;
    stream.mode = config.exclusive ? devices::ShareMode::Exclusive : devices::ShareMode::Shared;
}

} // namespace

base::Result<std::string> resolveAudioDevice(const base::NonRealtime& nrt, devices::DeviceManager& manager, devices::Direction direction,
                                             const std::string& choice) {
    if (choice.empty()) {
        return std::string();
    }
    auto list = manager.audioDevices(nrt, direction);
    if (!list.ok()) {
        return list.error();
    }
    const devices::DeviceInfo* found = manager.findAudio(list.value(), choice);
    if (found == nullptr) {
        return base::baseError(base::BaseError::NotFound, direction == devices::Direction::Output
                                                              ? "no audio output matches the name or id"
                                                              : "no audio input matches the name or id");
    }
    return found->id;
}

base::Result<std::string> resolveMidiDevice(const base::NonRealtime& nrt, devices::DeviceManager& manager, devices::Direction direction,
                                            const std::string& choice) {
    if (choice.empty()) {
        return std::string();
    }
    auto list = manager.midiDevices(nrt, direction);
    if (!list.ok()) {
        return list.error();
    }
    const devices::MidiDeviceInfo* found = manager.findMidi(list.value(), choice);
    if (found == nullptr) {
        return base::baseError(base::BaseError::NotFound, "no MIDI device matches the name or id");
    }
    return found->id;
}

std::string describeInputFeed(const formats::standalone::Host::InputFeed& feed) {
    char text[160];
    if (feed.deviceChannels == 0) {
        std::snprintf(text, sizeof(text), "%s: silent, the input has no channels left for it", feed.bus);
    } else if (feed.deviceChannels == 1) {
        std::snprintf(text, sizeof(text), "%s: input channel %u", feed.bus, static_cast<unsigned>(feed.firstDeviceChannel + 1));
    } else {
        std::snprintf(text, sizeof(text), "%s: input channels %u-%u", feed.bus, static_cast<unsigned>(feed.firstDeviceChannel + 1),
                      static_cast<unsigned>(feed.firstDeviceChannel + feed.deviceChannels));
    }
    return text;
}

std::string defaultAudioDevice(const base::NonRealtime& nrt, devices::DeviceManager& manager, devices::Direction direction) {
    auto list = manager.audioDevices(nrt, direction);
    if (!list.ok() || list.value().empty()) {
        return {};
    }
    for (const devices::DeviceInfo& device : list.value()) {
        if (device.isDefault) {
            return device.id;
        }
    }
    return list.value().front().id;
}

base::Result<devices::StreamConfig> streamConfigFor(const base::NonRealtime& nrt, devices::DeviceManager& manager, const Config& config,
                                                    bool defaultInput) {
    devices::StreamConfig stream;
    auto output = resolveAudioDevice(nrt, manager, devices::Direction::Output, config.outputDevice);
    if (!output.ok()) {
        return output.error();
    }
    auto input = resolveAudioDevice(nrt, manager, devices::Direction::Input, config.inputDevice);
    if (!input.ok()) {
        return input.error();
    }
    stream.outputDevice = std::move(output.value());
    stream.inputDevice = std::move(input.value());
    if (stream.inputDevice.empty() && defaultInput) {
        stream.inputDevice = defaultAudioDevice(nrt, manager, devices::Direction::Input);
    }
    applyFormat(config, stream);
    return stream;
}

namespace {

/// One attempt: the stream `config` asks for. With the default input taken for want of a named one,
/// the output alone is tried when both will not open together, and the input that did open is named
/// in `config`, so that the sheet shows it and the next start opens it too.
base::Status openOnce(const base::NonRealtime& nrt, formats::standalone::Host& host, Config& config, bool followDefaultInput, bool& missing) {
    const bool defaultInput = followDefaultInput && config.inputDevice.empty();
    auto stream = streamConfigFor(nrt, host.devices(), config, defaultInput);
    missing = !stream.ok();
    if (!stream.ok()) {
        return stream.status();
    }
    devices::StreamConfig asked = stream.value();
    const bool tookDefaultInput = defaultInput && !asked.inputDevice.empty();
    base::Status opened = host.openStream(asked);
    if (!opened.ok() && tookDefaultInput) {
        // Nobody named that input: the output alone is better than no sound at all.
        std::fprintf(stderr, "input: the default input would not open with the output (%s); running without it\n", opened.error().message);
        asked.inputDevice.clear();
        opened = host.openStream(asked);
    } else if (opened.ok() && tookDefaultInput) {
        config.inputDevice = asked.inputDevice;
    }
    return opened;
}

} // namespace

StartStream openStartStream(const base::NonRealtime& nrt, formats::standalone::Host& host, Config& config, bool strict,
                            bool followDefaultInput) {
    StartStream result;
    result.opened = openOnce(nrt, host, config, followDefaultInput, result.deviceMissing);
    if (result.opened.ok() || strict) {
        return result;
    }
    result.refused = result.opened;
    // What a file kept is tried in three steps, each giving up a little more of it.
    Config next = config;
    const auto attempt = [&]() {
        bool missing = false;
        const base::Status opened = openOnce(nrt, host, next, followDefaultInput, missing);
        if (opened.ok()) {
            config = next;
            result.opened = opened;
            result.deviceMissing = false;
        }
        return opened.ok();
    };
    // 1. A device that is gone gives way to the default; the kept format stays.
    if (result.deviceMissing) {
        if (!resolveAudioDevice(nrt, host.devices(), devices::Direction::Output, next.outputDevice).ok()) {
            next.outputDevice.clear();
        }
        if (!resolveAudioDevice(nrt, host.devices(), devices::Direction::Input, next.inputDevice).ok()) {
            next.inputDevice.clear();
        }
        if (attempt()) {
            return result;
        }
    }
    // 2. The kept format gives way to the device's own.
    next.sampleRate = 0.0;
    next.bufferFrames = 0;
    next.outputChannels = 0;
    next.inputChannels = 0;
    next.exclusive = false;
    if (attempt()) {
        return result;
    }
    // 3. Both: the default output in its own format, and no named input.
    next.outputDevice.clear();
    next.inputDevice.clear();
    if (attempt()) {
        return result;
    }
    result.deviceMissing = false; // nothing opens at all: the stream's error, not a name's
    return result;
}

DeviceSettings::DeviceSettings(const base::NonRealtime& nrt, formats::standalone::Host& host, Config& config, std::string settingsPath)
    : nrt_(&nrt), host_(&host), config_(&config), settingsPath_(std::move(settingsPath)) {
    refresh();
}

void DeviceSettings::refresh() {
    devices::DeviceManager& manager = host_->devices();
    auto outputs = manager.audioDevices(*nrt_, devices::Direction::Output);
    outputs_ = outputs.ok() ? std::move(outputs.value()) : std::vector<devices::DeviceInfo>{};
    auto inputs = manager.audioDevices(*nrt_, devices::Direction::Input);
    inputs_ = inputs.ok() ? std::move(inputs.value()) : std::vector<devices::DeviceInfo>{};
    auto midiInputs = manager.midiDevices(*nrt_, devices::Direction::Input);
    midiInputs_ = midiInputs.ok() ? std::move(midiInputs.value()) : std::vector<devices::MidiDeviceInfo>{};
    auto midiOutputs = manager.midiDevices(*nrt_, devices::Direction::Output);
    midiOutputs_ = midiOutputs.ok() ? std::move(midiOutputs.value()) : std::vector<devices::MidiDeviceInfo>{};
}

int DeviceSettings::outputIndex() const {
    const devices::DeviceInfo* found = config_->outputDevice.empty() ? nullptr : host_->devices().findAudio(outputs_, config_->outputDevice);
    return found != nullptr ? static_cast<int>(found - outputs_.data()) : -1;
}

int DeviceSettings::inputIndex() const {
    const devices::DeviceInfo* found = config_->inputDevice.empty() ? nullptr : host_->devices().findAudio(inputs_, config_->inputDevice);
    return found != nullptr ? static_cast<int>(found - inputs_.data()) : -1;
}

int DeviceSettings::midiInputIndex() const {
    const devices::MidiDeviceInfo* found = config_->midiInput.empty() ? nullptr : host_->devices().findMidi(midiInputs_, config_->midiInput);
    return found != nullptr ? static_cast<int>(found - midiInputs_.data()) : -1;
}

int DeviceSettings::midiOutputIndex() const {
    const devices::MidiDeviceInfo* found =
        config_->midiOutput.empty() ? nullptr : host_->devices().findMidi(midiOutputs_, config_->midiOutput);
    return found != nullptr ? static_cast<int>(found - midiOutputs_.data()) : -1;
}

std::vector<double> DeviceSettings::sampleRates() const {
    std::vector<double> rates{0.0};
    rates.insert(rates.end(), std::begin(kRates), std::end(kRates));
    if (config_->sampleRate > 0.0 && std::find(rates.begin(), rates.end(), config_->sampleRate) == rates.end()) {
        rates.push_back(config_->sampleRate); // a rate the command line asked for stays on offer
    }
    return rates;
}

std::vector<std::uint32_t> DeviceSettings::bufferSizes() const {
    base::Frames smallest = 0;
    const int output = outputIndex();
    if (output >= 0) {
        smallest = outputs_[static_cast<std::size_t>(output)].minimumBufferFrames;
    } else {
        for (const devices::DeviceInfo& device : outputs_) {
            if (device.isDefault) {
                smallest = device.minimumBufferFrames;
            }
        }
    }
    std::vector<std::uint32_t> sizes{0};
    for (const std::uint32_t size : kBufferSizes) {
        if (size >= smallest) {
            sizes.push_back(size);
        }
    }
    if (config_->bufferFrames > 0 && std::find(sizes.begin(), sizes.end(), config_->bufferFrames) == sizes.end()) {
        sizes.push_back(config_->bufferFrames);
    }
    return sizes;
}

bool DeviceSettings::exclusiveAvailable() const {
    const int output = outputIndex();
    if (output >= 0) {
        return outputs_[static_cast<std::size_t>(output)].supportsExclusive;
    }
    for (const devices::DeviceInfo& device : outputs_) {
        if (device.isDefault) {
            return device.supportsExclusive;
        }
    }
    return false;
}

base::Status DeviceSettings::reopen(const Config& candidate, bool inputOn) {
    const bool useDefault = inputFollowsDefault(candidate, true, takesAudioInput(), inputOn);
    auto stream = streamConfigFor(*nrt_, host_->devices(), candidate, useDefault);
    if (!stream.ok()) {
        return stream.error();
    }
    const devices::StreamConfig previous = host_->streamConfig();
    const bool wasRunning = host_->streamRunning();
    const base::Status opened = host_->openStream(stream.value());
    if (!opened.ok()) {
        if (wasRunning) {
            // What ran a moment ago. Should even that fail now, there is no stream until the next
            // choice, and the sheet says so (describe).
            static_cast<void>(host_->openStream(previous));
        }
        return opened;
    }
    *config_ = candidate;
    if (useDefault) {
        config_->inputDevice = stream.value().inputDevice; // name what opened, so the next start opens it too
    }
    persist();
    return {};
}

base::Status DeviceSettings::finish(base::Status status) {
    last_ = status;
    return status;
}

void DeviceSettings::persist() {
    if (settingsPath_.empty()) {
        saved_ = base::Status::success();
        return;
    }
    const std::filesystem::path path = base::pathFromUtf8(settingsPath_);
    if (path.has_parent_path()) {
        std::error_code ignored; // a folder that cannot be made shows up as the save's own error
        std::filesystem::create_directories(path.parent_path(), ignored);
    }
    saved_ = config_->save(*nrt_, settingsPath_.c_str());
}

base::Status DeviceSettings::chooseOutput(const std::string& id) {
    Config candidate = *config_;
    candidate.outputDevice = id;
    return finish(reopen(candidate, inputEnabled()));
}

base::Status DeviceSettings::chooseInput(const std::string& id) {
    Config candidate = *config_;
    candidate.inputDevice = id;
    if (!id.empty()) {
        return finish(reopen(candidate, inputEnabled()));
    }
    const bool wasOn = host_->inputEnabled();
    host_->setInputEnabled(false);
    candidate.inputEnabled = false;
    const base::Status status = reopen(candidate, false);
    if (!status.ok()) {
        host_->setInputEnabled(wasOn);
    }
    return finish(status);
}

base::Status DeviceSettings::chooseSampleRate(double rate) {
    Config candidate = *config_;
    candidate.sampleRate = rate;
    return finish(reopen(candidate, inputEnabled()));
}

base::Status DeviceSettings::chooseBufferFrames(std::uint32_t frames) {
    Config candidate = *config_;
    candidate.bufferFrames = frames;
    return finish(reopen(candidate, inputEnabled()));
}

base::Status DeviceSettings::chooseExclusive(bool exclusive) {
    Config candidate = *config_;
    candidate.exclusive = exclusive;
    return finish(reopen(candidate, inputEnabled()));
}

base::Status DeviceSettings::chooseMidiInput(const std::string& id) {
    if (id.empty()) {
        host_->closeMidiInput();
        config_->midiInput.clear();
        persist();
        return finish(base::Status::success());
    }
    auto previous = resolveMidiDevice(*nrt_, host_->devices(), devices::Direction::Input, config_->midiInput);
    const base::Status opened = host_->openMidiInput(id);
    if (!opened.ok()) {
        host_->closeMidiInput();
        if (previous.ok() && !previous.value().empty()) {
            static_cast<void>(host_->openMidiInput(previous.value()));
        }
        return finish(opened);
    }
    config_->midiInput = id;
    persist();
    return finish(base::Status::success());
}

base::Status DeviceSettings::chooseMidiOutput(const std::string& id) {
    if (id.empty()) {
        host_->closeMidiOutput();
        config_->midiOutput.clear();
        persist();
        return finish(base::Status::success());
    }
    auto previous = resolveMidiDevice(*nrt_, host_->devices(), devices::Direction::Output, config_->midiOutput);
    const base::Status opened = host_->openMidiOutput(id);
    if (!opened.ok()) {
        host_->closeMidiOutput();
        if (previous.ok() && !previous.value().empty()) {
            static_cast<void>(host_->openMidiOutput(previous.value()));
        }
        return finish(opened);
    }
    config_->midiOutput = id;
    persist();
    return finish(base::Status::success());
}

base::Status DeviceSettings::setInputEnabled(bool enabled) {
    if (!enabled) {
        host_->setInputEnabled(false); // the device stays open, so switching back is immediate
        config_->inputEnabled = false;
        persist();
        return finish(base::Status::success());
    }
    const devices::StreamInfo* info = host_->streamInfo();
    const bool inputOpen = info != nullptr && info->inputChannels > 0;
    if (!inputOpen && config_->inputDevice.empty() && takesAudioInput()) {
        // Nothing to feed yet: the platform's default input, opened now and named in the settings.
        if (defaultAudioDevice(*nrt_, host_->devices(), devices::Direction::Input).empty()) {
            return finish(base::baseError(base::BaseError::NotFound, "no audio input device is connected"));
        }
        Config candidate = *config_;
        candidate.inputEnabled = true;
        host_->setInputEnabled(true);
        const base::Status status = reopen(candidate, true);
        if (!status.ok()) {
            host_->setInputEnabled(false);
        }
        return finish(status);
    }
    host_->setInputEnabled(true);
    config_->inputEnabled = true;
    persist();
    return finish(base::Status::success());
}

std::vector<std::string> DeviceSettings::inputRouting() const {
    std::vector<std::string> lines;
    for (const formats::standalone::Host::InputFeed& feed : host_->inputFeeds()) {
        if (!feed.main) {
            lines.push_back(describeInputFeed(feed));
        }
    }
    return lines;
}

std::string DeviceSettings::describe() const {
    const devices::StreamInfo* info = host_->streamInfo();
    if (info == nullptr || !host_->streamRunning()) {
        return "No audio is running";
    }
    // What the devices gave, not their names: the lists above it name them, and a name as long as
    // a sound card's ran the line past the sheet's edge in Spectral Scrambler's window.
    const double ms = info->sampleRate > 0.0 ? 1000.0 * static_cast<double>(info->bufferFrames) / info->sampleRate : 0.0;
    char text[160];
    std::snprintf(text, sizeof(text), "%.0f Hz, %u frames (%.1f ms), %s%s", info->sampleRate, static_cast<unsigned>(info->bufferFrames), ms,
                  info->mode == devices::ShareMode::Exclusive ? "exclusive" : "shared",
                  info->inputChannels == 0 ? "" : (inputEnabled() ? "; input on" : "; input off"));
    return text;
}

} // namespace keel::app
