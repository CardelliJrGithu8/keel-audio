#include <keel/devices/manager.hpp>

#include <keel/base/platform.hpp>
#include <keel/devices/null_backend.hpp>
#if KEEL_OS_WINDOWS
#include <keel/devices/wasapi.hpp>
#include <keel/devices/winmm_midi.hpp>
#endif

#include <algorithm>
#include <cctype>

namespace keel::devices {

std::string_view backendOf(std::string_view deviceId) noexcept {
    const std::size_t colon = deviceId.find(':');
    return colon == std::string_view::npos ? std::string_view{} : deviceId.substr(0, colon);
}

namespace {

bool containsIgnoringCase(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty() || needle.size() > haystack.size()) {
        return false;
    }
    for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle.size() && match; ++j) {
            match = std::tolower(static_cast<unsigned char>(haystack[i + j])) == std::tolower(static_cast<unsigned char>(needle[j]));
        }
        if (match) {
            return true;
        }
    }
    return false;
}

} // namespace

std::unique_ptr<DeviceManager> DeviceManager::create(const base::NonRealtime& nrt) {
    auto manager = std::make_unique<DeviceManager>();
#if KEEL_OS_WINDOWS
    if (auto wasapi = createWasapiBackend(nrt); wasapi != nullptr) {
        manager->addAudioBackend(std::move(wasapi));
    }
    manager->addMidiBackend(createWinmmMidiBackend(nrt));
#else
    static_cast<void>(nrt);
#endif
    manager->addAudioBackend(std::make_unique<NullAudioBackend>());
    manager->addMidiBackend(std::make_unique<NullMidiBackend>());
    return manager;
}

void DeviceManager::addAudioBackend(std::unique_ptr<AudioBackend> backend) {
    if (backend != nullptr) {
        audio_.push_back(std::move(backend));
    }
}

void DeviceManager::addMidiBackend(std::unique_ptr<MidiBackend> backend) {
    if (backend != nullptr) {
        midi_.push_back(std::move(backend));
    }
}

AudioBackend* DeviceManager::audioBackend(std::string_view name) const noexcept {
    for (const std::unique_ptr<AudioBackend>& b : audio_) {
        if (name == b->name()) {
            return b.get();
        }
    }
    return nullptr;
}

MidiBackend* DeviceManager::midiBackend(std::string_view name) const noexcept {
    for (const std::unique_ptr<MidiBackend>& b : midi_) {
        if (name == b->name()) {
            return b.get();
        }
    }
    return nullptr;
}

base::Result<std::vector<DeviceInfo>> DeviceManager::audioDevices(const base::NonRealtime& nrt, Direction direction) {
    std::vector<DeviceInfo> all;
    for (const std::unique_ptr<AudioBackend>& b : audio_) {
        auto devices = b->enumerate(nrt, direction);
        if (!devices.ok()) {
            continue; // a backend that cannot enumerate contributes nothing
        }
        for (DeviceInfo& d : devices.value()) {
            all.push_back(std::move(d));
        }
    }
    return all;
}

base::Result<std::vector<MidiDeviceInfo>> DeviceManager::midiDevices(const base::NonRealtime& nrt, Direction direction) {
    std::vector<MidiDeviceInfo> all;
    for (const std::unique_ptr<MidiBackend>& b : midi_) {
        auto devices = b->enumerate(nrt, direction);
        if (!devices.ok()) {
            continue;
        }
        for (MidiDeviceInfo& d : devices.value()) {
            all.push_back(std::move(d));
        }
    }
    return all;
}

const DeviceInfo* DeviceManager::findAudio(std::span<const DeviceInfo> devices, std::string_view idOrName) const noexcept {
    for (const DeviceInfo& d : devices) {
        if (d.id == idOrName) {
            return &d;
        }
    }
    for (const DeviceInfo& d : devices) {
        if (containsIgnoringCase(d.name, idOrName)) {
            return &d;
        }
    }
    return nullptr;
}

const MidiDeviceInfo* DeviceManager::findMidi(std::span<const MidiDeviceInfo> devices, std::string_view idOrName) const noexcept {
    for (const MidiDeviceInfo& d : devices) {
        if (d.id == idOrName) {
            return &d;
        }
    }
    for (const MidiDeviceInfo& d : devices) {
        if (containsIgnoringCase(d.name, idOrName)) {
            return &d;
        }
    }
    return nullptr;
}

base::Result<std::unique_ptr<AudioStream>> DeviceManager::open(const base::NonRealtime& nrt, const StreamConfig& config,
                                                               StreamClient& client) {
    if (audio_.empty()) {
        return base::baseError(base::BaseError::NotFound, "no audio backend");
    }
    AudioBackend* backend = nullptr;
    const std::string_view name = backendOf(config.outputDevice.empty() ? config.inputDevice : config.outputDevice);
    if (!name.empty()) {
        backend = audioBackend(name);
        if (backend == nullptr) {
            return base::baseError(base::BaseError::NotFound, "no backend for the device id");
        }
    } else {
        backend = audio_.front().get();
    }
    return backend->open(nrt, config, client);
}

base::Result<std::unique_ptr<MidiInput>> DeviceManager::openMidiInput(const base::NonRealtime& nrt, std::string_view id,
                                                                      MidiInputClient& client) {
    MidiBackend* backend = midiBackend(backendOf(id));
    if (backend == nullptr) {
        return base::baseError(base::BaseError::NotFound, "no backend for the MIDI device id");
    }
    return backend->openInput(nrt, id, client);
}

base::Result<std::unique_ptr<MidiOutput>> DeviceManager::openMidiOutput(const base::NonRealtime& nrt, std::string_view id) {
    MidiBackend* backend = midiBackend(backendOf(id));
    if (backend == nullptr) {
        return base::baseError(base::BaseError::NotFound, "no backend for the MIDI device id");
    }
    return backend->openOutput(nrt, id);
}

bool DeviceManager::takeDevicesChanged() noexcept {
    bool changed = false;
    for (const std::unique_ptr<AudioBackend>& b : audio_) {
        changed = b->takeDevicesChanged() || changed;
    }
    return changed;
}

} // namespace keel::devices
