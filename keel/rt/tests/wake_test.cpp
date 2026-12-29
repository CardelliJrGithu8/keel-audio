// The wake and the park (docs/REALTIME_SAFETY.md RS-5) between the audio thread and a thread that
// is not realtime: a product's render thread, parked with parkOn() on an epoch the audio thread
// bumps after posting it work, is woken by wakeWorkers() called inside the audio thread's scope,
// and the call stays inside the realtime guard's rules. The render thread reads the epoch before
// it drains its mailbox and parks on what it read, so a wake that covers several posts loses none.
//
// A post that lands before the render thread has reached parkOn() makes parkOn() return at once,
// and the round would pass with no wake at all; so every round waits until the render thread has
// gone to park and then a further 20 ms before it posts. parkOn() has no timeout, so every wait here
// has a deadline of its own, and a render thread that is never woken is left parked on state that
// is never freed: the test fails instead of hanging the run.

#include <keel/base/clock.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/rt_registry.hpp>
#include <keel/base/thread.hpp>
#include <keel/rt/scope.hpp>
#include <keel/rt/wake.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <thread>

using namespace keel;
using namespace keel::rt;

namespace {

/// What a render thread shares with the audio thread: an epoch to park on and a mailbox, here a
/// count of posts.
struct Render {
    std::atomic<std::uint64_t> epoch{0};
    std::atomic<std::uint64_t> posted{0}; ///< written by the audio thread before it bumps the epoch
    std::atomic<std::uint64_t> taken{0};  ///< the posts the render thread has taken
    std::atomic<std::uint64_t> parks{0};  ///< counted just before each park
    std::atomic<std::uint64_t> wokeAt{0}; ///< monotonicNanos just after the latest return from parkOn
    std::atomic<bool> quit{false};
    std::atomic<bool> exited{false};
    std::atomic<bool> realtime{true}; ///< whether the render thread was registered realtime

    /// The loop RS-5 asks for: read the epoch, drain, park on what was read.
    void loop() noexcept {
        realtime.store(base::rtreg::isCurrentThreadRealtime(), std::memory_order_release);
        std::uint64_t seen = epoch.load(std::memory_order_acquire);
        for (;;) {
            taken.store(posted.load(std::memory_order_acquire), std::memory_order_release);
            if (quit.load(std::memory_order_acquire)) {
                break;
            }
            parks.fetch_add(1, std::memory_order_release);
            parkOn(epoch, seen);
            wokeAt.store(base::monotonicNanos(), std::memory_order_release);
            seen = epoch.load(std::memory_order_acquire);
        }
        exited.store(true, std::memory_order_release);
    }

    /// One block's post, as the audio thread makes it.
    void post() noexcept {
        posted.fetch_add(1, std::memory_order_release);
        epoch.fetch_add(1, std::memory_order_release);
        wakeWorkers(epoch);
    }
};

/// Polls `ready` every millisecond until it holds or `millis` pass; false on the timeout.
template <class Ready>
bool waitUntil(const base::NonRealtime& nrt, std::uint32_t millis, Ready ready) {
    const std::uint64_t deadline = base::monotonicNanos() + std::uint64_t{millis} * 1'000'000;
    while (!ready()) {
        if (base::monotonicNanos() > deadline) {
            return false;
        }
        base::sleepMillis(nrt, 1);
    }
    return true;
}

} // namespace

KEEL_TEST(wake_a_plain_thread_parked_on_the_audio_thread_is_woken_by_it_and_misses_no_post) {
    constexpr std::uint64_t kRounds = 20;
    constexpr std::uint64_t kBurst = 10000;
    const base::NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    auto render = std::make_unique<Render>();
    Render* shared = render.get();
    std::thread thread([shared]() { shared->loop(); });

    KEEL_REQUIRE(waitUntil(nrt, 2000, [&]() { return shared->parks.load(std::memory_order_acquire) >= 1; }));
    KEEL_CHECK_FALSE(shared->realtime.load(std::memory_order_acquire)); // the premise: a plain thread

    // One post per round, each made once the render thread is parked.
    std::array<std::uint64_t, kRounds> latency{};
    std::uint64_t woken = 0;
    for (std::uint64_t round = 1; round <= kRounds; ++round) {
        if (!waitUntil(nrt, 2000, [&]() { return shared->parks.load(std::memory_order_acquire) >= round; })) {
            break;
        }
        base::sleepMillis(nrt, 20);
        std::uint64_t wakeAt = 0;
        KEEL_CHECK_REALTIME_SAFE("a post and its wake from the audio thread", [&]() noexcept {
            RealtimeScope scope(context);
            wakeAt = base::monotonicNanos();
            shared->post();
        });
        if (!waitUntil(nrt, 2000, [&]() { return shared->taken.load(std::memory_order_acquire) == round; })) {
            std::printf("wake: round %llu: the render thread did not take its post within 2 s\n",
                        static_cast<unsigned long long>(round));
            break;
        }
        latency[woken++] = shared->wokeAt.load(std::memory_order_acquire) - wakeAt;
    }
    KEEL_CHECK_EQ(woken, kRounds);

    // Blocks back to back, each posting and waking: the render thread wakes when it can and drains
    // everything posted up to the epoch it read.
    const std::uint64_t parksBefore = shared->parks.load(std::memory_order_acquire);
    KEEL_CHECK_REALTIME_SAFE("a post and its wake in every block of a burst", [&]() noexcept {
        for (std::uint64_t block = 0; block < kBurst; ++block) {
            RealtimeScope scope(context);
            shared->post();
        }
    });
    const bool drained = waitUntil(nrt, 5000, [&]() {
        return shared->taken.load(std::memory_order_acquire) ==
               shared->posted.load(std::memory_order_acquire);
    });
    KEEL_CHECK(drained);
    KEEL_CHECK_EQ(shared->posted.load(), kRounds + kBurst);
    KEEL_CHECK_EQ(shared->taken.load(), kRounds + kBurst);
    const std::uint64_t burstParks = shared->parks.load(std::memory_order_acquire) - parksBefore;

    std::sort(latency.begin(), latency.begin() + static_cast<std::ptrdiff_t>(woken));
    std::printf("wake: the audio thread woke a plain thread parked on it in %llu of %llu rounds, running\n"
                "  again %.1f us (median) and %.1f us (max) after the wake; in a burst of %llu blocks,\n"
                "  each posting and waking, it went to park %llu times and took %llu of %llu posts\n",
                static_cast<unsigned long long>(woken), static_cast<unsigned long long>(kRounds),
                woken != 0 ? static_cast<double>(latency[woken / 2]) / 1000.0 : 0.0,
                woken != 0 ? static_cast<double>(latency[woken - 1]) / 1000.0 : 0.0,
                static_cast<unsigned long long>(kBurst), static_cast<unsigned long long>(burstParks),
                static_cast<unsigned long long>(shared->taken.load()),
                static_cast<unsigned long long>(shared->posted.load()));

    // The owner's side stops it the same way, from a thread that is not realtime.
    shared->quit.store(true, std::memory_order_release);
    shared->epoch.fetch_add(1, std::memory_order_release);
    wakeWorkers(shared->epoch);
    const bool exited =
        waitUntil(nrt, 2000, [&]() { return shared->exited.load(std::memory_order_acquire); });
    KEEL_CHECK(exited);
    if (exited) {
        thread.join();
    } else {
        thread.detach(); // still parked: its state is never freed
        static_cast<void>(render.release());
    }
}
