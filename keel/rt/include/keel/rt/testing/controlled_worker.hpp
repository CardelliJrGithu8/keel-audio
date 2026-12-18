#pragma once

// A WorkerSource with one pre-created participant and gates, for scheduling tests: the test
// decides when the worker enters run() and when dispatch() returns, to impose the orders a
// scheduler could produce (a worker that times out at a barrier while the audio thread holds a
// task, a worker holding a task before the audio thread claims). It helps with one dispatch;
// later blocks run serially. Not a pool: no realtime scheduling is claimed.

#include <keel/base/clock.hpp>
#include <keel/base/roles.hpp>
#include <keel/rt/scope.hpp>
#include <keel/rt/task_set.hpp>
#include <keel/rt/wake.hpp>

#include <atomic>
#include <cstdint>
#include <thread>

namespace keel::rt::testing {

/// Spins until `flag` is set or `nanos` pass; false on the timeout.
inline bool waitFor(const std::atomic<bool>& flag, std::uint64_t nanos = 5'000'000'000) noexcept {
    const std::uint64_t deadline = base::monotonicNanos() + nanos;
    while (!flag.load(std::memory_order_acquire)) {
        if (base::monotonicNanos() > deadline) {
            return false;
        }
        rt::spinPause();
    }
    return true;
}

class ControlledWorker final : public rt::WorkerSource {
public:
    struct Gates {
        const std::atomic<bool>* beforeRun = nullptr;             ///< the worker enters run() once this is set
        const std::atomic<bool>* beforeDispatchReturns = nullptr; ///< dispatch() returns once this is set
        std::uint64_t barrierNanos = 500'000'000;                 ///< the worker's own deadline at a level barrier
    };

    ControlledWorker(const base::NonRealtime& nrt, Gates gates) : context_(nrt, {}), gates_(gates), thread_([this]() { loop(); }) {}
    ~ControlledWorker() override {
        start_.store(true, std::memory_order_release);
        join();
    }
    void join() {
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    [[nodiscard]] std::uint32_t workerCount() const noexcept override { return 1; }
    [[nodiscard]] bool realtimeReady() const noexcept override { return true; }
    bool dispatch(rt::TaskSet& set, rt::Realtime&) noexcept override {
        if (dispatched_.exchange(true, std::memory_order_acq_rel)) {
            return false; // the worker helps once
        }
        set_ = &set;
        job_ = set.job();
        set.hold(1);
        start_.store(true, std::memory_order_release);
        if (gates_.beforeDispatchReturns != nullptr && !waitFor(*gates_.beforeDispatchReturns)) {
            gateFailed_.store(true, std::memory_order_release);
        }
        return true;
    }

    /// Set once the worker has left run() and released the set.
    [[nodiscard]] const std::atomic<bool>& returned() const noexcept { return returned_; }
    /// What run() returned to the worker.
    [[nodiscard]] bool completed() const noexcept { return completed_.load(std::memory_order_acquire); }
    /// A gate timed out: the imposed order did not happen.
    [[nodiscard]] bool gateFailed() const noexcept { return gateFailed_.load(std::memory_order_acquire); }

private:
    void loop() noexcept {
        if (!waitFor(start_, 60'000'000'000) || set_ == nullptr) {
            return;
        }
        if (gates_.beforeRun != nullptr && !waitFor(*gates_.beforeRun)) {
            gateFailed_.store(true, std::memory_order_release);
        }
        {
            rt::RealtimeScope scope(context_);
            completed_.store(set_->run(1, scope.token(), base::monotonicNanos() + gates_.barrierNanos, job_), std::memory_order_release);
        }
        set_->release();
        returned_.store(true, std::memory_order_release);
    }

    rt::RealtimeThreadContext context_;
    Gates gates_;
    std::atomic<bool> start_{false};
    std::atomic<bool> dispatched_{false};
    std::atomic<bool> returned_{false};
    std::atomic<bool> completed_{true};
    std::atomic<bool> gateFailed_{false};
    rt::TaskSet* set_ = nullptr;
    std::uint64_t job_ = 0;
    std::thread thread_;
};

} // namespace keel::rt::testing
