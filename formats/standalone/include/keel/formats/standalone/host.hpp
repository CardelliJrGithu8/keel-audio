#pragma once

#include <keel/audio/buffer.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/devices/device.hpp>
#include <keel/devices/manager.hpp>
#include <keel/devices/midi.hpp>
#include <keel/events/midi1.hpp>
#include <keel/events/stream.hpp>
#include <keel/events/transport.hpp>
#include <keel/processor/host_link.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/model.hpp>
#include <keel/rt/atomic_value.hpp>
#include <keel/rt/spsc_queue.hpp>
#include <keel/rt/worker_pool.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

// The standalone adapter (docs/PLUGIN_FORMATS.md §4, docs/ARCHITECTURE.md §12): the host that a
// standalone application is. It owns the device manager, one audio stream, one MIDI input and
// one MIDI output, and an Instance; it configures the instance from the stream's format, turns
// MIDI messages into events with estimated frame offsets, runs a free-running transport, hands
// the instance's outgoing events to the MIDI output, and implements HostLink.
//
// Threads: Control (the application's main thread) for everything except render(), which the
// stream calls on its realtime thread, and midiReceived(), which the MIDI driver's thread calls.
// The instance's Control entry points are only ever reached from the Control thread here, so
// no locking is needed around them (RS-14 is the Instance's own mutex, taken by adapters whose
// hosts have several non-realtime threads).

namespace keel::formats::standalone {

using InstanceFactory = std::unique_ptr<processor::Instance> (*)(const base::NonRealtime& nrt, processor::HostLink& host);

/// Instance creation for a model type: models that take the NonRealtime token receive it, plain
/// models are default-constructed.
template <processor::Model M>
std::unique_ptr<processor::Instance> makeInstance(const base::NonRealtime& nrt, processor::HostLink& host) {
    if constexpr (std::is_constructible_v<M, const base::NonRealtime&>) {
        return processor::Instance::create<M>(nrt, host, nrt);
    } else {
        return processor::Instance::create<M>(nrt, host);
    }
}

struct HostOptions {
    std::uint32_t eventCapacity = 512;      ///< events per block, each direction
    std::uint32_t midiQueueCapacity = 1024; ///< MIDI messages queued between callbacks, each direction
    double tempo = 120.0;
    bool playing = true;
    /// The range a tuning the product sends out is written to MIDI with: the receiving device's. A bend that comes
    /// in is read at the range the product's note port declares (NotePortSpec::bendRangeSemitones, ADR-0055).
    float bendRangeSemitones = events::midi1::kDefaultBendRange;
    std::uint32_t workers = 0;              ///< realtime worker threads offered to the product per block (docs/MULTICORE.md); 0: none
};

struct HostStats {
    std::uint64_t blocks = 0;
    std::uint64_t processErrors = 0;
    std::uint64_t midiIn = 0;         ///< messages received from the device
    std::uint64_t midiInDropped = 0;  ///< messages lost because the queue was full
    std::uint64_t eventsDropped = 0;  ///< events lost because the block's stream was full
    std::uint64_t midiOut = 0;        ///< messages sent to the output device
    std::uint64_t midiOutDropped = 0;
};

/// What idle() noticed on the Control thread.
struct IdleReport {
    bool streamFailed = false;     ///< the stream broke (device removed); a reopen was attempted
    bool streamReopened = false;   ///< the stream is running again after a failure or restart
    bool devicesChanged = false;   ///< a device appeared, disappeared or the default changed
    bool restartRequested = false; ///< the product asked for a restart (latency or layout change)
    base::Status reopenStatus{};   ///< the reopen's outcome when one was attempted
};

class Host final : public devices::StreamClient, public devices::MidiInputClient, public processor::HostLink {
public:
    /// `manager` null: the platform's backends (DeviceManager::create); tests pass their own.
    Host(const base::NonRealtime& nrt, const HostOptions& options = {}, std::unique_ptr<devices::DeviceManager> manager = nullptr);
    ~Host() override;
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    // ---- The product --------------------------------------------------------------------------

    /// Creates the instance with this host as its link. Once per host, before opening a stream.
    [[nodiscard]] base::Status createInstance(InstanceFactory factory);
    [[nodiscard]] bool hasInstance() const noexcept { return instance_ != nullptr; }
    [[nodiscard]] processor::Instance& instance() noexcept { return *instance_; }
    [[nodiscard]] const processor::Instance& instance() const noexcept { return *instance_; }

    /// Sets a parameter from its id text and a value in the parameter's own text form
    /// ("chain.gain", "-6"). False when the id or the text is unknown.
    [[nodiscard]] bool setParameterText(std::string_view idText, const char* valueText);

    // ---- Devices ------------------------------------------------------------------------------

    [[nodiscard]] devices::DeviceManager& devices() noexcept { return *manager_; }

    /// Opens the stream described by `config` (device ids from the manager's listings), configures
    /// and activates the instance for its format, and starts it. Replaces a running stream.
    [[nodiscard]] base::Status openStream(const devices::StreamConfig& config);
    void closeStream();
    [[nodiscard]] bool streamRunning() const noexcept { return stream_ != nullptr && stream_->running(); }
    [[nodiscard]] const devices::StreamInfo* streamInfo() const noexcept { return stream_ != nullptr ? &stream_->info() : nullptr; }
    /// The running stream's statistics, or after `closeStream()` the closed stream's final ones
    /// (read them after closing for a snapshot consistent with `stats()`: no callback runs then).
    [[nodiscard]] devices::StreamStats streamStats() const noexcept { return stream_ != nullptr ? stream_->stats() : lastStreamStats_; }
    [[nodiscard]] const devices::StreamConfig& streamConfig() const noexcept { return config_; }

    /// Whether the device's input reaches the model. Off, every input bus carries silence (with its
    /// constant bits set) while the device keeps running, so switching either way is immediate and
    /// never reopens the stream: what keeps an effect's standalone from feeding the speakers back
    /// into the microphone before the person asks for the input. On by default; the application
    /// shell turns it off for a model with an audio input (app::Config::inputEnabled).
    void setInputEnabled(bool enabled) noexcept { inputEnabled_.store(enabled, std::memory_order_relaxed); }
    [[nodiscard]] bool inputEnabled() const noexcept { return inputEnabled_.load(std::memory_order_relaxed); }
    /// Whether the model declares an audio input bus at all. False before createInstance().
    [[nodiscard]] bool modelTakesAudioInput() const noexcept;

    /// Where one input bus gets its audio. The device's input channels are dealt out when the stream
    /// opens: the main input bus takes them from the first channel, as many as its layout holds, and
    /// every other input bus - a sidechain - takes what is left, in Spec order. A bus the device has
    /// no channels left for hears silence, with its constant bits set (docs/adr/0049). Asked for by
    /// COLLISION (2026-09-25): a sidechain product's standalone could never hear its key, whatever
    /// device it was given.
    struct InputFeed {
        const char* bus = "";               ///< the bus's name from the Spec
        bool main = false;
        std::uint32_t channels = 0;         ///< the bus's configured channels
        std::uint32_t firstDeviceChannel = 0;
        std::uint32_t deviceChannels = 0;   ///< 0: none left for it, and it hears silence
    };
    /// Every input bus's feed for the running stream, in Spec order; empty with no stream.
    [[nodiscard]] std::vector<InputFeed> inputFeeds() const;

    [[nodiscard]] base::Status openMidiInput(std::string_view id);
    [[nodiscard]] base::Status openMidiOutput(std::string_view id);
    void closeMidi();
    /// One side only; closeMidi() closes both.
    void closeMidiInput();
    void closeMidiOutput();
    [[nodiscard]] const devices::MidiInput* midiInput() const noexcept { return midiIn_.get(); }
    [[nodiscard]] const devices::MidiOutput* midiOutput() const noexcept { return midiOut_.get(); }

    // ---- Transport ------------------------------------------------------------------------------

    void setTempo(double bpm) noexcept { tempo_.store(bpm); }
    [[nodiscard]] double tempo() const noexcept { return tempo_.load(); }
    void setPlaying(bool playing) noexcept { playing_.store(playing); }
    [[nodiscard]] bool playing() const noexcept { return playing_.load(); }

    // ---- Housekeeping ---------------------------------------------------------------------------

    /// Control thread, from the application's idle loop: reopens a failed stream or one the
    /// product asked to restart, flushes parameter traffic while no stream runs, forwards the
    /// instance's outgoing events to the MIDI output, reports device changes.
    [[nodiscard]] IdleReport idle();

    // ---- Session ------------------------------------------------------------------------------

    /// The instance's Project state as a JSON document (docs/adr/0014); loadSession accepts the
    /// binary form as well.
    [[nodiscard]] base::Status saveSession(const char* path);
    [[nodiscard]] base::Status loadSession(const char* path);
    /// True when the state changed since the last save or load.
    [[nodiscard]] bool dirty() const noexcept;

    [[nodiscard]] HostStats stats() const noexcept;
    [[nodiscard]] const HostOptions& options() const noexcept { return options_; }
    /// The worker pool started with the stream when `options.workers` > 0 (null otherwise). It is
    /// offered to the product only while ready (every worker with realtime scheduling).
    [[nodiscard]] const rt::WorkerPool* workerPool() const noexcept { return pool_.get(); }

    // ---- devices::StreamClient (realtime thread) ------------------------------------------------
    void render(devices::StreamBlock& block) noexcept override;
    void streamStarted(const devices::StreamInfo& info) override;
    void streamStopped() override;

    // ---- devices::MidiInputClient (driver thread) -------------------------------------------------
    void midiReceived(const devices::MidiMessage& message) noexcept override;

    // ---- processor::HostLink (Control or realtime, as the product calls them) --------------------
    void requestRestart() noexcept override { restartRequested_.store(true, std::memory_order_release); }
    /// A new latency reopens the stream at the next idle(), whose configure sizes the bypass delay for it.
    void latencyChanged(base::Frames latency) noexcept override {
        latency_.store(latency, std::memory_order_relaxed);
        restartRequested_.store(true, std::memory_order_release);
    }
    void stateDirty() noexcept override { dirtyReported_.store(true, std::memory_order_release); }
    void requestFlush() noexcept override { flushRequested_.store(true, std::memory_order_release); }
    void requestResize(std::uint32_t width, std::uint32_t height) noexcept override {
        resize_.store((static_cast<std::uint64_t>(width) << 32) | height, std::memory_order_release);
    }
    /// The last size the product's editor asked for (width, height in device-independent pixels);
    /// zero when none. The window shell polls it.
    [[nodiscard]] bool takeResizeRequest(std::uint32_t& width, std::uint32_t& height) noexcept;

private:
    struct BusPlan {
        std::uint32_t specIndex = 0;
        bool input = false;
        bool active = false;
        bool main = false;
        std::uint32_t channels = 0;
        bool direct = false; ///< the device buffer is used as the bus buffer (no copy)
        std::uint32_t deviceFirst = 0;    ///< input: the first device channel this bus takes
        std::uint32_t deviceChannels = 0; ///< input: how many device channels it takes (0: none)
    };

    base::Status configureFor(const devices::StreamInfo& info);
    void deactivate();
    void drainMidiInto(const devices::StreamBlock& block) noexcept;
    void advanceTransport(const devices::StreamBlock& block) noexcept;
    void forwardEventsOut() noexcept;
    void flushIdle();

    const base::NonRealtime* nrt_;
    HostOptions options_;
    std::unique_ptr<devices::DeviceManager> manager_;
    std::unique_ptr<processor::Instance> instance_;
    std::unique_ptr<devices::AudioStream> stream_;
    devices::StreamStats lastStreamStats_{}; ///< the last closed stream's final statistics
    std::unique_ptr<devices::MidiInput> midiIn_;
    std::unique_ptr<devices::MidiOutput> midiOut_;
    std::unique_ptr<rt::WorkerPool> pool_;
    devices::StreamConfig config_;
    std::string midiInId_;
    std::string midiOutId_;

    // Block assembly (sized at configure, used on the realtime thread).
    std::vector<processor::BusConfig> busConfigs_;
    std::vector<BusPlan> plans_;
    std::vector<audio::Buffer<float>> buffers_; ///< one scratch buffer per bus, in spec order
    std::vector<processor::InputBus> inputBuses_;
    std::vector<processor::OutputBus> outputBuses_;
    events::Stream eventsIn_;
    events::Stream eventsOut_;
    events::midi1::Parser parser_;
    events::midi1::DecodeOptions decodeOptions_; ///< incoming MIDI, at the product's note port's bend range
    bool rawMidi_ = false;
    bool rawOnly_ = false; ///< the port takes a channel's bend and pressure raw (ADR-0055)
    double sampleRate_ = 0.0;
    base::Frames maxFrames_ = 0;
    bool configured_ = false;

    // MIDI queues: driver thread -> realtime thread, realtime thread -> Control thread.
    rt::SpscQueue<devices::MidiMessage> midiInQueue_;
    rt::SpscQueue<devices::MidiMessage> midiOutQueue_;

    // Transport (realtime thread writes; Control sets tempo and playing through atomics).
    events::Transport transport_;
    rt::AtomicValue<double> tempo_;
    rt::AtomicValue<bool> playing_;

    // Counters and flags.
    std::atomic<std::uint64_t> blocks_{0};
    std::atomic<std::uint64_t> processErrors_{0};
    std::atomic<std::uint64_t> midiIn_count_{0};
    std::atomic<std::uint64_t> midiInDropped_{0};
    std::atomic<std::uint64_t> midiOutCount_{0};
    std::atomic<std::uint64_t> midiOutDropped_{0};
    std::atomic<bool> restartRequested_{false};
    std::atomic<bool> inputEnabled_{true};
    std::atomic<bool> flushRequested_{false};
    std::atomic<bool> dirtyReported_{false};
    std::atomic<base::Frames> latency_{0};
    std::atomic<std::uint64_t> resize_{0};
    double meanNanos_ = 0.0;
    std::uint64_t worstNanos_ = 0;
    std::uint64_t overruns_ = 0;
};

} // namespace keel::formats::standalone
