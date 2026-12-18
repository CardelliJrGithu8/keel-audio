#pragma once

#include <keel/rt/denormals.hpp>
#include <keel/rt/realtime.hpp>

#include <cstddef>
#include <cstdint>

// Realtime thread entry (RS-1, RS-8, RS-10, RS-11).
//   RealtimeThreadContext: long-lived, created on Control; owns the block arena, telemetry and
//                          the deferred log of one realtime thread.
//   RealtimeScope:         constructed at every callback entry on the realtime thread; registers
//                          the thread (guard active), enables denormal flushing, resets the arena,
//                          times the block and hands out the Realtime token.

namespace keel::rt {

class RealtimeThreadContext {
public:
    struct Config {
        std::size_t arenaBytes = 64 * 1024;
        uint32_t logCapacity = 256;
    };

    RealtimeThreadContext(const NonRealtime& nrt, const Config& config) noexcept
        : arena_(nrt, config.arenaBytes), log_(nrt, config.logCapacity) {}

    RealtimeThreadContext(const RealtimeThreadContext&) = delete;
    RealtimeThreadContext& operator=(const RealtimeThreadContext&) = delete;

    [[nodiscard]] BlockArena& arena() noexcept { return arena_; }
    [[nodiscard]] Telemetry& telemetry() noexcept { return telemetry_; }
    [[nodiscard]] RtLog& log() noexcept { return log_; }

private:
    BlockArena arena_;
    Telemetry telemetry_;
    RtLog log_;
};

class RealtimeScope {
public:
    /// budgetNanos: the deadline for this block (0 = unknown, no miss accounting).
    explicit RealtimeScope(RealtimeThreadContext& context, uint64_t budgetNanos = 0) noexcept KEEL_RT;
    ~RealtimeScope() noexcept KEEL_RT;
    RealtimeScope(const RealtimeScope&) = delete;
    RealtimeScope& operator=(const RealtimeScope&) = delete;

    [[nodiscard]] Realtime& token() noexcept KEEL_RT { return token_; }
    [[nodiscard]] bool registered() const noexcept KEEL_RT { return token_.registered(); }
    [[nodiscard]] uint64_t elapsedNanos() const noexcept KEEL_RT;
    /// The monotonic clock (base::monotonicNanos) as the scope read it on entry, so that a caller
    /// timing when blocks start can reuse that reading instead of paying for a second one.
    [[nodiscard]] uint64_t startNanos() const noexcept KEEL_RT { return startNanos_; }

private:
    static int32_t acquireSlot(bool& owned) noexcept KEEL_RT;

    DenormalGuard denormals_;
    RealtimeThreadContext& context_;
    bool ownsRegistration_ = false;
    Realtime token_;
    uint64_t startNanos_;
    uint64_t budgetNanos_;
};

} // namespace keel::rt
