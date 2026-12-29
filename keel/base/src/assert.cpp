#include <keel/base/assert.hpp>

#include <atomic>
#include <cstdio>
#include <cstdlib>

namespace keel::base {

namespace {

void defaultAssertHandler(const char* kind, const char* expression, const char* file, int line) noexcept KEEL_RT {
    // Terminal failure path: the process is about to abort, so the realtime rules are suspended.
    KEEL_RT_UNSAFE_BEGIN
    std::fprintf(stderr, "keel: %s failed: %s (%s:%d)\n", kind, expression, file, line);
    std::fflush(stderr);
    std::abort();
    KEEL_RT_UNSAFE_END
}

std::atomic<AssertHandler> gHandler{&defaultAssertHandler};

} // namespace

void setAssertHandler(AssertHandler handler) noexcept {
    gHandler.store(handler != nullptr ? handler : &defaultAssertHandler, std::memory_order_release);
}

AssertHandler assertHandler() noexcept { return gHandler.load(std::memory_order_acquire); }

void assertFailed(const char* kind, const char* expression, const char* file, int line) noexcept KEEL_RT {
    gHandler.load(std::memory_order_acquire)(kind, expression, file, line);
}

} // namespace keel::base
