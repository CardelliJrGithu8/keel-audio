#include <keel/base/thread.hpp>
#include <keel/testing/test.hpp>

#include <atomic>

using namespace keel::base;

namespace {

struct WorkerState {
    std::atomic<ThreadId> observedId{0};
    std::atomic<int> counter{0};
};

void workerEntry(void* context) noexcept {
    auto* state = static_cast<WorkerState*>(context);
    state->observedId.store(currentThreadId(), std::memory_order_release);
    for (int i = 0; i < 1000; ++i) {
        state->counter.fetch_add(1, std::memory_order_relaxed);
    }
}

} // namespace

KEEL_TEST(thread_runs_entry_and_joins) {
    const NonRealtime nrt;
    WorkerState state;
    Thread thread;
    KEEL_CHECK(!thread.joinable());
    KEEL_REQUIRE(thread.start(nrt, "keel-test-worker", &workerEntry, &state).ok());
    KEEL_CHECK(thread.joinable());
    thread.join(nrt);
    KEEL_CHECK(!thread.joinable());
    KEEL_CHECK_EQ(state.counter.load(), 1000);
    KEEL_CHECK(state.observedId.load() != 0u);
    KEEL_CHECK(state.observedId.load() != currentThreadId());
    KEEL_CHECK_EQ(thread.id(), state.observedId.load());
    KEEL_CHECK(thread.priorityStatus().ok());
}

KEEL_TEST(thread_rejects_double_start_and_null_entry) {
    const NonRealtime nrt;
    WorkerState state;
    Thread thread;
    KEEL_CHECK(!thread.start(nrt, "bad", nullptr, &state).ok());
    KEEL_REQUIRE(thread.start(nrt, "keel-test-worker", &workerEntry, &state).ok());
    KEEL_CHECK(!thread.start(nrt, "again", &workerEntry, &state).ok());
    thread.join(nrt);
}

KEEL_TEST(current_thread_utilities) {
    const NonRealtime nrt;
    KEEL_CHECK(currentThreadId() != 0u);
    KEEL_CHECK(hardwareThreadCount() >= 1u);
    KEEL_CHECK(setCurrentThreadName(nrt, "keel-test-main").ok());
    KEEL_CHECK(!setCurrentThreadAffinity(nrt, 0).ok());
    PriorityState state;
    KEEL_CHECK(setCurrentThreadPriority(nrt, ThreadPriority::Normal, state).ok());
    restoreCurrentThreadPriority(state);
    yieldThread();
}
