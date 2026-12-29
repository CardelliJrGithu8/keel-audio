#include <keel/base/clock.hpp>
#include <keel/base/log.hpp>
#include <keel/base/rt_registry.hpp>
#include <keel/rt/scope.hpp>
#include <keel/testing/test.hpp>

#include <string>
#include <vector>

using namespace keel::base;
using namespace keel::rt;

namespace {

struct LogCapture {
    std::vector<std::string> messages;
};

void captureSink(LogLevel /*level*/, std::string_view message, void* context) noexcept {
    static_cast<LogCapture*>(context)->messages.emplace_back(message);
}

void spinFor(uint64_t nanos) noexcept {
    const uint64_t start = monotonicNanos();
    while (monotonicNanos() - start < nanos) {
    }
}

} // namespace

KEEL_TEST(scope_registers_thread_and_provides_services) {
    const NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{4096, 16});
    bool registeredInside = false;
    bool guardThreadInside = false;
    void* scratch = nullptr;
    std::size_t usedAfterSecondScope = 0;
    {
        RealtimeScope scope(context);
        Realtime& rt = scope.token();
        registeredInside = rt.registered();
        guardThreadInside = rtreg::isCurrentThreadRealtime();
        scratch = rt.arena().allocate(1024, 64);
    }
    KEEL_CHECK(registeredInside);
    KEEL_CHECK(guardThreadInside);
    KEEL_CHECK(scratch != nullptr);
    KEEL_CHECK(!rtreg::isCurrentThreadRealtime()); // unregistered on exit
    {
        RealtimeScope scope(context);
        usedAfterSecondScope = scope.token().arena().used(); // reset at entry
    }
    KEEL_CHECK_EQ(usedAfterSecondScope, std::size_t{0});
    KEEL_CHECK_EQ(context.telemetry().snapshot().blocks, 2u);
}

// The token carries the block start the scope read for its timing (RS-10), so the processor's live clock
// reuses that reading instead of taking a second one (docs/adr/0053-live-clock.md).
KEEL_TEST(scope_token_carries_the_time_the_scope_started) {
    const NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    const uint64_t before = monotonicNanos();
    uint64_t tokenStart = 0;
    uint64_t scopeStart = 0;
    {
        RealtimeScope scope(context);
        tokenStart = scope.token().startNanos();
        scopeStart = scope.startNanos();
    }
    const uint64_t after = monotonicNanos();
    KEEL_CHECK_EQ(tokenStart, scopeStart);
    KEEL_CHECK(tokenStart >= before && tokenStart <= after);
}

KEEL_TEST(scope_flushes_denormals_and_restores) {
    const NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    volatile float tiny = 1e-40f; // denormal
    volatile float one = 1.0f;
    const bool flushBefore = DenormalGuard::isFlushEnabled();
    float inside = 1.0f;
    bool flushInside = false;
    {
        RealtimeScope scope(context);
        flushInside = DenormalGuard::isFlushEnabled();
        inside = tiny * one;
    }
    const float after = tiny * one;
    KEEL_CHECK(flushInside);
    KEEL_CHECK_EQ(inside, 0.0f); // flushed inside the scope
    KEEL_CHECK_EQ(DenormalGuard::isFlushEnabled(), flushBefore);
    if (!flushBefore) {
        KEEL_CHECK(after != 0.0f); // restored: denormals survive again
    }
}

// The test above proves less than it reads as when its thread already flushes, since "on inside"
// and "restored" are then both true of a scope that does nothing. Here the thread's own mode is
// cleared first, so every check below can only pass because the scope acted.
KEEL_TEST(scope_turns_flushing_on_from_a_thread_that_had_it_off) {
    const NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    volatile float tiny = 1e-40f; // denormal
    volatile float one = 1.0f;
    DenormalsPreserved caller;
    KEEL_REQUIRE(!DenormalGuard::isFlushEnabled());
    KEEL_REQUIRE(tiny * one != 0.0f); // the premise: this thread keeps denormals
    bool flushInside = false;
    float inside = 1.0f;
    {
        RealtimeScope scope(context);
        flushInside = DenormalGuard::isFlushEnabled();
        inside = tiny * one;
    }
    KEEL_CHECK(flushInside);
    KEEL_CHECK_EQ(inside, 0.0f);
    KEEL_CHECK_FALSE(DenormalGuard::isFlushEnabled());
    KEEL_CHECK(tiny * one != 0.0f);
}

KEEL_TEST(scope_records_deadline_misses) {
    const NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    for (int i = 0; i < 3; ++i) {
        RealtimeScope scope(context, 1); // 1 ns budget: every block misses
        spinFor(20000);
    }
    {
        RealtimeScope scope(context, 5000000000ull); // 5 s budget: no miss
    }
    const Telemetry::Snapshot snapshot = context.telemetry().snapshot();
    KEEL_CHECK_EQ(snapshot.blocks, 4u);
    KEEL_CHECK_EQ(snapshot.deadlineMisses, 3u);
    KEEL_CHECK(snapshot.maxBlockNanos >= 20000u);
    KEEL_CHECK(snapshot.averageBlockNanos > 0.0);
    context.telemetry().reset();
    KEEL_CHECK_EQ(context.telemetry().snapshot().blocks, 0u);
}

KEEL_TEST(nested_scopes_share_registration) {
    const NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    bool innerRegistered = false;
    bool stillRegisteredAfterInner = false;
    {
        RealtimeScope outer(context);
        {
            RealtimeScope inner(context);
            innerRegistered = inner.registered();
        }
        stillRegisteredAfterInner = rtreg::isCurrentThreadRealtime();
    }
    KEEL_CHECK(innerRegistered);
    KEEL_CHECK(stillRegisteredAfterInner);
    KEEL_CHECK(!rtreg::isCurrentThreadRealtime());
}

KEEL_TEST(rt_log_defers_formatting_to_control) {
    const NonRealtime nrt;
    LogCapture capture;
    setLogSink(&captureSink, &capture);
    setLogLevel(LogLevel::Trace);
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{1024, 2});
    {
        RealtimeScope scope(context);
        RtLog& log = scope.token().log();
        log.log(LogLevel::Info, "voice stolen", 12, 3, 0.5);
        log.log(LogLevel::Warning, "event overflow", 7);
        log.log(LogLevel::Debug, "dropped record");
    }
    KEEL_CHECK_EQ(context.log().pending(), 2u);
    KEEL_CHECK_EQ(context.log().dropped(), 1u);
    const uint32_t drained = context.log().drain(nrt);
    setLogSink(nullptr, nullptr);
    setLogLevel(LogLevel::Info);
    KEEL_CHECK_EQ(drained, 2u);
    KEEL_REQUIRE_EQ(capture.messages.size(), std::size_t{3}); // two records plus the drop warning
    KEEL_CHECK_EQ(capture.messages[0], std::string("voice stolen [a=12, b=3, f=0.5]"));
    KEEL_CHECK(capture.messages[2].find("1 realtime log records were dropped") != std::string::npos);
    KEEL_CHECK_EQ(context.log().dropped(), 0u);
}
