// Fuzz target: preset bytes (a JSON or binary envelope, or a bare state tree) decoded and loaded
// into a poly synth instance as a preset: the envelope, the parameter batch, the model's state
// migrations and the modulation matrix all read whatever the file says.
#include <keel/examples/poly_synth.hpp>
#include <keel/presets/library.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/host.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

namespace {

struct Rig {
    keel::base::NonRealtime nrt;
    keel::processor::HostLink link;
    keel::processor::testing::Host host;
    Rig() : host(nrt, keel::processor::Instance::create<keel::examples::PolySynth>(nrt, link), 512) {
        static_cast<void>(host.configure(48000.0, 256));
    }
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace keel;
    static Rig rig; // one instance for the whole run: creating one per input would dominate
    const std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(data), size);
    static_cast<void>(presets::decode(bytes));
    static_cast<void>(presets::loadBytes(rig.host.instance(), bytes));
    return 0;
}
