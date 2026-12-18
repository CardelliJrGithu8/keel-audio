// The WinMM MIDI backend (docs/DEVICES.md §4): midiIn/midiOut with function callbacks. The
// input callback runs on a driver thread; it stamps the message with the monotonic clock and
// hands it to the client, which must only enqueue it.

#include <keel/base/platform.hpp>

#if KEEL_OS_WINDOWS

#include <keel/base/clock.hpp>
#include <keel/devices/winmm_midi.hpp>

#include <atomic>
#include <charconv>
#include <string>

#include <windows.h>
#include <mmeapi.h>
#include <mmsystem.h>

namespace keel::devices {

namespace {

std::string narrow(const wchar_t* wide) {
    if (wide == nullptr) {
        return {};
    }
    const int length = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) {
        return {};
    }
    std::string out(static_cast<std::size_t>(length - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), length, nullptr, nullptr);
    return out;
}

std::string makeId(Direction direction, UINT index, const std::string& name) {
    return std::string("winmm:") + (direction == Direction::Input ? "in:" : "out:") + std::to_string(index) + ":" + name;
}

/// Parses "winmm:in:<index>:<name>"; the index is validated against the current device list and
/// the name must match (indices shift when devices are plugged in).
bool parseId(std::string_view id, Direction direction, UINT& index, std::string_view& name) noexcept {
    const std::string_view head = direction == Direction::Input ? "winmm:in:" : "winmm:out:";
    if (id.substr(0, head.size()) != head) {
        return false;
    }
    id.remove_prefix(head.size());
    const std::size_t colon = id.find(':');
    if (colon == std::string_view::npos) {
        return false;
    }
    unsigned value = 0;
    const auto [ptr, ec] = std::from_chars(id.data(), id.data() + colon, value);
    if (ec != std::errc{} || ptr != id.data() + colon) {
        return false;
    }
    index = value;
    name = id.substr(colon + 1);
    return true;
}

MidiDeviceInfo describeInput(UINT index) {
    MIDIINCAPSW caps{};
    MidiDeviceInfo info;
    info.backend = "winmm";
    info.direction = Direction::Input;
    if (midiInGetDevCapsW(index, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
        info.name = narrow(caps.szPname);
    }
    if (info.name.empty()) {
        info.name = "MIDI input " + std::to_string(index);
    }
    info.id = makeId(Direction::Input, index, info.name);
    info.isDefault = index == 0;
    return info;
}

MidiDeviceInfo describeOutput(UINT index) {
    MIDIOUTCAPSW caps{};
    MidiDeviceInfo info;
    info.backend = "winmm";
    info.direction = Direction::Output;
    if (midiOutGetDevCapsW(index, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
        info.name = narrow(caps.szPname);
    }
    if (info.name.empty()) {
        info.name = "MIDI output " + std::to_string(index);
    }
    info.id = makeId(Direction::Output, index, info.name);
    info.isDefault = index == 0;
    return info;
}

class WinmmInput final : public MidiInput {
public:
    WinmmInput(MidiDeviceInfo info, MidiInputClient& client) : info_(std::move(info)), client_(&client) {}

    ~WinmmInput() override {
        base::NonRealtime nrt;
        stop(nrt);
        if (handle_ != nullptr) {
            midiInClose(handle_);
        }
    }

    base::Status openDevice(UINT index) {
        const MMRESULT result = midiInOpen(&handle_, index, reinterpret_cast<DWORD_PTR>(&WinmmInput::callback),
                                          reinterpret_cast<DWORD_PTR>(this), CALLBACK_FUNCTION);
        if (result != MMSYSERR_NOERROR) {
            handle_ = nullptr;
            return base::baseError(result == MMSYSERR_ALLOCATED ? base::BaseError::Busy : base::BaseError::SystemCall, "midiInOpen failed");
        }
        return {};
    }

    base::Status start(const base::NonRealtime&) override {
        if (running_.load(std::memory_order_acquire)) {
            return {};
        }
        if (midiInStart(handle_) != MMSYSERR_NOERROR) {
            return base::baseError(base::BaseError::SystemCall, "midiInStart failed");
        }
        running_.store(true, std::memory_order_release);
        return {};
    }

    void stop(const base::NonRealtime&) override {
        if (!running_.load(std::memory_order_acquire)) {
            return;
        }
        running_.store(false, std::memory_order_release);
        midiInStop(handle_);
        midiInReset(handle_);
    }

    [[nodiscard]] bool running() const noexcept override { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] const MidiDeviceInfo& device() const noexcept override { return info_; }
    [[nodiscard]] std::uint64_t messagesReceived() const noexcept override { return received_.load(std::memory_order_relaxed); }

private:
    static void CALLBACK callback(HMIDIIN, UINT message, DWORD_PTR instance, DWORD_PTR param1, DWORD_PTR) {
        if (message != MIM_DATA) {
            return;
        }
        auto* self = reinterpret_cast<WinmmInput*>(instance);
        if (!self->running_.load(std::memory_order_acquire)) {
            return;
        }
        const auto packed = static_cast<std::uint32_t>(param1);
        MidiMessage m;
        m.bytes[0] = static_cast<std::uint8_t>(packed & 0xFFu);
        m.bytes[1] = static_cast<std::uint8_t>((packed >> 8) & 0x7Fu);
        m.bytes[2] = static_cast<std::uint8_t>((packed >> 16) & 0x7Fu);
        m.size = midiMessageSize(m.bytes[0]);
        if (m.size == 0) {
            return;
        }
        m.timestampNanos = base::monotonicNanos();
        self->received_.fetch_add(1, std::memory_order_relaxed);
        self->client_->midiReceived(m);
    }

    MidiDeviceInfo info_;
    MidiInputClient* client_;
    HMIDIIN handle_ = nullptr;
    std::atomic<bool> running_{false};
    std::atomic<std::uint64_t> received_{0};
};

class WinmmOutput final : public MidiOutput {
public:
    explicit WinmmOutput(MidiDeviceInfo info) : info_(std::move(info)) {}
    ~WinmmOutput() override {
        if (handle_ != nullptr) {
            midiOutReset(handle_);
            midiOutClose(handle_);
        }
    }

    base::Status openDevice(UINT index) {
        const MMRESULT result = midiOutOpen(&handle_, index, 0, 0, CALLBACK_NULL);
        if (result != MMSYSERR_NOERROR) {
            handle_ = nullptr;
            return base::baseError(result == MMSYSERR_ALLOCATED ? base::BaseError::Busy : base::BaseError::SystemCall, "midiOutOpen failed");
        }
        return {};
    }

    base::Status send(const MidiMessage& message) noexcept override {
        if (message.size == 0 || message.size > 3) {
            return base::baseError(base::BaseError::InvalidArgument, "a short MIDI message has one to three bytes");
        }
        const DWORD packed = static_cast<DWORD>(message.bytes[0]) | (static_cast<DWORD>(message.bytes[1]) << 8) |
                             (static_cast<DWORD>(message.bytes[2]) << 16);
        if (midiOutShortMsg(handle_, packed) != MMSYSERR_NOERROR) {
            return base::baseError(base::BaseError::SystemCall, "midiOutShortMsg failed");
        }
        return {};
    }

    [[nodiscard]] const MidiDeviceInfo& device() const noexcept override { return info_; }

private:
    MidiDeviceInfo info_;
    HMIDIOUT handle_ = nullptr;
};

class WinmmBackend final : public MidiBackend {
public:
    [[nodiscard]] const char* name() const noexcept override { return "winmm"; }

    base::Result<std::vector<MidiDeviceInfo>> enumerate(const base::NonRealtime&, Direction direction) override {
        std::vector<MidiDeviceInfo> devices;
        if (direction == Direction::Input) {
            const UINT count = midiInGetNumDevs();
            for (UINT i = 0; i < count; ++i) {
                devices.push_back(describeInput(i));
            }
        } else {
            const UINT count = midiOutGetNumDevs();
            for (UINT i = 0; i < count; ++i) {
                devices.push_back(describeOutput(i));
            }
        }
        return devices;
    }

    base::Result<std::unique_ptr<MidiInput>> openInput(const base::NonRealtime&, std::string_view id, MidiInputClient& client) override {
        UINT index = 0;
        std::string_view name;
        if (!parseId(id, Direction::Input, index, name)) {
            return base::baseError(base::BaseError::InvalidArgument, "not a winmm input id");
        }
        const UINT resolved = resolve(Direction::Input, index, name);
        if (resolved == kNone) {
            return base::baseError(base::BaseError::NotFound, "MIDI input not present");
        }
        auto input = std::make_unique<WinmmInput>(describeInput(resolved), client);
        KEEL_TRY(input->openDevice(resolved));
        return std::unique_ptr<MidiInput>(std::move(input));
    }

    base::Result<std::unique_ptr<MidiOutput>> openOutput(const base::NonRealtime&, std::string_view id) override {
        UINT index = 0;
        std::string_view name;
        if (!parseId(id, Direction::Output, index, name)) {
            return base::baseError(base::BaseError::InvalidArgument, "not a winmm output id");
        }
        const UINT resolved = resolve(Direction::Output, index, name);
        if (resolved == kNone) {
            return base::baseError(base::BaseError::NotFound, "MIDI output not present");
        }
        auto output = std::make_unique<WinmmOutput>(describeOutput(resolved));
        KEEL_TRY(output->openDevice(resolved));
        return std::unique_ptr<MidiOutput>(std::move(output));
    }

private:
    static constexpr UINT kNone = 0xFFFFFFFFu;

    /// The index whose name matches (the stored index first, then any index with that name).
    static UINT resolve(Direction direction, UINT index, std::string_view name) {
        const UINT count = direction == Direction::Input ? midiInGetNumDevs() : midiOutGetNumDevs();
        auto nameOf = [&](UINT i) { return direction == Direction::Input ? describeInput(i).name : describeOutput(i).name; };
        if (index < count && nameOf(index) == name) {
            return index;
        }
        for (UINT i = 0; i < count; ++i) {
            if (nameOf(i) == name) {
                return i;
            }
        }
        return kNone;
    }
};

} // namespace

std::unique_ptr<MidiBackend> createWinmmMidiBackend(const base::NonRealtime&) {
    return std::make_unique<WinmmBackend>();
}

} // namespace keel::devices

#endif
