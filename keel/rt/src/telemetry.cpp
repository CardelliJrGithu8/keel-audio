#include <keel/rt/telemetry.hpp>

namespace keel::rt {

void Telemetry::recordBlock(uint64_t nanos, uint64_t budgetNanos) noexcept KEEL_RT {
    blocks.fetch_add(1, std::memory_order_relaxed);
    lastBlockNanos.store(nanos, std::memory_order_relaxed);
    totalBlockNanos.fetch_add(nanos, std::memory_order_relaxed);
    // Single writer (the realtime thread that owns this context): a load and a conditional store suffice.
    if (nanos > maxBlockNanos.load(std::memory_order_relaxed)) {
        maxBlockNanos.store(nanos, std::memory_order_relaxed);
    }
    if (budgetNanos != 0 && nanos > budgetNanos) {
        deadlineMisses.fetch_add(1, std::memory_order_relaxed);
    }
}

Telemetry::Snapshot Telemetry::snapshot() const noexcept {
    Snapshot result{};
    result.blocks = blocks.load(std::memory_order_relaxed);
    result.deadlineMisses = deadlineMisses.load(std::memory_order_relaxed);
    result.lastBlockNanos = lastBlockNanos.load(std::memory_order_relaxed);
    result.maxBlockNanos = maxBlockNanos.load(std::memory_order_relaxed);
    result.totalBlockNanos = totalBlockNanos.load(std::memory_order_relaxed);
    result.droppedLogRecords = droppedLogRecords.load(std::memory_order_relaxed);
    result.droppedMessages = droppedMessages.load(std::memory_order_relaxed);
    result.averageBlockNanos =
        result.blocks == 0 ? 0.0 : static_cast<double>(result.totalBlockNanos) / static_cast<double>(result.blocks);
    return result;
}

void Telemetry::reset() noexcept {
    blocks.store(0, std::memory_order_relaxed);
    deadlineMisses.store(0, std::memory_order_relaxed);
    lastBlockNanos.store(0, std::memory_order_relaxed);
    maxBlockNanos.store(0, std::memory_order_relaxed);
    totalBlockNanos.store(0, std::memory_order_relaxed);
    droppedLogRecords.store(0, std::memory_order_relaxed);
    droppedMessages.store(0, std::memory_order_relaxed);
}

} // namespace keel::rt
