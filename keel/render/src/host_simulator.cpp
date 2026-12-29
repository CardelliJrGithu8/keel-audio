#include <keel/render/host_simulator.hpp>
#include <keel/state/binary_codec.hpp>
#include <keel/state/tree.hpp>

#include <cmath>

namespace keel::render {
namespace {

void fail(SimulationReport& report, std::string message) {
    report.failures.push_back(std::move(message));
}

void check(SimulationReport& report, bool condition, const char* message) {
    ++report.checks;
    if (!condition) {
        fail(report, message);
    }
}

bool outputIsFinite(processor::testing::Host& host, base::Frames frames) {
    for (std::uint32_t bus = 0; bus < host.instance().spec().busCount(processor::BusDirection::Output);
         ++bus) {
        audio::View<float> out = host.output(bus);
        for (std::uint32_t c = 0; c < out.numChannels(); ++c) {
            for (base::Frames f = 0; f < frames; ++f) {
                if (!std::isfinite(out.at(c, f))) {
                    return false;
                }
            }
        }
    }
    return true;
}

} // namespace

void simulateLayoutNegotiation(processor::testing::Host& host, double sampleRate, base::Frames maxFrames,
                               SimulationReport& report) {
    const processor::Spec& spec = host.instance().spec();
    std::vector<audio::ChannelLayout> proposal(spec.buses.size());
    std::vector<audio::ChannelLayout> counter(spec.buses.size());
    for (std::size_t i = 0; i < spec.buses.size(); ++i) {
        proposal[i] = spec.buses[i].defaultLayout();
    }
    check(report, processor::negotiate(spec, proposal, counter) == processor::Negotiation::Accepted,
          "the default layouts must negotiate as accepted");
    if (!spec.buses.empty()) {
        for (const audio::ChannelLayout& layout : spec.buses[0].supportedLayouts) {
            check(report, host.configure(sampleRate, maxFrames, layout).ok(),
                  "a supported layout must configure");
        }
        for (std::size_t i = 0; i < spec.buses.size(); ++i) {
            proposal[i] = audio::ChannelLayout::discrete(61);
        }
        const processor::Negotiation result = processor::negotiate(spec, proposal, counter);
        check(report, result != processor::Negotiation::Rejected,
              "a same-count unsupported proposal must be countered, not rejected");
        for (std::size_t i = 0; i < spec.buses.size(); ++i) {
            check(report, spec.buses[i].supports(counter[i]), "every countered layout must be supported");
        }
    }
    check(report, host.configure(sampleRate, maxFrames).ok(),
          "reconfiguring with the default layout must succeed");
}

void simulateStateRoundTrips(processor::testing::Host& host, SimulationReport& report) {
    processor::Instance& instance = host.instance();
    const std::uint32_t count = instance.parameters().size();
    for (const processor::StateContext context :
         {processor::StateContext::Preset, processor::StateContext::Duplicate,
          processor::StateContext::Project, processor::StateContext::Undo}) {
        std::vector<float> values(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            const params::Spec& spec = instance.parameters().at(i);
            const float target = spec.mapping.toPlain(0.25f + 0.5f * static_cast<float>(i % 2));
            instance.values().set(i, target);
            values[i] = instance.values().get(i);
        }
        state::Tree tree;
        instance.save(tree, context);
        instance.values().resetToDefaults();
        // A preset is a sound: the bypass and a product's NotInPresets parameters are neither in it
        // nor changed by it (docs/PRESETS.md), so for a preset those must stay where the reset left
        // them, and everything else must come back. Before 2026-09-23 this asked every parameter
        // back in every context, and a preset's bypass came back only because presets carried it.
        const std::uint32_t sessionOnly = params::NotInPresets | params::BypassParameter;
        std::vector<float> beforeLoad(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            beforeLoad[i] = instance.values().get(i);
        }
        const base::Status loaded = instance.load(tree, context);
        check(report, loaded.ok(), "loading saved state must succeed");
        for (std::uint32_t i = 0; i < count; ++i) {
            const bool kept = context == processor::StateContext::Preset &&
                              (instance.parameters().at(i).flags & sessionOnly) != 0;
            if (kept) {
                check(report, instance.values().get(i) == beforeLoad[i],
                      "a preset must leave the bypass and NotInPresets parameters where they are");
            } else {
                check(report, instance.values().get(i) == values[i],
                      "every parameter must come back from a state round trip");
            }
        }
        check(report, host.process(host.maxFrames(), 0) != processor::ProcessStatus::Error,
              "the instance must process after a state load");
    }
    instance.values().resetToDefaults();
}

void simulateFlushWhileInactive(processor::testing::Host& host, SimulationReport& report) {
    processor::Instance& instance = host.instance();
    const std::uint32_t count = instance.parameters().size();
    if (count == 0) {
        return;
    }
    instance.deactivate();
    check(report, !instance.isActive(), "deactivate must leave the instance inactive");
    const params::Spec& spec = instance.parameters().at(0);
    const float target = spec.mapping.toPlain(0.75f);
    host.pushAutomation(0, 0, target);
    instance.flush(host.eventsIn(), host.eventsOut());
    check(report, instance.values().get(0) == target,
          "a parameter point delivered through flush must apply while inactive");
    check(report, instance.activate().ok(), "reactivation after flush must succeed");
    instance.flush(host.eventsIn(), host.eventsOut());
    check(report, host.process(host.maxFrames(), 0) != processor::ProcessStatus::Error,
          "processing after flush must work");
    instance.values().resetToDefaults();
}

void simulateResetStorm(processor::testing::Host& host, int rounds, SimulationReport& report) {
    processor::Instance& instance = host.instance();
    base::SamplePosition position = 0;
    for (int round = 0; round < rounds; ++round) {
        instance.reset();
        instance.reset();
        for (int b = 0; b < 3; ++b) {
            const processor::ProcessStatus status = host.process(host.maxFrames(), position);
            position += host.maxFrames();
            check(report, status != processor::ProcessStatus::Error,
                  "processing after a reset must not fail");
            check(report, outputIsFinite(host, host.maxFrames()), "output after a reset must be finite");
        }
    }
    check(report, instance.isActive(), "the instance must stay active through a reset storm");
}

void simulateRejectedStateLoads(processor::testing::Host& host, SimulationReport& report) {
    auto& instance = host.instance();
    for (const auto context : {processor::StateContext::Preset, processor::StateContext::Duplicate,
                               processor::StateContext::Project, processor::StateContext::Undo}) {
        state::Tree before;
        instance.save(before, context);
        const auto original = state::binary::encode(before);
        for (int variant = 0; variant < 3; ++variant) {
            state::Tree incoming = before;
            for (const auto& parameter : instance.parameters().descriptors()) {
                const auto index = instance.parameters().indexOf(parameter.id).value();
                incoming.child("parameters")
                    .set(parameter.id.view(), instance.values().get(index) == parameter.mapping.min
                                                  ? parameter.mapping.max
                                                  : parameter.mapping.min);
            }
            if (variant == 0) {
                incoming.set("formatVersion", std::int64_t{0x7FFFFFFF});
            } else {
                incoming.child(instance.spec().stateSchema.moduleId)
                    .set("version", static_cast<std::int64_t>(instance.spec().stateSchema.version) + 1);
            }
            auto bytes = state::binary::encode(incoming);
            if (variant == 2) {
                bytes.resize(3); // truncated header, before any decoded state can be applied
            }
            check(report, !instance.loadBytes(bytes, context).ok(),
                  "unsupported or malformed state must be rejected");
            state::Tree after;
            instance.save(after, context);
            check(report, state::binary::encode(after) == original,
                  "rejected state must preserve the current serialized state");
        }
    }
}

void simulateLifecycleTransitions(processor::testing::Host& host, int rounds, SimulationReport& report) {
    constexpr double rates[] = {44100.0, 48000.0, 96000.0};
    constexpr base::Frames capacities[] = {64, 257, 512};
    for (int round = 0; round < rounds; ++round) {
        const auto capacity = capacities[round % 3];
        const bool configured = host.configure(rates[round % 3], capacity).ok();
        check(report, configured, "lifecycle rate/capacity change must configure and activate");
        if (!configured) {
            return; // the previous buffers/configuration are no longer safe to process
        }
        for (std::uint32_t bus = 0; bus < host.instance().spec().busCount(processor::BusDirection::Input);
             ++bus) {
            audio::fill(host.input(bus), 0.125f);
        }
        base::SamplePosition position = 0;
        for (const auto frames : {base::Frames{0}, base::Frames{1}, capacity}) {
            check(report, host.process(frames, position) != processor::ProcessStatus::Error,
                  "lifecycle boundary-sized block must process");
            check(report, outputIsFinite(host, frames), "lifecycle output on every bus must be finite");
            position += frames;
        }
        host.instance().reset();
        host.instance().deactivate();
        check(report, !host.instance().isActive(), "lifecycle deactivation must leave the instance inactive");
        check(report, host.instance().activate().ok(), "lifecycle reactivation must succeed");
    }
}

void simulateBusActivation(processor::testing::Host& host, double sampleRate, base::Frames maxFrames,
                           SimulationReport& report) {
    const processor::Spec& spec = host.instance().spec();
    std::vector<std::size_t> optional;
    for (std::size_t i = 0; i < spec.buses.size(); ++i) {
        if (spec.buses[i].optional) {
            optional.push_back(i);
        }
    }
    if (optional.empty()) {
        return; // nothing a host could switch off
    }
    // Every optional bus off at once, then every one back on: a model must run either way, and what
    // it reads on a deactivated input is silence at the configured width (ADR-0049).
    for (const std::size_t bus : optional) {
        host.setBusActive(bus, false);
    }
    bool configured = host.configure(sampleRate, maxFrames).ok();
    check(report, configured, "a deactivated optional bus must still configure and activate");
    if (!configured) {
        return;
    }
    for (std::uint32_t bus = 0; bus < host.inputBusCount(); ++bus) {
        audio::fill(host.input(bus), 0.25f); // the host keeps feeding a bus it deactivated
    }
    check(report, host.process(maxFrames, 0) != processor::ProcessStatus::Error,
          "a block with every optional bus deactivated must process");
    check(report, outputIsFinite(host, maxFrames), "output with a deactivated bus must be finite");

    for (const std::size_t bus : optional) {
        host.setBusActive(bus, true);
    }
    configured = host.configure(sampleRate, maxFrames).ok();
    check(report, configured, "reactivating an optional bus must configure and activate");
    if (!configured) {
        return;
    }
    for (std::uint32_t bus = 0; bus < host.inputBusCount(); ++bus) {
        audio::fill(host.input(bus), 0.25f);
    }
    check(report, host.process(maxFrames, 0) != processor::ProcessStatus::Error,
          "a block with every optional bus active must process");
    check(report, outputIsFinite(host, maxFrames), "output with every bus active must be finite");
}

void simulateAll(processor::testing::Host& host, double sampleRate, base::Frames maxFrames,
                 SimulationReport& report, int lifecycleRounds) {
    simulateLayoutNegotiation(host, sampleRate, maxFrames, report);
    simulateStateRoundTrips(host, report);
    simulateFlushWhileInactive(host, report);
    simulateResetStorm(host, 3, report);
    simulateRejectedStateLoads(host, report);
    simulateLifecycleTransitions(host, lifecycleRounds, report);
    simulateBusActivation(host, sampleRate, maxFrames, report);
    check(report, host.configure(sampleRate, maxFrames).ok(),
          "the simulation must restore the requested configuration");
}

} // namespace keel::render
