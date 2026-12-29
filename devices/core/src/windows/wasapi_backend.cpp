// The WASAPI backend (docs/DEVICES.md §3). Written against the public Windows SDK headers only.
//
// Stream model: one realtime thread per stream waits on the render client's event. Every wake it
// drains the capture client's packets into a small ring (when there is an input), asks the render
// client how much room it has, and renders that room in chunks of at most the period, converting
// planar float to the device's interleaved format at the edge. The client's render() runs inside
// a RealtimeScope with the period as its deadline.
//
// Shared mode uses IAudioClient3 when the requested format is the mix format (rate and channel
// count), which gives the engine's low-latency periods; any other rate or channel count goes
// through IAudioClient::Initialize with automatic conversion at the engine's default period.
// Exclusive mode probes the device's own format first and then float, 32-, 24- and 16-bit PCM at
// the requested rate, and retries once when the engine reports an unaligned buffer.

#include <keel/base/platform.hpp>

#if KEEL_OS_WINDOWS

#include <keel/audio/buffer.hpp>
#include <keel/audio/interleaved.hpp>
#include <keel/audio/ops.hpp>
#include <keel/base/clock.hpp>
#include <keel/base/thread.hpp>
#include <keel/devices/detail/stream_support.hpp>
#include <keel/devices/wasapi.hpp>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>
#include <vector>

#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <objbase.h>
#include <propidl.h>

namespace keel::devices {

namespace {

// Public constants spelled out so that no GUID library needs to be initialised in this unit.
constexpr GUID kSubtypePcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
constexpr GUID kSubtypeFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
constexpr PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
constexpr PROPERTYKEY kDeviceFormat = {{0xf19f064d, 0x082c, 0x4e27, {0xbc, 0x73, 0x68, 0x82, 0xa1, 0xbb, 0x8e, 0x4c}}, 0};

constexpr const char* kPrefix = "wasapi:";
constexpr std::uint32_t kMaxChannels = 64;

template <class T>
class ComRef {
public:
    ComRef() noexcept = default;
    explicit ComRef(T* p) noexcept : p_(p) {}
    ~ComRef() { reset(); }
    ComRef(const ComRef&) = delete;
    ComRef& operator=(const ComRef&) = delete;
    ComRef(ComRef&& other) noexcept : p_(other.p_) { other.p_ = nullptr; }
    ComRef& operator=(ComRef&& other) noexcept {
        if (this != &other) {
            reset();
            p_ = other.p_;
            other.p_ = nullptr;
        }
        return *this;
    }
    void reset() noexcept {
        if (p_ != nullptr) {
            p_->Release();
            p_ = nullptr;
        }
    }
    [[nodiscard]] T* get() const noexcept { return p_; }
    [[nodiscard]] T* operator->() const noexcept { return p_; }
    [[nodiscard]] T& operator*() const noexcept { return *p_; }
    [[nodiscard]] T** put() noexcept {
        reset();
        return &p_;
    }
    [[nodiscard]] void** putVoid() noexcept {
        reset();
        return reinterpret_cast<void**>(&p_);
    }
    explicit operator bool() const noexcept { return p_ != nullptr; }

private:
    T* p_ = nullptr;
};

/// Initialises COM on the calling thread for the object's lifetime; tolerates a thread that
/// already runs a different apartment model.
class ComInit {
public:
    ComInit() noexcept {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        owns_ = hr == S_OK || hr == S_FALSE;
    }
    ~ComInit() {
        if (owns_) {
            CoUninitialize();
        }
    }
    ComInit(const ComInit&) = delete;
    ComInit& operator=(const ComInit&) = delete;

private:
    bool owns_ = false;
};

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

std::wstring widen(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (length <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), length);
    return out;
}

struct Format {
    WAVEFORMATEXTENSIBLE ext{};
    enum class Sample : std::uint8_t { Float32, Int16, Int24Packed, Int32 } sample = Sample::Float32;

    [[nodiscard]] const WAVEFORMATEX* wave() const noexcept { return &ext.Format; }
    [[nodiscard]] std::uint32_t channels() const noexcept { return ext.Format.nChannels; }
    [[nodiscard]] double rate() const noexcept { return static_cast<double>(ext.Format.nSamplesPerSec); }
    [[nodiscard]] std::uint32_t frameBytes() const noexcept { return ext.Format.nBlockAlign; }
};

Format makeFormat(Format::Sample sample, std::uint32_t channels, std::uint32_t rate) noexcept {
    Format f;
    f.sample = sample;
    WORD bits = 32;
    WORD valid = 32;
    switch (sample) {
    case Format::Sample::Float32:
        break;
    case Format::Sample::Int16:
        bits = valid = 16;
        break;
    case Format::Sample::Int24Packed:
        bits = valid = 24;
        break;
    case Format::Sample::Int32:
        break;
    }
    f.ext.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.ext.Format.nChannels = static_cast<WORD>(channels);
    f.ext.Format.nSamplesPerSec = rate;
    f.ext.Format.wBitsPerSample = bits;
    f.ext.Format.nBlockAlign = static_cast<WORD>(channels * bits / 8);
    f.ext.Format.nAvgBytesPerSec = rate * f.ext.Format.nBlockAlign;
    f.ext.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    f.ext.Samples.wValidBitsPerSample = valid;
    f.ext.dwChannelMask = 0;
    f.ext.SubFormat = sample == Format::Sample::Float32 ? kSubtypeFloat : kSubtypePcm;
    return f;
}

/// Interprets a device or mix format; false for layouts this backend does not convert.
bool parseFormat(const WAVEFORMATEX* wave, Format& out) noexcept {
    if (wave == nullptr || wave->nChannels == 0 || wave->nChannels > kMaxChannels || wave->nSamplesPerSec == 0) {
        return false;
    }
    bool isFloat = false;
    WORD valid = wave->wBitsPerSample;
    if (wave->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wave);
        if (std::memcmp(&ext->SubFormat, &kSubtypeFloat, sizeof(GUID)) == 0) {
            isFloat = true;
        } else if (std::memcmp(&ext->SubFormat, &kSubtypePcm, sizeof(GUID)) != 0) {
            return false;
        }
        valid = ext->Samples.wValidBitsPerSample != 0 ? ext->Samples.wValidBitsPerSample : wave->wBitsPerSample;
    } else if (wave->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        isFloat = true;
    } else if (wave->wFormatTag != WAVE_FORMAT_PCM) {
        return false;
    }
    Format::Sample sample;
    if (isFloat) {
        if (wave->wBitsPerSample != 32) {
            return false;
        }
        sample = Format::Sample::Float32;
    } else if (wave->wBitsPerSample == 16) {
        sample = Format::Sample::Int16;
    } else if (wave->wBitsPerSample == 24) {
        sample = Format::Sample::Int24Packed;
    } else if (wave->wBitsPerSample == 32) {
        sample = Format::Sample::Int32; // 24 valid bits in a 32-bit container converts the same way
    } else {
        return false;
    }
    out = makeFormat(sample, wave->nChannels, wave->nSamplesPerSec);
    if (wave->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        out.ext.dwChannelMask = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wave)->dwChannelMask;
        out.ext.Samples.wValidBitsPerSample = valid;
    }
    return true;
}

struct Endpoint {
    ComRef<IMMDevice> device;
    std::string id;
    std::string name;
};

base::Result<Endpoint> endpointFor(IMMDeviceEnumerator& enumerator, EDataFlow flow, std::string_view id) {
    Endpoint endpoint;
    HRESULT hr;
    if (id.empty()) {
        hr = enumerator.GetDefaultAudioEndpoint(flow, eMultimedia, endpoint.device.put());
        if (FAILED(hr)) {
            return base::baseError(base::BaseError::NotFound, "no default audio endpoint");
        }
    } else {
        std::string_view raw = id;
        if (raw.substr(0, std::strlen(kPrefix)) == kPrefix) {
            raw.remove_prefix(std::strlen(kPrefix));
        }
        const std::wstring wide = widen(raw);
        hr = enumerator.GetDevice(wide.c_str(), endpoint.device.put());
        if (FAILED(hr)) {
            return base::baseError(base::BaseError::NotFound, "audio endpoint not found");
        }
    }
    LPWSTR endpointId = nullptr;
    if (SUCCEEDED(endpoint.device->GetId(&endpointId)) && endpointId != nullptr) {
        endpoint.id = std::string(kPrefix) + narrow(endpointId);
        CoTaskMemFree(endpointId);
    }
    ComRef<IPropertyStore> store;
    if (SUCCEEDED(endpoint.device->OpenPropertyStore(STGM_READ, store.put()))) {
        PROPVARIANT value;
        PropVariantInit(&value);
        if (SUCCEEDED(store->GetValue(kFriendlyName, &value)) && value.vt == VT_LPWSTR) {
            endpoint.name = narrow(value.pwszVal);
        }
        PropVariantClear(&value);
    }
    if (endpoint.name.empty()) {
        endpoint.name = endpoint.id;
    }
    return endpoint;
}

/// The device's own (exclusive-mode) format from its property store, when it is one we convert.
bool deviceFormat(IMMDevice& device, Format& out) noexcept {
    ComRef<IPropertyStore> store;
    if (FAILED(device.OpenPropertyStore(STGM_READ, store.put()))) {
        return false;
    }
    PROPVARIANT value;
    PropVariantInit(&value);
    bool ok = false;
    if (SUCCEEDED(store->GetValue(kDeviceFormat, &value)) && value.vt == VT_BLOB && value.blob.cbSize >= sizeof(WAVEFORMATEX)) {
        ok = parseFormat(reinterpret_cast<const WAVEFORMATEX*>(value.blob.pBlobData), out);
    }
    PropVariantClear(&value);
    return ok;
}

class ChangeSink final : public IMMNotificationClient {
public:
    explicit ChangeSink(std::atomic<bool>& flag) noexcept : flag_(&flag) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (object == nullptr) {
            return E_POINTER;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
            *object = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = static_cast<ULONG>(refs_.fetch_sub(1) - 1);
        if (left == 0) {
            delete this;
        }
        return left;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override {
        flag_->store(true, std::memory_order_release);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override {
        flag_->store(true, std::memory_order_release);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override {
        flag_->store(true, std::memory_order_release);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow, ERole role, LPCWSTR) override {
        if (role == eMultimedia) {
            flag_->store(true, std::memory_order_release);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

private:
    std::atomic<long> refs_{1};
    std::atomic<bool>* flag_;
};

/// A planar float FIFO for captured frames (single producer and consumer: the stream thread).
class CaptureRing {
public:
    void allocate(const base::NonRealtime& nrt, std::uint32_t channels, std::uint32_t frames) {
        buffer_ = audio::Buffer<float>(nrt, channels, frames);
        capacity_ = frames;
        read_ = write_ = size_ = 0;
    }
    [[nodiscard]] std::uint32_t size() const noexcept { return size_; }
    [[nodiscard]] std::uint32_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] std::uint32_t channels() const noexcept { return buffer_.numChannels(); }

    /// Appends interleaved float frames, dropping the oldest when full. Returns frames dropped.
    std::uint32_t writeInterleaved(const float* samples, std::uint32_t frames, std::uint32_t sourceChannels) noexcept {
        std::uint32_t dropped = 0;
        if (frames > capacity_) {
            samples += static_cast<std::size_t>(frames - capacity_) * sourceChannels;
            dropped += frames - capacity_;
            frames = capacity_;
        }
        if (size_ + frames > capacity_) {
            const std::uint32_t drop = size_ + frames - capacity_;
            read_ = (read_ + drop) % capacity_;
            size_ -= drop;
            dropped += drop;
        }
        const std::uint32_t channels = buffer_.numChannels();
        float* const* out = buffer_.channelPointers();
        for (std::uint32_t f = 0; f < frames; ++f) {
            const std::uint32_t slot = (write_ + f) % capacity_;
            const float* frame = samples + static_cast<std::size_t>(f) * sourceChannels;
            for (std::uint32_t c = 0; c < channels; ++c) {
                out[c][slot] = c < sourceChannels ? frame[c] : 0.0f;
            }
        }
        write_ = (write_ + frames) % capacity_;
        size_ += frames;
        return dropped;
    }

    std::uint32_t writeSilence(std::uint32_t frames) noexcept {
        std::uint32_t dropped = 0;
        if (frames > capacity_) {
            dropped += frames - capacity_;
            frames = capacity_;
        }
        if (size_ + frames > capacity_) {
            const std::uint32_t drop = size_ + frames - capacity_;
            read_ = (read_ + drop) % capacity_;
            size_ -= drop;
            dropped += drop;
        }
        float* const* out = buffer_.channelPointers();
        for (std::uint32_t f = 0; f < frames; ++f) {
            const std::uint32_t slot = (write_ + f) % capacity_;
            for (std::uint32_t c = 0; c < buffer_.numChannels(); ++c) {
                out[c][slot] = 0.0f;
            }
        }
        write_ = (write_ + frames) % capacity_;
        size_ += frames;
        return dropped;
    }

    /// Moves `frames` frames into `dst` (zero-padded when short). Returns the frames padded.
    std::uint32_t readInto(audio::View<float> dst, std::uint32_t frames) noexcept {
        const std::uint32_t available = std::min(frames, size_);
        float* const* in = buffer_.channelPointers();
        for (std::uint32_t c = 0; c < dst.numChannels(); ++c) {
            float* out = dst.data(c);
            for (std::uint32_t f = 0; f < available; ++f) {
                out[f] = in[c][(read_ + f) % capacity_];
            }
            for (std::uint32_t f = available; f < frames; ++f) {
                out[f] = 0.0f;
            }
        }
        read_ = (read_ + available) % capacity_;
        size_ -= available;
        return frames - available;
    }

private:
    audio::Buffer<float> buffer_;
    std::uint32_t capacity_ = 0;
    std::uint32_t read_ = 0;
    std::uint32_t write_ = 0;
    std::uint32_t size_ = 0;
};

class WasapiStream final : public AudioStream {
public:
    WasapiStream(const base::NonRealtime& nrt, StreamClient& client)
        : client_(&client), context_(nrt, rt::RealtimeThreadContext::Config{}) {}

    ~WasapiStream() override {
        base::NonRealtime nrt;
        stop(nrt);
        if (event_ != nullptr) {
            CloseHandle(event_);
        }
    }

    base::Status open(const base::NonRealtime& nrt, IMMDeviceEnumerator& enumerator, const StreamConfig& config) {
        auto output = endpointFor(enumerator, eRender, config.outputDevice);
        if (!output.ok()) {
            return output.error();
        }
        info_.outputDevice = output.value().name;
        info_.backend = "wasapi";
        info_.mode = config.mode;
        event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (event_ == nullptr) {
            return base::baseError(base::BaseError::SystemCall, "CreateEvent failed");
        }
        KEEL_TRY(config.mode == ShareMode::Exclusive ? openExclusive(*output.value().device, config)
                                                     : openShared(*output.value().device, config));
        if (!config.inputDevice.empty()) {
            auto input = endpointFor(enumerator, eCapture, config.inputDevice);
            if (!input.ok()) {
                return input.error();
            }
            info_.inputDevice = input.value().name;
            KEEL_TRY(openCapture(nrt, *input.value().device, config));
        }
        // Scratch: planar float for the client plus one interleaved frame block for the edge.
        planarOut_ = audio::Buffer<float>(nrt, info_.outputChannels, info_.bufferFrames);
        interleaved_.resize(static_cast<std::size_t>(info_.bufferFrames) * info_.outputChannels);
        if (info_.inputChannels > 0) {
            planarIn_ = audio::Buffer<float>(nrt, info_.inputChannels, info_.bufferFrames);
        }
        return {};
    }

    base::Status start(const base::NonRealtime& nrt) override {
        if (running_.load(std::memory_order_acquire)) {
            return {};
        }
        failed_.store(false, std::memory_order_release);
        stop_.store(false, std::memory_order_release);
        position_ = 0;
        capturePrimed_ = false;
        stats_.resetStart(); // the time stopped is not a start gap; before the thread, which then owns it
        client_->streamStarted(info_);
        // Pre-fill the render buffer with silence so the first period is not underrun.
        if (!prefill()) {
            return base::baseError(base::BaseError::SystemCall, "the render client refused its first buffer");
        }
        if (capture_ && FAILED(capture_->Start())) {
            return base::baseError(base::BaseError::SystemCall, "IAudioClient::Start (capture) failed");
        }
        if (FAILED(render_->Start())) {
            if (capture_) {
                capture_->Stop();
            }
            return base::baseError(base::BaseError::SystemCall, "IAudioClient::Start failed");
        }
        running_.store(true, std::memory_order_release);
        const base::Status started = thread_.start(nrt, "keel-wasapi", &WasapiStream::threadEntry, this, base::ThreadPriority::Realtime);
        if (!started.ok()) {
            render_->Stop();
            if (capture_) {
                capture_->Stop();
            }
            running_.store(false, std::memory_order_release);
            return started;
        }
        return {};
    }

    void stop(const base::NonRealtime& nrt) override {
        if (!running_.load(std::memory_order_acquire)) {
            return;
        }
        stop_.store(true, std::memory_order_release);
        SetEvent(event_);
        if (thread_.joinable()) {
            thread_.join(nrt);
        }
        if (render_) {
            render_->Stop();
            render_->Reset();
        }
        if (capture_) {
            capture_->Stop();
            capture_->Reset();
        }
        running_.store(false, std::memory_order_release);
        client_->streamStopped();
    }

    [[nodiscard]] bool running() const noexcept override { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] bool failed() const noexcept override { return failed_.load(std::memory_order_acquire); }
    [[nodiscard]] const StreamInfo& info() const noexcept override { return info_; }
    [[nodiscard]] StreamStats stats() const noexcept override { return stats_.snapshot(); }

private:
    base::Status activate(IMMDevice& device, bool wantClient3) {
        render_.reset();
        render3_.reset();
        if (wantClient3) {
            if (SUCCEEDED(device.Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, render3_.putVoid()))) {
                render3_->AddRef();
                render_ = ComRef<IAudioClient>(render3_.get());
                return {};
            }
        }
        if (FAILED(device.Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, render_.putVoid()))) {
            return base::baseError(base::BaseError::SystemCall, "IMMDevice::Activate failed");
        }
        return {};
    }

    base::Status openShared(IMMDevice& device, const StreamConfig& config) {
        KEEL_TRY(activate(device, true));
        WAVEFORMATEX* mixWave = nullptr;
        if (FAILED(render_->GetMixFormat(&mixWave)) || mixWave == nullptr) {
            return base::baseError(base::BaseError::SystemCall, "GetMixFormat failed");
        }
        Format mix;
        const bool mixParsed = parseFormat(mixWave, mix);
        CoTaskMemFree(mixWave);
        if (!mixParsed) {
            return base::baseError(base::BaseError::Unsupported, "the mix format is not one this backend converts");
        }
        const std::uint32_t channels = config.outputChannels > 0 ? std::min(config.outputChannels, kMaxChannels) : mix.channels();
        const std::uint32_t rate = config.sampleRate > 0.0 ? static_cast<std::uint32_t>(config.sampleRate + 0.5) : static_cast<std::uint32_t>(mix.rate());
        format_ = makeFormat(Format::Sample::Float32, channels, rate);
        format_.ext.dwChannelMask = channels == mix.channels() ? mix.ext.dwChannelMask : 0;
        const bool nativeFormat = channels == mix.channels() && rate == static_cast<std::uint32_t>(mix.rate());

        std::uint32_t period = 0;
        HRESULT hr = E_FAIL;
        if (nativeFormat && render3_) {
            UINT32 defaultPeriod = 0;
            UINT32 fundamental = 0;
            UINT32 minimum = 0;
            UINT32 maximum = 0;
            if (SUCCEEDED(render3_->GetSharedModeEnginePeriod(format_.wave(), &defaultPeriod, &fundamental, &minimum, &maximum)) && fundamental > 0) {
                period = config.bufferFrames > 0 ? config.bufferFrames : defaultPeriod;
                period = std::clamp(period, minimum, maximum);
                period = ((period + fundamental - 1) / fundamental) * fundamental;
                period = std::min(period, maximum);
                hr = render3_->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period, format_.wave(), nullptr);
                if (FAILED(hr)) {
                    period = 0;
                }
            }
        }
        if (period == 0) {
            // Automatic conversion at the engine's default period. The client's blocks are at most
            // the requested size; the engine wakes us every default period.
            REFERENCE_TIME defaultPeriod = 0;
            REFERENCE_TIME minimumPeriod = 0;
            if (FAILED(render_->GetDevicePeriod(&defaultPeriod, &minimumPeriod)) || defaultPeriod <= 0) {
                defaultPeriod = 100000; // 10 ms
            }
            const auto enginePeriodFrames = static_cast<std::uint32_t>(static_cast<double>(defaultPeriod) * rate / 1.0e7 + 0.5);
            period = config.bufferFrames > 0 ? config.bufferFrames : enginePeriodFrames;
            const REFERENCE_TIME periodHns = static_cast<REFERENCE_TIME>(static_cast<double>(period) * 1.0e7 / rate + 0.5);
            const REFERENCE_TIME bufferHns = std::max<REFERENCE_TIME>(2 * periodHns, 2 * defaultPeriod);
            KEEL_TRY(activate(device, false)); // a fresh client: one that failed InitializeSharedAudioStream cannot be reused
            DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
            if (!nativeFormat) {
                flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            }
            hr = render_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, bufferHns, 0, format_.wave(), nullptr);
            if (hr == AUDCLNT_E_DEVICE_IN_USE) {
                return base::baseError(base::BaseError::Busy,
                                       "IAudioClient::Initialize (shared) failed: another client holds the endpoint in exclusive mode");
            }
            if (FAILED(hr)) {
                return base::baseError(base::BaseError::Unsupported, "IAudioClient::Initialize (shared) failed");
            }
        }
        return finishOpen(period, rate, channels, false);
    }

    base::Status openExclusive(IMMDevice& device, const StreamConfig& config) {
        Format own;
        const bool haveOwn = deviceFormat(device, own);
        const std::uint32_t rate = config.sampleRate > 0.0 ? static_cast<std::uint32_t>(config.sampleRate + 0.5)
                                                          : (haveOwn ? static_cast<std::uint32_t>(own.rate()) : 48000u);
        const std::uint32_t channels = config.outputChannels > 0 ? std::min(config.outputChannels, kMaxChannels)
                                                                 : (haveOwn ? own.channels() : 2u);
        std::vector<Format> candidates;
        if (haveOwn && own.channels() == channels && static_cast<std::uint32_t>(own.rate()) == rate) {
            candidates.push_back(own);
        }
        for (Format::Sample sample : {Format::Sample::Float32, Format::Sample::Int32, Format::Sample::Int24Packed, Format::Sample::Int16}) {
            Format f = makeFormat(sample, channels, rate);
            if (haveOwn && own.channels() == channels) {
                f.ext.dwChannelMask = own.ext.dwChannelMask;
            }
            candidates.push_back(f);
        }
        KEEL_TRY(activate(device, false));
        bool found = false;
        for (const Format& candidate : candidates) {
            WAVEFORMATEX* closest = nullptr;
            const HRESULT hr = render_->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, candidate.wave(), &closest);
            if (closest != nullptr) {
                CoTaskMemFree(closest);
            }
            if (hr == S_OK) {
                format_ = candidate;
                found = true;
                break;
            }
        }
        if (!found) {
            return base::baseError(base::BaseError::Unsupported, "no exclusive-mode format at this rate and channel count");
        }
        REFERENCE_TIME defaultPeriod = 0;
        REFERENCE_TIME minimumPeriod = 0;
        if (FAILED(render_->GetDevicePeriod(&defaultPeriod, &minimumPeriod)) || minimumPeriod <= 0) {
            minimumPeriod = 30000;
            defaultPeriod = 100000;
        }
        std::uint32_t period = config.bufferFrames > 0 ? config.bufferFrames
                                                       : static_cast<std::uint32_t>(static_cast<double>(defaultPeriod) * rate / 1.0e7 + 0.5);
        REFERENCE_TIME periodHns = static_cast<REFERENCE_TIME>(static_cast<double>(period) * 1.0e7 / rate + 0.5);
        periodHns = std::max(periodHns, minimumPeriod);
        HRESULT hr = render_->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, periodHns, periodHns, format_.wave(), nullptr);
        if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
            UINT32 alignedFrames = 0;
            if (FAILED(render_->GetBufferSize(&alignedFrames)) || alignedFrames == 0) {
                return base::baseError(base::BaseError::SystemCall, "GetBufferSize failed after an alignment error");
            }
            periodHns = static_cast<REFERENCE_TIME>(1.0e7 * static_cast<double>(alignedFrames) / rate + 0.5);
            KEEL_TRY(activate(device, false));
            hr = render_->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, periodHns, periodHns, format_.wave(), nullptr);
        }
        if (hr == AUDCLNT_E_DEVICE_IN_USE) {
            return base::baseError(base::BaseError::Busy, "IAudioClient::Initialize (exclusive) failed: another client is using the endpoint");
        }
        if (FAILED(hr)) {
            return base::baseError(base::BaseError::Unsupported, "IAudioClient::Initialize (exclusive) failed");
        }
        UINT32 bufferFrames = 0;
        if (FAILED(render_->GetBufferSize(&bufferFrames)) || bufferFrames == 0) {
            return base::baseError(base::BaseError::SystemCall, "GetBufferSize failed");
        }
        return finishOpen(bufferFrames, rate, channels, true);
    }

    base::Status finishOpen(std::uint32_t period, std::uint32_t rate, std::uint32_t channels, bool exclusive) {
        if (FAILED(render_->SetEventHandle(event_))) {
            return base::baseError(base::BaseError::SystemCall, "SetEventHandle failed");
        }
        if (FAILED(render_->GetService(__uuidof(IAudioRenderClient), renderClient_.putVoid()))) {
            return base::baseError(base::BaseError::SystemCall, "IAudioRenderClient unavailable");
        }
        if (FAILED(render_->GetBufferSize(&renderBufferFrames_)) || renderBufferFrames_ == 0) {
            return base::baseError(base::BaseError::SystemCall, "GetBufferSize failed");
        }
        exclusive_ = exclusive;
        info_.sampleRate = static_cast<double>(rate);
        info_.bufferFrames = std::min<std::uint32_t>(period, renderBufferFrames_);
        info_.outputChannels = channels;
        REFERENCE_TIME latency = 0;
        if (SUCCEEDED(render_->GetStreamLatency(&latency)) && latency > 0) {
            info_.outputLatency = static_cast<base::Frames>(static_cast<double>(latency) * rate / 1.0e7 + 0.5);
        }
        info_.outputLatency += exclusive ? info_.bufferFrames : renderBufferFrames_;
        periodNanos_ = static_cast<std::uint64_t>(static_cast<double>(info_.bufferFrames) * 1.0e9 / rate);
        return {};
    }

    base::Status openCapture(const base::NonRealtime& nrt, IMMDevice& device, const StreamConfig& config) {
        if (FAILED(device.Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, capture_.putVoid()))) {
            return base::baseError(base::BaseError::SystemCall, "IMMDevice::Activate (capture) failed");
        }
        WAVEFORMATEX* mixWave = nullptr;
        if (FAILED(capture_->GetMixFormat(&mixWave)) || mixWave == nullptr) {
            return base::baseError(base::BaseError::SystemCall, "GetMixFormat (capture) failed");
        }
        Format mix;
        const bool mixParsed = parseFormat(mixWave, mix);
        CoTaskMemFree(mixWave);
        if (!mixParsed) {
            return base::baseError(base::BaseError::Unsupported, "the capture mix format is not one this backend converts");
        }
        const auto rate = static_cast<std::uint32_t>(info_.sampleRate + 0.5);
        const std::uint32_t channels = config.inputChannels > 0 ? std::min(config.inputChannels, kMaxChannels) : mix.channels();
        captureFormat_ = makeFormat(Format::Sample::Float32, channels, rate);
        captureFormat_.ext.dwChannelMask = channels == mix.channels() ? mix.ext.dwChannelMask : 0;
        const REFERENCE_TIME bufferHns = static_cast<REFERENCE_TIME>(4.0 * static_cast<double>(info_.bufferFrames) * 1.0e7 / rate) + 200000;
        const bool native = channels == mix.channels() && rate == static_cast<std::uint32_t>(mix.rate());
        const DWORD flags = native ? 0u : (AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY);
        if (FAILED(capture_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, bufferHns, 0, captureFormat_.wave(), nullptr))) {
            return base::baseError(base::BaseError::Unsupported, "IAudioClient::Initialize (capture) failed");
        }
        if (FAILED(capture_->GetService(__uuidof(IAudioCaptureClient), captureClient_.putVoid()))) {
            return base::baseError(base::BaseError::SystemCall, "IAudioCaptureClient unavailable");
        }
        info_.inputChannels = channels;
        REFERENCE_TIME latency = 0;
        if (SUCCEEDED(capture_->GetStreamLatency(&latency)) && latency > 0) {
            info_.inputLatency = static_cast<base::Frames>(static_cast<double>(latency) * rate / 1.0e7 + 0.5);
        }
        info_.inputLatency += info_.bufferFrames;
        ring_.allocate(nrt, channels, std::max<std::uint32_t>(8 * info_.bufferFrames, 4096));
        return {};
    }

    bool prefill() noexcept {
        BYTE* data = nullptr;
        if (FAILED(renderClient_->GetBuffer(renderBufferFrames_, &data))) {
            return false;
        }
        return SUCCEEDED(renderClient_->ReleaseBuffer(renderBufferFrames_, AUDCLNT_BUFFERFLAGS_SILENT));
    }

    static void threadEntry(void* context) noexcept { static_cast<WasapiStream*>(context)->run(); }

    void run() noexcept {
        ComInit com;
        stats_.setRealtimePriority(thread_.priorityStatus().ok());
        const DWORD timeoutMs = static_cast<DWORD>(std::max<std::uint64_t>(200, 8 * periodNanos_ / 1'000'000));
        int timeouts = 0;
        while (!stop_.load(std::memory_order_acquire)) {
            const DWORD waited = WaitForSingleObject(event_, timeoutMs);
            if (stop_.load(std::memory_order_acquire)) {
                break;
            }
            if (waited != WAIT_OBJECT_0) {
                if (++timeouts >= 5) {
                    failed_.store(true, std::memory_order_release);
                    break;
                }
                continue;
            }
            timeouts = 0;
            if (captureClient_ && !drainCapture()) {
                failed_.store(true, std::memory_order_release);
                break;
            }
            if (!renderAvailable()) {
                failed_.store(true, std::memory_order_release);
                break;
            }
        }
    }

    bool drainCapture() noexcept {
        for (;;) {
            UINT32 packet = 0;
            if (FAILED(captureClient_->GetNextPacketSize(&packet))) {
                return false;
            }
            if (packet == 0) {
                return true;
            }
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (FAILED(captureClient_->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) {
                return false;
            }
            // A discontinuity is counted, never acted on: the packet's data still goes into the ring.
            if (detail::countsAsDiscontinuity((flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0, capturePrimed_)) {
                stats_.addInputDiscontinuity();
            }
            if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr) {
                stats_.addInputDrops(ring_.writeSilence(frames));
            } else {
                stats_.addInputDrops(ring_.writeInterleaved(reinterpret_cast<const float*>(data), frames, captureFormat_.channels()));
            }
            capturePrimed_ = true;
            if (FAILED(captureClient_->ReleaseBuffer(frames))) {
                return false;
            }
        }
    }

    bool renderAvailable() noexcept {
        UINT32 available = renderBufferFrames_;
        if (!exclusive_) {
            UINT32 padding = 0;
            if (FAILED(render_->GetCurrentPadding(&padding))) {
                return false;
            }
            available = padding < renderBufferFrames_ ? renderBufferFrames_ - padding : 0;
        }
        while (available > 0) {
            const UINT32 frames = std::min<UINT32>(available, info_.bufferFrames);
            BYTE* data = nullptr;
            const HRESULT hr = renderClient_->GetBuffer(frames, &data);
            if (FAILED(hr)) {
                return hr == AUDCLNT_E_BUFFER_TOO_LARGE; // the engine reclaimed room; wait for the next event
            }
            renderBlock(frames, data);
            if (FAILED(renderClient_->ReleaseBuffer(frames, 0))) {
                return false;
            }
            available -= frames;
        }
        return true;
    }

    void renderBlock(std::uint32_t frames, BYTE* deviceOut) noexcept {
        audio::View<const float> input;
        if (info_.inputChannels > 0) {
            // Padding before the first capture packet is start-up latency, not a drop.
            const std::uint32_t padded = ring_.readInto(planarIn_.view(frames), frames);
            if (capturePrimed_) {
                stats_.addInputDrops(padded);
            }
            input = planarIn_.constView().slice(0, frames);
        }
        const audio::View<float> output = planarOut_.view(frames);
        detail::runCallback(context_, *client_, input, output, frames, position_, info_.sampleRate, stats_);
        position_ += static_cast<base::SamplePosition>(frames);
        const std::uint32_t channels = info_.outputChannels;
        const std::uint32_t samples = frames * channels;
        switch (format_.sample) {
        case Format::Sample::Float32:
            audio::interleave(output, audio::Interleaved<float>(reinterpret_cast<float*>(deviceOut), channels, frames));
            break;
        case Format::Sample::Int16:
            audio::interleave(output, audio::Interleaved<float>(interleaved_.data(), channels, frames));
            audio::convertFloatToInt16(interleaved_.data(), reinterpret_cast<std::int16_t*>(deviceOut), samples);
            break;
        case Format::Sample::Int24Packed:
            audio::interleave(output, audio::Interleaved<float>(interleaved_.data(), channels, frames));
            audio::convertFloatToInt24(interleaved_.data(), deviceOut, samples);
            break;
        case Format::Sample::Int32:
            audio::interleave(output, audio::Interleaved<float>(interleaved_.data(), channels, frames));
            audio::convertFloatToInt32(interleaved_.data(), reinterpret_cast<std::int32_t*>(deviceOut), samples);
            break;
        }
    }

    StreamClient* client_;
    rt::RealtimeThreadContext context_;
    StreamInfo info_;
    ComRef<IAudioClient> render_;
    ComRef<IAudioClient3> render3_;
    ComRef<IAudioRenderClient> renderClient_;
    ComRef<IAudioClient> capture_;
    ComRef<IAudioCaptureClient> captureClient_;
    Format format_;
    Format captureFormat_;
    HANDLE event_ = nullptr;
    UINT32 renderBufferFrames_ = 0;
    bool exclusive_ = false;
    bool capturePrimed_ = false; ///< the capture client has delivered its first packet
    std::uint64_t periodNanos_ = 0;
    audio::Buffer<float> planarOut_;
    audio::Buffer<float> planarIn_;
    std::vector<float> interleaved_;
    CaptureRing ring_;
    detail::StatsAccumulator stats_;
    base::Thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_{false};
    std::atomic<bool> failed_{false};
    base::SamplePosition position_ = 0;
};

class WasapiBackend final : public AudioBackend {
public:
    WasapiBackend() = default;
    ~WasapiBackend() override {
        if (enumerator_ && sink_ != nullptr) {
            enumerator_->UnregisterEndpointNotificationCallback(sink_);
        }
        if (sink_ != nullptr) {
            sink_->Release();
        }
    }

    bool init() {
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), enumerator_.putVoid()))) {
            return false;
        }
        sink_ = new ChangeSink(changed_);
        if (FAILED(enumerator_->RegisterEndpointNotificationCallback(sink_))) {
            sink_->Release();
            sink_ = nullptr;
        }
        return true;
    }

    [[nodiscard]] const char* name() const noexcept override { return "wasapi"; }

    base::Result<std::vector<DeviceInfo>> enumerate(const base::NonRealtime&, Direction direction) override {
        const EDataFlow flow = direction == Direction::Output ? eRender : eCapture;
        ComRef<IMMDeviceCollection> collection;
        if (FAILED(enumerator_->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, collection.put()))) {
            return base::baseError(base::BaseError::SystemCall, "EnumAudioEndpoints failed");
        }
        std::string defaultId;
        {
            ComRef<IMMDevice> def;
            if (SUCCEEDED(enumerator_->GetDefaultAudioEndpoint(flow, eMultimedia, def.put()))) {
                LPWSTR id = nullptr;
                if (SUCCEEDED(def->GetId(&id)) && id != nullptr) {
                    defaultId = std::string(kPrefix) + narrow(id);
                    CoTaskMemFree(id);
                }
            }
        }
        UINT count = 0;
        if (FAILED(collection->GetCount(&count))) {
            count = 0;
        }
        std::vector<DeviceInfo> devices;
        for (UINT i = 0; i < count; ++i) {
            ComRef<IMMDevice> device;
            if (FAILED(collection->Item(i, device.put()))) {
                continue;
            }
            DeviceInfo info;
            info.backend = "wasapi";
            info.direction = direction;
            LPWSTR id = nullptr;
            if (SUCCEEDED(device->GetId(&id)) && id != nullptr) {
                info.id = std::string(kPrefix) + narrow(id);
                CoTaskMemFree(id);
            }
            ComRef<IPropertyStore> store;
            if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, store.put()))) {
                PROPVARIANT value;
                PropVariantInit(&value);
                if (SUCCEEDED(store->GetValue(kFriendlyName, &value)) && value.vt == VT_LPWSTR) {
                    info.name = narrow(value.pwszVal);
                }
                PropVariantClear(&value);
            }
            if (info.name.empty()) {
                info.name = info.id;
            }
            info.isDefault = !defaultId.empty() && info.id == defaultId;
            ComRef<IAudioClient3> client3;
            ComRef<IAudioClient> client;
            if (SUCCEEDED(device->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, client3.putVoid()))) {
                client3->AddRef();
                client = ComRef<IAudioClient>(client3.get());
            } else if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.putVoid()))) {
                devices.push_back(std::move(info));
                continue;
            }
            WAVEFORMATEX* mixWave = nullptr;
            if (SUCCEEDED(client->GetMixFormat(&mixWave)) && mixWave != nullptr) {
                info.channels = mixWave->nChannels;
                info.defaultSampleRate = static_cast<double>(mixWave->nSamplesPerSec);
                if (client3) {
                    UINT32 def = 0;
                    UINT32 fundamental = 0;
                    UINT32 minimum = 0;
                    UINT32 maximum = 0;
                    if (SUCCEEDED(client3->GetSharedModeEnginePeriod(mixWave, &def, &fundamental, &minimum, &maximum))) {
                        info.defaultBufferFrames = def;
                        info.minimumBufferFrames = minimum;
                    }
                }
                if (info.defaultBufferFrames == 0) {
                    REFERENCE_TIME defaultPeriod = 0;
                    REFERENCE_TIME minimumPeriod = 0;
                    if (SUCCEEDED(client->GetDevicePeriod(&defaultPeriod, &minimumPeriod))) {
                        info.defaultBufferFrames = static_cast<base::Frames>(static_cast<double>(defaultPeriod) * info.defaultSampleRate / 1.0e7 + 0.5);
                        info.minimumBufferFrames = static_cast<base::Frames>(static_cast<double>(minimumPeriod) * info.defaultSampleRate / 1.0e7 + 0.5);
                    }
                }
                CoTaskMemFree(mixWave);
            }
            Format own;
            if (direction == Direction::Output && deviceFormat(*device, own)) {
                WAVEFORMATEX* closest = nullptr;
                info.supportsExclusive = client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, own.wave(), &closest) == S_OK;
                if (closest != nullptr) {
                    CoTaskMemFree(closest);
                }
            }
            devices.push_back(std::move(info));
        }
        return devices;
    }

    base::Result<std::unique_ptr<AudioStream>> open(const base::NonRealtime& nrt, const StreamConfig& config, StreamClient& client) override {
        auto stream = std::make_unique<WasapiStream>(nrt, client);
        KEEL_TRY(stream->open(nrt, *enumerator_, config));
        return std::unique_ptr<AudioStream>(std::move(stream));
    }

    [[nodiscard]] bool takeDevicesChanged() noexcept override { return changed_.exchange(false, std::memory_order_acq_rel); }

private:
    ComInit com_;
    ComRef<IMMDeviceEnumerator> enumerator_;
    ChangeSink* sink_ = nullptr;
    std::atomic<bool> changed_{false};
};

} // namespace

std::unique_ptr<AudioBackend> createWasapiBackend(const base::NonRealtime&) {
    auto backend = std::make_unique<WasapiBackend>();
    if (!backend->init()) {
        return nullptr;
    }
    return backend;
}

} // namespace keel::devices

#endif
