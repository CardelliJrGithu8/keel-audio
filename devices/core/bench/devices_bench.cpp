// Device layer overhead: what a stream adds around the client's render (zeroing the output,
// the realtime scope, statistics) and the cost of the manager's name resolution.

#include <keel/bench/bench.hpp>
#include <keel/devices/manager.hpp>
#include <keel/devices/null_backend.hpp>

#include <memory>

using namespace keel;
using namespace keel::devices;

namespace {

class NothingClient final : public StreamClient {
public:
    void render(StreamBlock& block) noexcept override { bench::doNotOptimize(block.frames); }
};

} // namespace

KEEL_BENCH(devices_null_stream_callback_2x512) {
    const base::NonRealtime nrt;
    NullBackendOptions options;
    options.paced = false;
    options.bufferFrames = 512;
    NullAudioBackend backend(options);
    NothingClient client;
    auto stream = backend.open(nrt, StreamConfig{}, client);
    if (!stream.ok() || !stream.value()->start(nrt).ok()) {
        return;
    }
    state.setFrames(512).setSampleRate(48000.0);
    state.measure([&]() noexcept { backend.pump(nrt, 1); });
    stream.value()->stop(nrt);
}

KEEL_BENCH(devices_manager_find_by_name) {
    const base::NonRealtime nrt;
    DeviceManager manager;
    manager.addAudioBackend(std::make_unique<NullAudioBackend>());
    auto devices = manager.audioDevices(nrt, Direction::Output);
    if (!devices.ok()) {
        return;
    }
    state.setItems(1);
    state.measure([&]() noexcept {
        const DeviceInfo* found = manager.findAudio(devices.value(), "OUTPUT");
        bench::doNotOptimize(found);
    });
}
