// Device layer: the null backend (deterministic unpaced streams and paced streams on a thread),
// the device manager's routing and name resolution, MIDI message sizes and the stream statistics.

#include <keel/base/clock.hpp>
#include <keel/base/thread.hpp>
#include <keel/devices/detail/stream_support.hpp>
#include <keel/devices/manager.hpp>
#include <keel/devices/midi.hpp>
#include <keel/devices/null_backend.hpp>
#include <keel/testing/test.hpp>

#include <atomic>
#include <cstdio>
#include <memory>
#include <vector>

using namespace keel;
using namespace keel::devices;

namespace {

/// Records what every callback delivered and writes a recognisable ramp.
class RecordingClient final : public StreamClient {
public:
    void render(StreamBlock& block) noexcept override {
        const std::uint64_t now = base::monotonicNanos();
        if (callbacks.load(std::memory_order_relaxed) == 0) {
            firstNanos = now;
        }
        lastNanos = now;
        ++callbacks;
        lastFrames = block.frames;
        lastPosition = block.position;
        lastInputChannels = block.input.numChannels();
        lastOutputChannels = block.output.numChannels();
        hadToken = block.rt != nullptr && block.rt->registered();
        budget = block.budgetNanos;
        bool zero = true;
        for (std::uint32_t c = 0; c < block.output.numChannels() && zero; ++c) {
            for (std::uint32_t f = 0; f < block.frames; ++f) {
                if (block.output.at(c, f) != 0.0f) {
                    zero = false;
                    break;
                }
            }
        }
        outputWasZeroed = outputWasZeroed && zero;
        for (std::uint32_t c = 0; c < block.output.numChannels(); ++c) {
            for (std::uint32_t f = 0; f < block.frames; ++f) {
                block.output.at(c, f) = static_cast<float>(f) / 1024.0f;
            }
        }
    }
    void streamStarted(const StreamInfo& info) override {
        ++started;
        startedInfo = info;
    }
    void streamStopped() override { ++stopped; }

    std::atomic<std::uint64_t> callbacks{0};
    std::uint64_t firstNanos = 0; ///< the monotonic clock at the first callback
    std::uint64_t lastNanos = 0;  ///< and at the latest
    std::uint32_t lastFrames = 0;
    base::SamplePosition lastPosition = -1;
    std::uint32_t lastInputChannels = 0;
    std::uint32_t lastOutputChannels = 0;
    bool hadToken = false;
    bool outputWasZeroed = true;
    std::uint64_t budget = 0;
    int started = 0;
    int stopped = 0;
    StreamInfo startedInfo;
};

/// Polls until the client has seen `count` callbacks; false when `deadlineNanos` pass since `begin`
/// first. A paced test waits for progress instead of sleeping a fixed time, because a fixed sleep
/// assumes this thread wakes on time, which a loaded machine does not grant.
bool waitForCallbacks(const base::NonRealtime& nrt, const RecordingClient& client, std::uint64_t count, std::uint64_t begin,
                      std::uint64_t deadlineNanos) {
    while (client.callbacks.load() < count) {
        if (base::monotonicNanos() - begin > deadlineNanos) {
            return false;
        }
        base::sleepMillis(nrt, 1);
    }
    return true;
}

} // namespace

KEEL_TEST(null_backend_enumerates_one_device_per_direction) {
    const base::NonRealtime nrt;
    NullAudioBackend backend;
    auto outputs = backend.enumerate(nrt, Direction::Output);
    KEEL_REQUIRE(outputs.ok());
    KEEL_REQUIRE_EQ(outputs.value().size(), std::size_t{1});
    KEEL_CHECK_EQ(outputs.value()[0].id, std::string(NullAudioBackend::kOutputId));
    KEEL_CHECK_EQ(outputs.value()[0].channels, 2u);
    KEEL_CHECK(outputs.value()[0].isDefault);
    KEEL_CHECK_EQ(outputs.value()[0].backend, std::string("null"));
    auto inputs = backend.enumerate(nrt, Direction::Input);
    KEEL_REQUIRE(inputs.ok());
    KEEL_REQUIRE_EQ(inputs.value().size(), std::size_t{1});
    KEEL_CHECK_EQ(inputs.value()[0].direction == Direction::Input, true);
    KEEL_CHECK_EQ(backendOf(inputs.value()[0].id), std::string_view("null"));
    KEEL_CHECK(backendOf("unqualified").empty());
}

KEEL_TEST(null_stream_unpaced_delivers_deterministic_callbacks) {
    const base::NonRealtime nrt;
    NullBackendOptions options;
    options.paced = false;
    options.bufferFrames = 128;
    options.sampleRate = 48000.0;
    NullAudioBackend backend(options);
    RecordingClient client;
    StreamConfig config;
    config.outputDevice = NullAudioBackend::kOutputId;
    auto stream = backend.open(nrt, config, client);
    KEEL_REQUIRE(stream.ok());
    KEEL_CHECK_FALSE(stream.value()->running());
    backend.pump(nrt, 3); // not running: nothing happens
    KEEL_CHECK_EQ(client.callbacks.load(), std::uint64_t{0});

    KEEL_REQUIRE(stream.value()->start(nrt).ok());
    KEEL_CHECK(stream.value()->running());
    KEEL_CHECK_EQ(client.started, 1);
    KEEL_CHECK_EQ(client.startedInfo.bufferFrames, 128u);
    KEEL_CHECK_NEAR(client.startedInfo.sampleRate, 48000.0, 1e-9);
    backend.pump(nrt, 3);
    KEEL_CHECK_EQ(client.callbacks.load(), std::uint64_t{3});
    KEEL_CHECK_EQ(client.lastFrames, 128u);
    KEEL_CHECK_EQ(client.lastPosition, base::SamplePosition{256});
    KEEL_CHECK_EQ(client.lastInputChannels, 0u);
    KEEL_CHECK_EQ(client.lastOutputChannels, 2u);
    KEEL_CHECK(client.hadToken);
    KEEL_CHECK(client.outputWasZeroed); // the ramp written by the previous callback was cleared
    KEEL_CHECK_EQ(client.budget, std::uint64_t{128ull * 1000000000ull / 48000ull});

    const StreamStats stats = stream.value()->stats();
    KEEL_CHECK_EQ(stats.callbacks, std::uint64_t{3});
    KEEL_CHECK_EQ(stats.framesProcessed, std::uint64_t{384});
    KEEL_CHECK_EQ(stats.overruns, std::uint64_t{0});
    KEEL_CHECK_FALSE(stats.realtimePriority);
    KEEL_CHECK(stats.worstNanos > 0);

    stream.value()->stop(nrt);
    KEEL_CHECK_FALSE(stream.value()->running());
    KEEL_CHECK_EQ(client.stopped, 1);
    stream.value()->stop(nrt); // idempotent
    KEEL_CHECK_EQ(client.stopped, 1);
    KEEL_CHECK_FALSE(stream.value()->failed());
}

KEEL_TEST(null_stream_carries_a_silent_input_when_asked) {
    const base::NonRealtime nrt;
    NullBackendOptions options;
    options.paced = false;
    NullAudioBackend backend(options);
    RecordingClient client;
    StreamConfig config;
    config.inputDevice = NullAudioBackend::kInputId;
    config.inputChannels = 1;
    config.outputChannels = 4;
    config.bufferFrames = 64;
    config.sampleRate = 44100.0;
    auto stream = backend.open(nrt, config, client);
    KEEL_REQUIRE(stream.ok());
    KEEL_CHECK_EQ(stream.value()->info().inputChannels, 1u);
    KEEL_CHECK_EQ(stream.value()->info().outputChannels, 4u);
    KEEL_CHECK_EQ(stream.value()->info().bufferFrames, 64u);
    KEEL_CHECK_EQ(stream.value()->info().inputDevice, std::string("Null input"));
    KEEL_REQUIRE(stream.value()->start(nrt).ok());
    backend.pump(nrt, 1);
    KEEL_CHECK_EQ(client.lastInputChannels, 1u);
    KEEL_CHECK_EQ(client.lastOutputChannels, 4u);
    KEEL_CHECK_EQ(client.lastFrames, 64u);
}

KEEL_TEST(null_stream_paced_runs_on_its_own_thread) {
    // The stream's thread keeps an absolute schedule on the monotonic clock and never runs ahead of
    // it, so the count is bounded by the time that really passed between start and stop. When this
    // thread wakes from a sleep, and when the stream's thread first runs, is up to the machine: under
    // a parallel build the fixed "10 to 40 callbacks in a 150 ms sleep" failed at both ends. So the
    // test waits for progress with a deadline, bounds the count by what it measured, and prints it.
    const base::NonRealtime nrt;
    NullBackendOptions options;
    options.paced = true;
    options.bufferFrames = 240; // 5 ms at 48 kHz
    constexpr std::uint64_t kPeriod = 5'000'000ull;
    constexpr std::uint64_t kCount = 30;                   // 150 ms of periods
    constexpr std::uint64_t kDeadline = 10'000'000'000ull; // only a stream that stopped delivering misses it
    NullAudioBackend backend(options);
    RecordingClient client;
    auto stream = backend.open(nrt, StreamConfig{}, client);
    KEEL_REQUIRE(stream.ok());
    const std::uint64_t begin = base::monotonicNanos();
    KEEL_REQUIRE(stream.value()->start(nrt).ok());
    const bool reached = waitForCallbacks(nrt, client, kCount, begin, kDeadline);
    stream.value()->stop(nrt);
    const std::uint64_t elapsed = base::monotonicNanos() - begin;
    const std::uint64_t callbacks = client.callbacks.load();
    const std::uint64_t allowed = elapsed / kPeriod + 1;
    const std::uint64_t span = callbacks > 0 ? client.lastNanos - client.firstNanos : 0;
    std::printf("  paced: %llu callbacks in %.1f ms from start to stop (the clock allows %llu); the first %.1f ms after start, "
                "the last %.1f ms after the first\n",
                static_cast<unsigned long long>(callbacks), static_cast<double>(elapsed) * 1.0e-6, static_cast<unsigned long long>(allowed),
                callbacks > 0 ? static_cast<double>(client.firstNanos - begin) * 1.0e-6 : 0.0, static_cast<double>(span) * 1.0e-6);
    KEEL_REQUIRE(reached);
    KEEL_CHECK(callbacks <= allowed);                  // never ahead of the clock
    KEEL_CHECK(span <= 3 * (callbacks - 1) * kPeriod); // while it ran, at least a third of the periods were delivered
    base::sleepMillis(nrt, 30);
    KEEL_CHECK_EQ(client.callbacks.load(), callbacks); // nothing after stop
    KEEL_CHECK_EQ(stream.value()->stats().callbacks, callbacks);
    KEEL_CHECK_EQ(client.started, 1);
    KEEL_CHECK_EQ(client.stopped, 1);
    // Restart works and counts continue.
    KEEL_REQUIRE(stream.value()->start(nrt).ok());
    KEEL_CHECK(waitForCallbacks(nrt, client, callbacks + 3, base::monotonicNanos(), kDeadline));
    stream.value()->stop(nrt);
    KEEL_CHECK(client.callbacks.load() > callbacks);
    KEEL_CHECK_EQ(client.started, 2);
}

KEEL_TEST(null_backend_rejects_unknown_devices_and_exclusive_mode) {
    const base::NonRealtime nrt;
    NullAudioBackend backend;
    RecordingClient client;
    StreamConfig config;
    config.outputDevice = "null:nope";
    auto a = backend.open(nrt, config, client);
    KEEL_CHECK(!a.ok() && a.error().is(base::BaseError::NotFound));
    config.outputDevice = "";
    config.inputDevice = "null:mic";
    auto b = backend.open(nrt, config, client);
    KEEL_CHECK(!b.ok() && b.error().is(base::BaseError::NotFound));
    config.inputDevice = "";
    config.mode = ShareMode::Exclusive;
    auto c = backend.open(nrt, config, client);
    KEEL_CHECK(!c.ok() && c.error().is(base::BaseError::Unsupported));
}

KEEL_TEST(manager_routes_by_backend_prefix_and_resolves_names) {
    const base::NonRealtime nrt;
    DeviceManager manager;
    NullBackendOptions options;
    options.paced = false;
    manager.addAudioBackend(std::make_unique<NullAudioBackend>(options));
    manager.addMidiBackend(std::make_unique<NullMidiBackend>());
    KEEL_CHECK(manager.audioBackend("null") != nullptr);
    KEEL_CHECK(manager.audioBackend("wasapi") == nullptr);
    KEEL_CHECK(manager.midiBackend("null") != nullptr);

    auto outputs = manager.audioDevices(nrt, Direction::Output);
    KEEL_REQUIRE(outputs.ok());
    KEEL_REQUIRE_EQ(outputs.value().size(), std::size_t{1});
    KEEL_CHECK(manager.findAudio(outputs.value(), "null:output") == &outputs.value()[0]);
    KEEL_CHECK(manager.findAudio(outputs.value(), "NULL OUT") == &outputs.value()[0]);
    KEEL_CHECK(manager.findAudio(outputs.value(), "put") == &outputs.value()[0]);
    KEEL_CHECK(manager.findAudio(outputs.value(), "nothing like it") == nullptr);
    KEEL_CHECK(manager.findAudio(outputs.value(), "") == nullptr);

    auto midi = manager.midiDevices(nrt, Direction::Input);
    KEEL_REQUIRE(midi.ok());
    KEEL_CHECK(midi.value().empty());
    KEEL_CHECK(manager.findMidi(midi.value(), "x") == nullptr);

    RecordingClient client;
    StreamConfig config;
    config.outputDevice = "bogus:thing";
    auto wrong = manager.open(nrt, config, client);
    KEEL_CHECK(!wrong.ok() && wrong.error().is(base::BaseError::NotFound));
    config.outputDevice = "";
    auto first = manager.open(nrt, config, client); // unqualified: the first backend
    KEEL_REQUIRE(first.ok());
    KEEL_CHECK_EQ(first.value()->info().backend, std::string("null"));
    config.outputDevice = "null:output";
    auto routed = manager.open(nrt, config, client);
    KEEL_REQUIRE(routed.ok());
    KEEL_CHECK_FALSE(manager.takeDevicesChanged());

    class Sink final : public MidiInputClient {
    public:
        void midiReceived(const MidiMessage&) noexcept override {}
    } sink;
    auto noMidi = manager.openMidiInput(nrt, "null:in", sink);
    KEEL_CHECK(!noMidi.ok() && noMidi.error().is(base::BaseError::NotFound));
    auto noBackend = manager.openMidiInput(nrt, "nowhere:in", sink);
    KEEL_CHECK(!noBackend.ok() && noBackend.error().is(base::BaseError::NotFound));
    auto noOut = manager.openMidiOutput(nrt, "null:out");
    KEEL_CHECK(!noOut.ok());
}

KEEL_TEST(manager_create_registers_the_null_backends) {
    const base::NonRealtime nrt;
    std::unique_ptr<DeviceManager> manager = DeviceManager::create(nrt);
    KEEL_REQUIRE(manager != nullptr);
    KEEL_CHECK(manager->audioBackend("null") != nullptr);
    KEEL_CHECK(manager->midiBackend("null") != nullptr);
    auto outputs = manager->audioDevices(nrt, Direction::Output);
    KEEL_REQUIRE(outputs.ok());
    KEEL_CHECK(!outputs.value().empty()); // at least the null output
    KEEL_CHECK(manager->findAudio(outputs.value(), NullAudioBackend::kOutputId) != nullptr);
    // The null backend comes last so that a real platform backend is the unqualified default.
    KEEL_CHECK_EQ(manager->audioBackends().back()->name(), std::string_view("null"));
}

KEEL_TEST(midi_message_sizes_follow_the_status_byte) {
    KEEL_CHECK_EQ(midiMessageSize(0x90), std::uint8_t{3});
    KEEL_CHECK_EQ(midiMessageSize(0x80), std::uint8_t{3});
    KEEL_CHECK_EQ(midiMessageSize(0xB3), std::uint8_t{3});
    KEEL_CHECK_EQ(midiMessageSize(0xE0), std::uint8_t{3});
    KEEL_CHECK_EQ(midiMessageSize(0xC1), std::uint8_t{2});
    KEEL_CHECK_EQ(midiMessageSize(0xD0), std::uint8_t{2});
    KEEL_CHECK_EQ(midiMessageSize(0xF8), std::uint8_t{1});
    KEEL_CHECK_EQ(midiMessageSize(0xFE), std::uint8_t{1});
    KEEL_CHECK_EQ(midiMessageSize(0xF2), std::uint8_t{3});
    KEEL_CHECK_EQ(midiMessageSize(0xF1), std::uint8_t{2});
    KEEL_CHECK_EQ(midiMessageSize(0xF0), std::uint8_t{0});
    KEEL_CHECK_EQ(midiMessageSize(0xF7), std::uint8_t{0});
    KEEL_CHECK_EQ(midiMessageSize(0x40), std::uint8_t{0});
}

KEEL_TEST(stats_accumulator_tracks_worst_last_and_overruns) {
    detail::StatsAccumulator stats;
    stats.record(1000, 5000, 64);
    stats.record(7000, 5000, 64);
    stats.record(3000, 5000, 64);
    stats.addInputDrops(12);
    stats.setRealtimePriority(true);
    const StreamStats s = stats.snapshot();
    KEEL_CHECK_EQ(s.callbacks, std::uint64_t{3});
    KEEL_CHECK_EQ(s.framesProcessed, std::uint64_t{192});
    KEEL_CHECK_EQ(s.worstNanos, std::uint64_t{7000});
    KEEL_CHECK_EQ(s.lastNanos, std::uint64_t{3000});
    KEEL_CHECK_EQ(s.overruns, std::uint64_t{1});
    KEEL_CHECK_EQ(s.inputDrops, std::uint64_t{12});
    KEEL_CHECK(s.realtimePriority);
    KEEL_CHECK_EQ(s.worstStartGapNanos, std::uint64_t{0}); // record() alone says nothing about starts
}

// The start gap is a second measure beside execution time, not derived from it: synthetic start
// times, no clock. The first start after construction or a reset has nothing to be a gap from.
KEEL_TEST(stats_accumulator_keeps_the_worst_interval_between_callback_starts) {
    detail::StatsAccumulator stats;
    stats.recordStart(100);
    KEEL_CHECK_EQ(stats.snapshot().worstStartGapNanos, std::uint64_t{0});
    stats.recordStart(250);
    stats.recordStart(300);
    KEEL_CHECK_EQ(stats.snapshot().worstStartGapNanos, std::uint64_t{150});
    stats.record(1'000'000, 10, 64); // a slow callback moves the execution statistics only
    KEEL_CHECK_EQ(stats.snapshot().worstStartGapNanos, std::uint64_t{150});

    // A restart forgets the previous start: the time stopped is not a gap.
    stats.resetStart();
    stats.recordStart(1'000'000);
    KEEL_CHECK_EQ(stats.snapshot().worstStartGapNanos, std::uint64_t{150});
    stats.recordStart(1'000'100);
    KEEL_CHECK_EQ(stats.snapshot().worstStartGapNanos, std::uint64_t{150});

    detail::StatsAccumulator other;
    other.recordStart(1000);
    other.recordStart(5000);
    other.recordStart(6000);
    KEEL_CHECK_EQ(other.snapshot().worstStartGapNanos, std::uint64_t{4000});
}

// A capture packet the engine flags as discontinuous is counted only once the capture has
// delivered its first packet: the first packet's flag is start-up, not a glitch. The count is a
// count and nothing else - no other statistic moves with it.
KEEL_TEST(stats_accumulator_counts_capture_discontinuities_after_the_first_packet) {
    KEEL_CHECK_FALSE(detail::countsAsDiscontinuity(true, false)); // the first packet after start
    KEEL_CHECK(detail::countsAsDiscontinuity(true, true));
    KEEL_CHECK_FALSE(detail::countsAsDiscontinuity(false, true)); // e.g. a packet flagged only SILENT
    KEEL_CHECK_FALSE(detail::countsAsDiscontinuity(false, false));

    detail::StatsAccumulator stats;
    KEEL_CHECK_EQ(stats.snapshot().inputDiscontinuities, std::uint64_t{0});
    stats.addInputDiscontinuity();
    stats.addInputDiscontinuity();
    stats.addInputDrops(5);
    const StreamStats s = stats.snapshot();
    KEEL_CHECK_EQ(s.inputDiscontinuities, std::uint64_t{2});
    KEEL_CHECK_EQ(s.inputDrops, std::uint64_t{5});
    KEEL_CHECK_EQ(s.callbacks, std::uint64_t{0});
}

// On a real stream: callbacks of an unpaced null stream come only from pump(), so the interval
// between two pumps is bracketed by this test's own clock reads, and the gap can be bounded below by
// it with no assumption about how long a sleep lasts. The render itself is trivial, so a large gap
// beside a small worst execution time shows the two measures are separate.
KEEL_TEST(null_stream_reports_the_worst_start_gap_and_forgets_it_across_a_restart) {
    const base::NonRealtime nrt;
    NullBackendOptions options;
    options.paced = false;
    NullAudioBackend backend(options);
    RecordingClient client;
    StreamConfig config;
    config.outputDevice = NullAudioBackend::kOutputId;
    auto stream = backend.open(nrt, config, client);
    KEEL_REQUIRE(stream.ok());
    // Callbacks back to back, a stop of at least 300 ms, a start, callbacks back to back: the time
    // stopped must not become the worst gap, and the other statistics carry on across the restart.
    // The margin: two pumped callbacks run microseconds apart (0.002 to 0.005 ms measured), so only
    // a preemption of more than 300 ms between two of them inside pump() could fail this without
    // the fault it is for, which on a machine this loaded is why the stop is 300 ms and not 100.
    KEEL_REQUIRE(stream.value()->start(nrt).ok());
    backend.pump(nrt, 2);
    stream.value()->stop(nrt);
    const std::uint64_t stoppedAt = base::monotonicNanos();
    base::sleepMillis(nrt, 300);
    const std::uint64_t restartAt = base::monotonicNanos();
    KEEL_REQUIRE(stream.value()->start(nrt).ok());
    backend.pump(nrt, 2);
    const StreamStats restarted = stream.value()->stats();
    std::printf("  across a restart: worst start gap %.3f ms, stopped for %.3f ms\n",
                static_cast<double>(restarted.worstStartGapNanos) * 1.0e-6, static_cast<double>(restartAt - stoppedAt) * 1.0e-6);
    KEEL_CHECK_EQ(restarted.callbacks, std::uint64_t{4});
    KEEL_CHECK(restarted.worstStartGapNanos < restartAt - stoppedAt);

    // Now a gap while running, bracketed by this test's clock: it must be at least that long.
    const std::uint64_t afterPump = base::monotonicNanos();
    base::sleepMillis(nrt, 50);
    const std::uint64_t beforePump = base::monotonicNanos();
    backend.pump(nrt, 1);
    const StreamStats running = stream.value()->stats();
    std::printf("  start gap %.3f ms across a measured %.3f ms between pumps; worst execution %.4f ms\n",
                static_cast<double>(running.worstStartGapNanos) * 1.0e-6,
                static_cast<double>(beforePump - afterPump) * 1.0e-6, static_cast<double>(running.worstNanos) * 1.0e-6);
    KEEL_CHECK_EQ(running.callbacks, std::uint64_t{5});
    KEEL_CHECK(running.worstStartGapNanos >= beforePump - afterPump);
    stream.value()->stop(nrt);
}
