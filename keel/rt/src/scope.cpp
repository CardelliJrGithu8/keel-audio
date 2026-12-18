#include <keel/rt/scope.hpp>

#include <keel/base/clock.hpp>
#include <keel/base/rt_registry.hpp>

namespace keel::rt {

int32_t RealtimeScope::acquireSlot(bool& owned) noexcept KEEL_RT {
    const int32_t existing = base::rtreg::currentThreadSlot();
    if (existing >= 0) {
        owned = false; // an enclosing scope (or the test harness) registered this thread
        return existing;
    }
    const int32_t slot = base::rtreg::registerCurrentThread();
    owned = slot >= 0;
    return slot;
}

RealtimeScope::RealtimeScope(RealtimeThreadContext& context, uint64_t budgetNanos) noexcept KEEL_RT
    : denormals_(), context_(context), ownsRegistration_(false),
      token_(context.arena(), context.telemetry(), context.log(), acquireSlot(ownsRegistration_), base::monotonicNanos()),
      startNanos_(token_.startNanos()), budgetNanos_(budgetNanos) {
    context_.arena().reset();
}

RealtimeScope::~RealtimeScope() noexcept KEEL_RT {
    const uint64_t elapsed = base::monotonicNanos() - startNanos_;
    context_.telemetry().recordBlock(elapsed, budgetNanos_);
    if (ownsRegistration_) {
        base::rtreg::unregisterSlot(token_.threadSlot());
    }
}

uint64_t RealtimeScope::elapsedNanos() const noexcept KEEL_RT { return base::monotonicNanos() - startNanos_; }

} // namespace keel::rt
