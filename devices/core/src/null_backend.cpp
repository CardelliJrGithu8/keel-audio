#include <keel/devices/null_backend.hpp>

#include <keel/base/clock.hpp>
#include <keel/base/thread.hpp>
#include <keel/devices/detail/stream_support.hpp>

#include <algorithm>
#include <atomic>

namespace keel::devices {

class NullStream final : public AudioStream {
public:
    NullStream(const base::NonRealtime& nrt, NullAudioBackend& backend, const StreamConfig& config, StreamClient& client)
        : backend_(&backend), client_(&client), context_(nrt, rt::RealtimeThreadContext::Config{}) {
        const NullBackendOptions& o = backend.options_;
        info_.sampleRate = config.sampleRate > 0.0 ? config.sampleRate : o.sampleRate;
        info_.bufferFrames = config.bufferFrames > 0 ? config.bufferFrames : o.bufferFrames;
        info_.outputChannels = config.outputChannels > 0 ? std::min(config.outputChannels, 64u) : o.channels;
        info_.inputChannels = config.inputDevice.empty() ? 0 : (config.inputChannels > 0 ? std::min(config.inputChannels, 64u) : o.channels);
        info_.mode = config.mode;
        info_.outputDevice = "Null output";
        info_.inputDevice = config.inputDevice.empty() ? "" : "Null input";
        info_.backend = "null";
        output_ = audio::Buffer<float>(nrt, info_.outputChannels, info_.bufferFrames);
        if (info_.inputChannels > 0) {
            input_ = audio::Buffer<float>(nrt, info_.inputChannels, info_.bufferFrames);
        }
        paced_ = o.paced;
        backend_->streams_.push_back(this);
    }

    ~NullStream() override {
        base::NonRealtime nrt;
        stop(nrt);
        auto& streams = backend_->streams_;
        streams.erase(std::remove(streams.begin(), streams.end(), this), streams.end());
    }

    base::Status start(const base::NonRealtime& nrt) override {
        if (running_.load(std::memory_order_acquire)) {
            return {};
        }
        client_->streamStarted(info_);
        position_ = 0;
        stats_.resetStart(); // the time stopped is not a start gap; before the thread, which then owns it
        running_.store(true, std::memory_order_release);
        if (paced_) {
            stop_.store(false, std::memory_order_release);
            const base::Status started = thread_.start(nrt, "keel-null-audio", &NullStream::threadEntry, this, base::ThreadPriority::High);
            if (!started.ok()) {
                running_.store(false, std::memory_order_release);
                return started;
            }
        }
        return {};
    }

    void stop(const base::NonRealtime& nrt) override {
        if (!running_.load(std::memory_order_acquire)) {
            return;
        }
        if (paced_) {
            stop_.store(true, std::memory_order_release);
            if (thread_.joinable()) {
                thread_.join(nrt);
            }
        }
        running_.store(false, std::memory_order_release);
        client_->streamStopped();
    }

    [[nodiscard]] bool running() const noexcept override { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] bool failed() const noexcept override { return false; }
    [[nodiscard]] const StreamInfo& info() const noexcept override { return info_; }
    [[nodiscard]] StreamStats stats() const noexcept override { return stats_.snapshot(); }

    void callback() noexcept {
        const audio::View<const float> input = info_.inputChannels > 0 ? input_.constView() : audio::View<const float>{};
        detail::runCallback(context_, *client_, input, output_.view(), info_.bufferFrames, position_, info_.sampleRate, stats_);
        position_ += static_cast<base::SamplePosition>(info_.bufferFrames);
    }

    [[nodiscard]] bool paced() const noexcept { return paced_; }

private:
    static void threadEntry(void* context) noexcept {
        auto* self = static_cast<NullStream*>(context);
        self->stats_.setRealtimePriority(self->thread_.priorityStatus().ok());
        const std::uint64_t period = static_cast<std::uint64_t>(static_cast<double>(self->info_.bufferFrames) * 1.0e9 / self->info_.sampleRate);
        std::uint64_t next = base::monotonicNanos();
        while (!self->stop_.load(std::memory_order_acquire)) {
            self->callback();
            next += period;
            // Sleep in coarse steps, then yield up to the deadline.
            for (;;) {
                const std::uint64_t now = base::monotonicNanos();
                if (now >= next) {
                    break;
                }
                if (next - now > 2'000'000) {
                    base::NonRealtime nrt;
                    base::sleepMillis(nrt, 1);
                } else {
                    base::yieldThread();
                }
                if (self->stop_.load(std::memory_order_acquire)) {
                    break;
                }
            }
            if (base::monotonicNanos() > next + 10 * period) {
                next = base::monotonicNanos(); // fell far behind (debugger, sleep): resynchronise
            }
        }
    }

    NullAudioBackend* backend_;
    StreamClient* client_;
    rt::RealtimeThreadContext context_;
    StreamInfo info_;
    audio::Buffer<float> output_;
    audio::Buffer<float> input_;
    detail::StatsAccumulator stats_;
    base::Thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_{false};
    base::SamplePosition position_ = 0;
    bool paced_ = true;
};

base::Result<std::vector<DeviceInfo>> NullAudioBackend::enumerate(const base::NonRealtime&, Direction direction) {
    DeviceInfo d;
    d.id = direction == Direction::Output ? kOutputId : kInputId;
    d.name = direction == Direction::Output ? "Null output" : "Null input";
    d.backend = "null";
    d.direction = direction;
    d.channels = options_.channels;
    d.defaultSampleRate = options_.sampleRate;
    d.defaultBufferFrames = options_.bufferFrames;
    d.minimumBufferFrames = 16;
    d.isDefault = true;
    d.supportsExclusive = false;
    return std::vector<DeviceInfo>{d};
}

base::Result<std::unique_ptr<AudioStream>> NullAudioBackend::open(const base::NonRealtime& nrt, const StreamConfig& config,
                                                                  StreamClient& client) {
    if (!config.outputDevice.empty() && config.outputDevice != kOutputId) {
        return base::baseError(base::BaseError::NotFound, "unknown null output device");
    }
    if (!config.inputDevice.empty() && config.inputDevice != kInputId) {
        return base::baseError(base::BaseError::NotFound, "unknown null input device");
    }
    if (config.mode == ShareMode::Exclusive) {
        return base::baseError(base::BaseError::Unsupported, "the null backend has no exclusive mode");
    }
    return std::unique_ptr<AudioStream>(new NullStream(nrt, *this, config, client));
}

void NullAudioBackend::pump(const base::NonRealtime& nrt, std::uint32_t blocks) {
    static_cast<void>(nrt);
    for (NullStream* s : streams_) {
        if (!s->paced() && s->running()) {
            for (std::uint32_t i = 0; i < blocks; ++i) {
                s->callback();
            }
        }
    }
}

} // namespace keel::devices
