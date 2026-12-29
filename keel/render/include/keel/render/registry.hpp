#pragma once

#include <keel/base/roles.hpp>
#include <keel/processor/host_link.hpp>
#include <keel/processor/instance.hpp>

#include <map>
#include <memory>
#include <string>
#include <vector>

// Named model factories for scenarios and the command-line renderer. A scenario names a model
// ("keel.Gain") and hands it plain "controls" (numbers) that the factory interprets.
// Non-realtime; not thread-safe.

namespace keel::render {

/// Plain named values a scenario passes to a factory. Factories read what they understand.
using ControlMap = std::map<std::string, double>;

using InstanceFactory = std::unique_ptr<processor::Instance> (*)(const base::NonRealtime& nrt,
                                                                 processor::HostLink& host, const ControlMap& controls);

struct ModelInfo {
    std::string name;
    std::string description;
};

/// Value of `name`, or `fallback` when the key is missing or not finite, clamped to [low, high].
[[nodiscard]] double controlValue(const ControlMap& controls, const char* name, double fallback, double low, double high);
[[nodiscard]] double controlValue(const ControlMap& controls, const char* name, double fallback);

/// Registers a factory under a dotted name; later registrations replace earlier ones.
void registerModel(const std::string& name, const std::string& description, InstanceFactory factory);

/// nullptr when the name is unknown.
[[nodiscard]] std::unique_ptr<processor::Instance> createInstance(const std::string& name, const base::NonRealtime& nrt,
                                                                  processor::HostLink& host, const ControlMap& controls);

[[nodiscard]] std::vector<ModelInfo> registeredModels();

/// Registers the models shipped with the framework: keel.Gain, keel.Noise, keel.Echo. Idempotent.
void registerBuiltinModels();

} // namespace keel::render
