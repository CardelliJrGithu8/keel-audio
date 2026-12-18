#pragma once

#include <keel/processor/host_link.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/host.hpp>

#include <cstdint>
#include <string>
#include <vector>

// Host behaviours a real DAW throws at a plugin, replayed against an Instance for tests
// (docs/ARCHITECTURE.md §4 `render`, HostSimulator v0): layout negotiation rounds, bus
// activation, state round trips with contexts, flush while inactive, reset storms, and the
// requests the plugin makes through HostLink. Every check returns a message on failure.

namespace keel::render {

/// A HostLink that records what the plugin asked for.
class RecordingHostLink final : public processor::HostLink {
public:
    int restarts = 0;
    int latencyChanges = 0;
    int tailChanges = 0;
    int rescans = 0;
    std::uint32_t lastRescanFlags = 0;
    int dirtyMarks = 0;
    int callbacks = 0;
    int flushes = 0;
    int resizes = 0;

    void requestRestart() noexcept override { ++restarts; }
    void latencyChanged(base::Frames) noexcept override { ++latencyChanges; }
    void tailChanged(base::Frames) noexcept override { ++tailChanges; }
    void requestParameterRescan(std::uint32_t flags) noexcept override {
        ++rescans;
        lastRescanFlags = flags;
    }
    void stateDirty() noexcept override { ++dirtyMarks; }
    void requestMainThreadCallback() noexcept override { ++callbacks; }
    void requestFlush() noexcept override { ++flushes; }
    void requestResize(std::uint32_t, std::uint32_t) noexcept override { ++resizes; }
};

struct SimulationReport {
    std::vector<std::string> failures;
    int checks = 0;

    [[nodiscard]] bool ok() const noexcept { return failures.empty(); }
};

/// Every layout the first bus supports negotiates as accepted and configures; an unsupported
/// proposal is countered with a supported one. Leaves the host configured with its default.
void simulateLayoutNegotiation(processor::testing::Host& host, double sampleRate, base::Frames maxFrames,
                               SimulationReport& report);

/// Save in each context, load into the same instance after disturbing the parameters, and check
/// that every parameter value comes back; then process a block to make sure the instance still
/// runs.
void simulateStateRoundTrips(processor::testing::Host& host, SimulationReport& report);

/// Deactivate, deliver parameter points through flush, reactivate, and check that the values
/// arrived; also flush with an empty inbox while active.
void simulateFlushWhileInactive(processor::testing::Host& host, SimulationReport& report);

/// reset() between blocks, several times in a row, with blocks in between; the instance must
/// stay active and keep producing finite output.
void simulateResetStorm(processor::testing::Host& host, int rounds, SimulationReport& report);

/// Unsupported framework/model versions and malformed bytes must be rejected without changing
/// serialized state. These preflight checks do not promise rollback inside a product's load().
void simulateRejectedStateLoads(processor::testing::Host& host, SimulationReport& report);

/// Reconfigure/activate/deactivate across rates and capacities; process zero, one and full blocks
/// and check every output bus. This is a simulated lifecycle, not a real DAW or an editor test.
void simulateLifecycleTransitions(processor::testing::Host& host, int rounds, SimulationReport& report);

/// Switches every optional bus off at one reconfiguration and back on at the next, keeping the
/// host's buffers fed throughout: a model must process either way, and a deactivated input reaches
/// it as silence at its configured width (docs/adr/0049-sidechain-inputs.md). A model with no
/// optional bus is left alone.
void simulateBusActivation(processor::testing::Host& host, double sampleRate, base::Frames maxFrames,
                           SimulationReport& report);

/// Runs every simulation in sequence.
void simulateAll(processor::testing::Host& host, double sampleRate, base::Frames maxFrames,
                 SimulationReport& report, int lifecycleRounds = 3);

} // namespace keel::render
