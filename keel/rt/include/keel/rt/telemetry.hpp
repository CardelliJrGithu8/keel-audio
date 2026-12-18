#pragma once

#include <keel/base/platform.hpp>

#include <atomic>
#include <cstdint>

// Deadline and overflow telemetry for one realtime thread context (RS-10). Written by the
// realtime thread with relaxed atomics; read as a snapshot by Control.

namespace keel::rt {

struct Telemetry {
    std::atomic<uint64_t> blocks{0};
    std::atomic<uint64_t> deadlineMisses{0};
    std::atomic<uint64_t> lastBlockNanos{0};
    std::atomic<uint64_t> maxBlockNanos{0};
    std::atomic<uint64_t> totalBlockNanos{0};
    std::atomic<uint64_t> droppedLogRecords{0};
    std::atomic<uint64_t> droppedMessages{0};

    struct Snapshot {
        uint64_t blocks;
        uint64_t deadlineMisses;
        uint64_t lastBlockNanos;
        uint64_t maxBlockNanos;
        uint64_t totalBlockNanos;
        uint64_t droppedLogRecords;
        uint64_t droppedMessages;
        double averageBlockNanos;
    };

    /// Records one processed block; a miss when budgetNanos is non-zero and exceeded.
    void recordBlock(uint64_t nanos, uint64_t budgetNanos) noexcept KEEL_RT;

    [[nodiscard]] Snapshot snapshot() const noexcept;

    /// Threads: Control, while no realtime thread is inside a scope.
    void reset() noexcept;
};

} // namespace keel::rt
