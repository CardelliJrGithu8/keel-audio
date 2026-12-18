// Fuzz target: parameter text parsing (what a host or a session file hands to params::parse) for
// every parameter kind the poly synth declares.
#include <keel/examples/poly_synth.hpp>
#include <keel/params/spec.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/instance.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace keel;
    static const base::NonRealtime nrt;
    static processor::HostLink link;
    static const std::unique_ptr<processor::Instance> instance =
        processor::Instance::create<examples::PolySynth>(nrt, link);
    if (size > 256) {
        size = 256;
    }
    const std::string text(reinterpret_cast<const char*>(data), size);
    const params::Table& table = instance->parameters();
    for (std::uint32_t i = 0; i < table.size(); ++i) {
        float plain = 0.0f;
        static_cast<void>(params::parse(table.at(i), text.c_str(), plain));
    }
    return 0;
}
