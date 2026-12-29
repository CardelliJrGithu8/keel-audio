#pragma once

#include <keel/base/roles.hpp>
#include <keel/base/types.hpp>
#include <keel/graph/node.hpp>
#include <keel/graph/patch.hpp>
#include <keel/graph/plan.hpp>

#include <memory>
#include <string>
#include <vector>

// Patch -> Plan (docs/ARCHITECTURE.md §8, ADR-0008), on the Control side:
//   1. instantiate every node from the registry and validate every connection;
//   2. resolve port channel counts (declared, or following the first input);
//   3. reject cycles that do not pass through a feedback connection;
//   4. schedule nodes depth-first so consumers follow their producers;
//   5. propagate latency and, when the patch asks, insert compensation delays where paths of
//      different latency meet (node inputs and graph outputs); the plan's latency is the aligned
//      output latency;
//   6. assign buffer slots by liveness with in-place reuse where the node allows it, emit the
//      steps (clear/copy/add for summing and routing, feedback reads and writes, delays, process),
//      prepare every node with the negotiated channel counts.
// Diagnostics are plain strings for the product's log or UI; a failed compile returns no plan.

namespace keel::graph {

struct Setup {
    double sampleRate = 48000.0;
    Frames maxFrames = 512;
    const base::NonRealtime* nrt = nullptr;
};

struct CompileResult {
    std::unique_ptr<Plan> plan;
    std::vector<std::string> diagnostics;

    [[nodiscard]] bool ok() const noexcept { return plan != nullptr; }
};

[[nodiscard]] CompileResult compile(const Patch& patch, const NodeRegistry& registry, const Setup& setup);

} // namespace keel::graph
