#include <keel/render/registry.hpp>

#include <keel/processor/testing/gain_model.hpp>
#include <keel/render/examples/echo_model.hpp>
#include <keel/render/examples/noise_model.hpp>

#include <cmath>

namespace keel::render {
namespace {

struct Entry {
    std::string description;
    InstanceFactory factory = nullptr;
};

std::map<std::string, Entry>& table() {
    static std::map<std::string, Entry> entries;
    return entries;
}

std::unique_ptr<processor::Instance> makeGain(const base::NonRealtime& nrt, processor::HostLink& host,
                                              const ControlMap& controls) {
    const auto latency = static_cast<base::Frames>(controlValue(controls, "latency", 0.0, 0.0, 1.0e6));
    return processor::Instance::create<processor::testing::GainModel>(nrt, host, latency);
}

std::unique_ptr<processor::Instance> makeNoise(const base::NonRealtime& nrt, processor::HostLink& host,
                                               const ControlMap& controls) {
    return processor::Instance::create<examples::NoiseModel>(nrt, host, controls);
}

std::unique_ptr<processor::Instance> makeEcho(const base::NonRealtime& nrt, processor::HostLink& host,
                                              const ControlMap& controls) {
    return processor::Instance::create<examples::EchoModel>(nrt, host, controls);
}

} // namespace

double controlValue(const ControlMap& controls, const char* name, double fallback) {
    const auto it = controls.find(name);
    if (it == controls.end() || !std::isfinite(it->second)) {
        return fallback;
    }
    return it->second;
}

double controlValue(const ControlMap& controls, const char* name, double fallback, double low, double high) {
    const double value = controlValue(controls, name, fallback);
    return value < low ? low : (value > high ? high : value);
}

void registerModel(const std::string& name, const std::string& description, InstanceFactory factory) {
    table()[name] = Entry{description, factory};
}

std::unique_ptr<processor::Instance> createInstance(const std::string& name, const base::NonRealtime& nrt,
                                                    processor::HostLink& host, const ControlMap& controls) {
    const auto it = table().find(name);
    if (it == table().end() || it->second.factory == nullptr) {
        return nullptr;
    }
    return it->second.factory(nrt, host, controls);
}

std::vector<ModelInfo> registeredModels() {
    std::vector<ModelInfo> result;
    for (const auto& [name, entry] : table()) {
        result.push_back(ModelInfo{name, entry.description});
    }
    return result;
}

void registerBuiltinModels() {
    if (table().count("keel.Gain") == 0) {
        registerModel("keel.Gain", "Linear gain with an optional reporting latency; validates the host itself", &makeGain);
    }
    if (table().count("keel.Noise") == 0) {
        registerModel("keel.Noise", "White noise hashed from the frame position (controls: level, seed)", &makeNoise);
    }
    if (table().count("keel.Echo") == 0) {
        registerModel("keel.Echo", "Feedback echo (controls: delaySeconds, feedback, mix)", &makeEcho);
    }
}

} // namespace keel::render
