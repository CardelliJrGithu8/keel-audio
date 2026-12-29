// The Windows backends against the machine's real devices. Streams run silently for a few
// hundred milliseconds in shared mode; exclusive mode and MIDI ports are only opened when the
// environment asks (KEEL_TEST_EXCLUSIVE=1, KEEL_TEST_MIDI_IN=1), because they take the device
// away from other applications. A machine without an audio endpoint skips the stream tests.
// A refused open prints the backend's reason before the test asserts on it; an endpoint another
// client holds in exclusive mode refuses every other client as Busy (docs/TESTING.md).

#include <keel/base/platform.hpp>
#include <keel/base/thread.hpp>
#include <keel/devices/manager.hpp>
#include <keel/testing/test.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>

#if KEEL_OS_WINDOWS
#include <keel/devices/wasapi.hpp>
#include <keel/devices/winmm_midi.hpp>
#endif

using namespace keel;
using namespace keel::devices;

#if KEEL_OS_WINDOWS

namespace {

class SilentClient final : public StreamClient {
public:
    void render(StreamBlock& block) noexcept override {
        ++callbacks;
        totalFrames += block.frames;
        if (block.frames > maxFrames) {
            maxFrames = block.frames;
        }
        inputChannels = block.input.numChannels();
        hadToken = block.rt != nullptr && block.rt->registered();
        if (!block.input.empty()) {
            for (std::uint32_t f = 0; f < block.frames; ++f) {
                if (block.input.at(0, f) != 0.0f) {
                    inputHadSignal = true;
                }
            }
        }
    }
    std::atomic<std::uint64_t> callbacks{0};
    std::atomic<std::uint64_t> totalFrames{0};
    std::uint32_t maxFrames = 0;
    std::uint32_t inputChannels = 0;
    bool hadToken = false;
    bool inputHadSignal = false;
};

bool envSet(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr && value[0] == '1';
}

/// Waits up to `timeoutMs` for the stream's first callback and returns how long that took in
/// milliseconds, or -1 when none arrived.
///
/// These tests used to start a stream, sleep a fixed 250 or 300 ms and then assert that callbacks
/// had happened. That is not a measurement of anything the device promises: how long an endpoint
/// takes to deliver its first callback is its own business, and the converting case - the only one
/// that builds a rate converter before it can deliver anything - has the least room. On 2026-09-20,
/// with five sessions live on this machine and two four-leg runs inside it, the converting stream
/// missed a 250 ms window and turned a product's whole gate red on that alone (A Moment In Time
/// reported it; its two neighbours got 21 and 23 callbacks on the same endpoint in the same run).
/// Waiting for the event instead is faster in the ordinary case and does not fail because the
/// machine was busy, and the number it returns is printed: "0 callbacks" could not tell a slow
/// start from a stream that never ran, which is the thing that cost the reporting session its time.
[[nodiscard]] int waitForFirstCallback(const base::NonRealtime& nrt, const SilentClient& client, int timeoutMs) {
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        if (client.callbacks.load() > 0) {
            return static_cast<int>(waited);
        }
        if (waited >= timeoutMs) {
            return -1;
        }
        base::sleepMillis(nrt, 5);
    }
}

/// How long a stream test waits for its first callback before it calls the stream dead. Generous on
/// purpose: it costs nothing when the device is prompt, because the wait ends at the callback.
constexpr int kFirstCallbackTimeoutMs = 2000;

void printFirstCallback(const char* label, int millis) {
    if (millis >= 0) {
        std::printf("  %s: first callback after %d ms\n", label, millis);
    } else {
        std::printf("  %s: NO callback within %d ms of start\n", label, kFirstCallbackTimeoutMs);
    }
}

void printStats(const char* label, const AudioStream& stream) {
    const StreamStats s = stream.stats();
    const StreamInfo& i = stream.info();
    std::printf("  %s: %s, %.0f Hz, %u frames, %u out / %u in, latency %u/%u, %llu callbacks, %llu frames, %llu overruns, worst %.3f ms, "
                "worst start gap %.3f ms, input drops %llu, capture discontinuities %llu, realtime priority %s\n",
                label, i.outputDevice.c_str(), i.sampleRate, i.bufferFrames, i.outputChannels, i.inputChannels, i.outputLatency, i.inputLatency,
                static_cast<unsigned long long>(s.callbacks), static_cast<unsigned long long>(s.framesProcessed),
                static_cast<unsigned long long>(s.overruns), static_cast<double>(s.worstNanos) * 1.0e-6,
                static_cast<double>(s.worstStartGapNanos) * 1.0e-6, static_cast<unsigned long long>(s.inputDrops),
                static_cast<unsigned long long>(s.inputDiscontinuities), s.realtimePriority ? "yes" : "no");
    // Printed, never asserted: a machine running several gates at once can overrun its capture
    // legitimately, and a zero requirement would turn every product's gate red on a busy run.
    if (stream.failed()) {
        std::printf("  %s: the stream failed while it ran (its device went away, or another client took it in exclusive mode)\n", label);
    }
}

/// Prints why an open was refused, so that a failing check on it is not the only line; true when it
/// was not refused. The caller asserts the result, because the harness's checks need the test's context.
template <class T>
bool opened(const base::Result<T>& result, const char* what) {
    if (!result.ok()) {
        std::printf("  %s not opened: %s%s\n", what, result.error().message, result.error().is(base::BaseError::Busy) ? " [busy]" : "");
    }
    return result.ok();
}

} // namespace

KEEL_TEST(wasapi_enumerates_endpoints) {
    const base::NonRealtime nrt;
    std::unique_ptr<AudioBackend> backend = createWasapiBackend(nrt);
    if (backend == nullptr) {
        KEEL_SKIP("the MMDevice API is unavailable in this session");
    }
    KEEL_CHECK_EQ(backend->name(), std::string_view("wasapi"));
    for (Direction direction : {Direction::Output, Direction::Input}) {
        auto devices = backend->enumerate(nrt, direction);
        KEEL_REQUIRE(devices.ok());
        int defaults = 0;
        for (const DeviceInfo& d : devices.value()) {
            KEEL_CHECK_EQ(backendOf(d.id), std::string_view("wasapi"));
            KEEL_CHECK(!d.name.empty());
            KEEL_CHECK_EQ(d.backend, std::string("wasapi"));
            KEEL_CHECK(d.direction == direction);
            KEEL_CHECK(d.channels > 0);
            KEEL_CHECK(d.defaultSampleRate > 0.0);
            KEEL_CHECK(d.defaultBufferFrames > 0);
            defaults += d.isDefault ? 1 : 0;
            std::printf("  %s: %s (%u ch, %.0f Hz, period %u / min %u)%s%s\n", direction == Direction::Output ? "out" : "in", d.name.c_str(),
                        d.channels, d.defaultSampleRate, d.defaultBufferFrames, d.minimumBufferFrames, d.isDefault ? " [default]" : "",
                        d.supportsExclusive ? " [exclusive]" : "");
        }
        KEEL_CHECK(defaults <= 1);
        KEEL_CHECK(devices.value().empty() || defaults == 1);
    }
    KEEL_CHECK_FALSE(backend->takeDevicesChanged());
}

KEEL_TEST(wasapi_shared_stream_runs_silently) {
    const base::NonRealtime nrt;
    std::unique_ptr<AudioBackend> backend = createWasapiBackend(nrt);
    if (backend == nullptr) {
        KEEL_SKIP("the MMDevice API is unavailable in this session");
    }
    auto outputs = backend->enumerate(nrt, Direction::Output);
    if (!outputs.ok() || outputs.value().empty()) {
        KEEL_SKIP("no audio output endpoint on this machine");
    }
    SilentClient client;
    StreamConfig config; // everything default: the default output, its mix rate, the engine's period
    auto stream = backend->open(nrt, config, client);
    KEEL_REQUIRE(opened(stream, "the shared stream"));
    const StreamInfo& info = stream.value()->info();
    KEEL_CHECK(info.sampleRate > 0.0);
    KEEL_CHECK(info.bufferFrames > 0);
    KEEL_CHECK(info.outputChannels > 0);
    KEEL_CHECK_EQ(info.inputChannels, 0u);
    KEEL_CHECK(info.mode == ShareMode::Shared);
    KEEL_REQUIRE(stream.value()->start(nrt).ok());
    KEEL_CHECK(stream.value()->running());
    // The measuring window runs from the first callback, not from start(): how long the endpoint
    // takes to get going is not what this test is about, and counting it in made the frame count
    // depend on how busy the machine was.
    const int firstCallback = waitForFirstCallback(nrt, client, kFirstCallbackTimeoutMs);
    const std::uint64_t framesAtFirst = client.totalFrames.load();
    base::sleepMillis(nrt, 300);
    stream.value()->stop(nrt);
    printStats("shared", *stream.value());
    printFirstCallback("shared", firstCallback);
    KEEL_CHECK(firstCallback >= 0);
    KEEL_CHECK(client.callbacks.load() > 0);
    KEEL_CHECK(client.totalFrames.load() > 0);
    KEEL_CHECK(client.maxFrames <= info.bufferFrames);
    KEEL_CHECK(client.hadToken);
    KEEL_CHECK_FALSE(stream.value()->failed());
    const double expectedFrames = 0.3 * info.sampleRate;
    const auto framesInWindow = static_cast<double>(client.totalFrames.load() - framesAtFirst);
    KEEL_CHECK(framesInWindow > 0.5 * expectedFrames);
    KEEL_CHECK(framesInWindow < 2.0 * expectedFrames + 4.0 * info.bufferFrames);
    KEEL_CHECK_EQ(stream.value()->stats().callbacks, client.callbacks.load());
}

KEEL_TEST(wasapi_the_wait_for_a_first_callback_gives_up) {
    // The wait is what four stream tests now assert on, so it has to be able to fail: a client that
    // never sees a callback times out and says so rather than reporting a time that never happened.
    const base::NonRealtime nrt;
    const SilentClient idle;
    KEEL_CHECK_EQ(waitForFirstCallback(nrt, idle, 20), -1);
}

KEEL_TEST(wasapi_shared_stream_converts_rate_and_size) {
    const base::NonRealtime nrt;
    std::unique_ptr<AudioBackend> backend = createWasapiBackend(nrt);
    if (backend == nullptr) {
        KEEL_SKIP("the MMDevice API is unavailable in this session");
    }
    auto outputs = backend->enumerate(nrt, Direction::Output);
    if (!outputs.ok() || outputs.value().empty()) {
        KEEL_SKIP("no audio output endpoint on this machine");
    }
    const DeviceInfo* def = nullptr;
    for (const DeviceInfo& d : outputs.value()) {
        if (d.isDefault) {
            def = &d;
        }
    }
    KEEL_REQUIRE(def != nullptr);
    SilentClient client;
    StreamConfig config;
    config.outputDevice = def->id;
    config.sampleRate = def->defaultSampleRate > 46000.0 ? 44100.0 : 48000.0; // not the mix rate: the conversion path
    config.bufferFrames = 1024;
    config.outputChannels = 1;
    auto stream = backend->open(nrt, config, client);
    KEEL_REQUIRE(opened(stream, "the converted stream"));
    KEEL_CHECK_NEAR(stream.value()->info().sampleRate, config.sampleRate, 1e-9);
    KEEL_CHECK_EQ(stream.value()->info().outputChannels, 1u);
    KEEL_CHECK(stream.value()->info().bufferFrames <= 1024);
    KEEL_REQUIRE(stream.value()->start(nrt).ok());
    // This is the case that fell over: a non-native rate and size, so a converter is built and
    // started before anything can arrive.
    const int firstCallback = waitForFirstCallback(nrt, client, kFirstCallbackTimeoutMs);
    base::sleepMillis(nrt, 100); // a few more, so maxFrames is not one buffer's luck
    stream.value()->stop(nrt);
    printStats("converted", *stream.value());
    printFirstCallback("converted", firstCallback);
    KEEL_CHECK(firstCallback >= 0);
    KEEL_CHECK(client.callbacks.load() > 0);
    KEEL_CHECK(client.maxFrames <= stream.value()->info().bufferFrames);
    KEEL_CHECK_FALSE(stream.value()->failed());
}

KEEL_TEST(wasapi_shared_stream_with_capture) {
    const base::NonRealtime nrt;
    std::unique_ptr<AudioBackend> backend = createWasapiBackend(nrt);
    if (backend == nullptr) {
        KEEL_SKIP("the MMDevice API is unavailable in this session");
    }
    auto outputs = backend->enumerate(nrt, Direction::Output);
    auto inputs = backend->enumerate(nrt, Direction::Input);
    if (!outputs.ok() || outputs.value().empty() || !inputs.ok() || inputs.value().empty()) {
        KEEL_SKIP("no audio output and input endpoint pair on this machine");
    }
    SilentClient client;
    StreamConfig config;
    config.inputDevice = inputs.value().front().id;
    for (const DeviceInfo& d : inputs.value()) {
        if (d.isDefault) {
            config.inputDevice = d.id;
        }
    }
    config.inputChannels = 1;
    auto stream = backend->open(nrt, config, client);
    if (!opened(stream, "the stream with capture")) {
        // Either endpoint can refuse (the output opens first); the line above names which and why.
        KEEL_SKIP("the stream with capture was refused");
    }
    KEEL_CHECK_EQ(stream.value()->info().inputChannels, 1u);
    KEEL_CHECK(!stream.value()->info().inputDevice.empty());
    KEEL_REQUIRE(stream.value()->start(nrt).ok());
    const int firstCallback = waitForFirstCallback(nrt, client, kFirstCallbackTimeoutMs);
    base::sleepMillis(nrt, 300);
    stream.value()->stop(nrt);
    printStats("capture", *stream.value());
    printFirstCallback("capture", firstCallback);
    KEEL_CHECK(firstCallback >= 0);
    KEEL_CHECK(client.callbacks.load() > 0);
    KEEL_CHECK_EQ(client.inputChannels, 1u);
    KEEL_CHECK_FALSE(stream.value()->failed());
    std::printf("  input carried signal: %s\n", client.inputHadSignal ? "yes" : "no (silent room or muted microphone)");
}

KEEL_TEST(wasapi_exclusive_stream_when_asked) {
    const base::NonRealtime nrt;
    if (!envSet("KEEL_TEST_EXCLUSIVE")) {
        KEEL_SKIP("set KEEL_TEST_EXCLUSIVE=1 to take the default output in exclusive mode");
    }
    std::unique_ptr<AudioBackend> backend = createWasapiBackend(nrt);
    if (backend == nullptr) {
        KEEL_SKIP("the MMDevice API is unavailable in this session");
    }
    SilentClient client;
    StreamConfig config;
    config.mode = ShareMode::Exclusive;
    auto stream = backend->open(nrt, config, client);
    if (!opened(stream, "the exclusive stream")) {
        if (stream.error().is(base::BaseError::Busy)) {
            KEEL_SKIP("another client is using the default output");
        }
        KEEL_SKIP("the default output refused exclusive mode");
    }
    KEEL_CHECK(stream.value()->info().mode == ShareMode::Exclusive);
    KEEL_REQUIRE(stream.value()->start(nrt).ok());
    // While the stream holds the endpoint every other client is refused as busy, this process's included.
    SilentClient other;
    auto shared = backend->open(nrt, StreamConfig{}, other);
    KEEL_CHECK(!opened(shared, "a shared stream beside it") && shared.error().is(base::BaseError::Busy));
    auto second = backend->open(nrt, config, other);
    KEEL_CHECK(!opened(second, "a second exclusive stream") && second.error().is(base::BaseError::Busy));
    const int firstCallback = waitForFirstCallback(nrt, client, kFirstCallbackTimeoutMs);
    base::sleepMillis(nrt, 300);
    stream.value()->stop(nrt);
    printStats("exclusive", *stream.value());
    printFirstCallback("exclusive", firstCallback);
    KEEL_CHECK(firstCallback >= 0);
    KEEL_CHECK(client.callbacks.load() > 0);
    KEEL_CHECK_FALSE(stream.value()->failed());
}

KEEL_TEST(winmm_enumerates_midi_ports) {
    const base::NonRealtime nrt;
    std::unique_ptr<MidiBackend> backend = createWinmmMidiBackend(nrt);
    KEEL_REQUIRE(backend != nullptr);
    KEEL_CHECK_EQ(backend->name(), std::string_view("winmm"));
    for (Direction direction : {Direction::Input, Direction::Output}) {
        auto ports = backend->enumerate(nrt, direction);
        KEEL_REQUIRE(ports.ok());
        for (const MidiDeviceInfo& d : ports.value()) {
            KEEL_CHECK_EQ(backendOf(d.id), std::string_view("winmm"));
            KEEL_CHECK(!d.name.empty());
            std::printf("  midi %s: %s (%s)\n", direction == Direction::Input ? "in" : "out", d.name.c_str(), d.id.c_str());
        }
    }
    class Sink final : public MidiInputClient {
    public:
        void midiReceived(const MidiMessage&) noexcept override {}
    } sink;
    auto bad = backend->openInput(nrt, "nonsense", sink);
    KEEL_CHECK(!bad.ok() && bad.error().is(base::BaseError::InvalidArgument));
    auto missing = backend->openInput(nrt, "winmm:in:99:No Such Port", sink);
    KEEL_CHECK(!missing.ok() && missing.error().is(base::BaseError::NotFound));
    auto missingOut = backend->openOutput(nrt, "winmm:out:99:No Such Port");
    KEEL_CHECK(!missingOut.ok() && missingOut.error().is(base::BaseError::NotFound));

    if (envSet("KEEL_TEST_MIDI_IN")) {
        auto inputs = backend->enumerate(nrt, Direction::Input);
        if (inputs.ok() && !inputs.value().empty()) {
            auto input = backend->openInput(nrt, inputs.value().front().id, sink);
            KEEL_REQUIRE(opened(input, "the MIDI input")); // another application holding the port refuses as busy
            KEEL_REQUIRE(input.value()->start(nrt).ok());
            KEEL_CHECK(input.value()->running());
            base::sleepMillis(nrt, 100);
            input.value()->stop(nrt);
            KEEL_CHECK_FALSE(input.value()->running());
        }
    }
}

#else

KEEL_TEST(wasapi_backend_is_windows_only) { KEEL_SKIP("WASAPI and WinMM exist on Windows only"); }

#endif
