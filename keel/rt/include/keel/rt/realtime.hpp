#pragma once

#include <keel/base/arena.hpp>
#include <keel/base/roles.hpp>
#include <keel/rt/rt_log.hpp>
#include <keel/rt/telemetry.hpp>

#include <cstdint>

// The realtime capability token (docs/ARCHITECTURE.md §5, RS-1, RS-7). A Realtime reference is
// obtained only from a RealtimeScope at a realtime thread's entry point; it carries the services
// realtime code may use. NonRealtime is the non-realtime capability declared in base.

namespace keel::rt {

using NonRealtime = base::NonRealtime;
using BlockArena = base::Arena;

class Realtime {
public:
    Realtime(const Realtime&) = delete;
    Realtime& operator=(const Realtime&) = delete;

    /// Scratch memory for the current block; reset by the scope at entry.
    [[nodiscard]] BlockArena& arena() const noexcept KEEL_RT { return arena_; }
    [[nodiscard]] Telemetry& telemetry() const noexcept KEEL_RT { return telemetry_; }
    [[nodiscard]] RtLog& log() const noexcept KEEL_RT { return log_; }
    /// Registry slot of the thread, or -1 when the registry was full (guard checks inactive).
    [[nodiscard]] int32_t threadSlot() const noexcept KEEL_RT { return slot_; }
    [[nodiscard]] bool registered() const noexcept KEEL_RT { return slot_ >= 0; }
    /// When the scope that issued this token started, on base::monotonicNanos: the reading RS-10 takes
    /// to time the block. For the framework's timing - the telemetry, the processor's live clock - and
    /// never for a model to shape its output with (RS-2): the one time a model may act on is
    /// processor::Block::live (docs/adr/0053-live-clock.md).
    [[nodiscard]] uint64_t startNanos() const noexcept KEEL_RT { return startNanos_; }

private:
    friend class RealtimeScope;

    Realtime(BlockArena& arena, Telemetry& telemetry, RtLog& log, int32_t slot, uint64_t startNanos) noexcept
        : arena_(arena), telemetry_(telemetry), log_(log), slot_(slot), startNanos_(startNanos) {}

    BlockArena& arena_;
    Telemetry& telemetry_;
    RtLog& log_;
    int32_t slot_;
    uint64_t startNanos_;
};

} // namespace keel::rt
