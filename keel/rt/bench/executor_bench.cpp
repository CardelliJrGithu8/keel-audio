// Executor benchmarks: the fork-join cost of a block of independent tasks through an own pool at
// 1, 2, 4 and 8 workers against serial, with empty tasks (pure wake and join) and with tasks that
// each scale a 2 x 512 buffer (the smallest unit that could pay for a worker).

#include <keel/bench/bench.hpp>
#include <keel/rt/scope.hpp>
#include <keel/rt/task_set.hpp>
#include <keel/rt/worker_pool.hpp>

#include <vector>

using namespace keel;
using namespace keel::rt;

namespace {

struct Work {
    std::vector<std::vector<float>> buffers; // one 2 x 512 buffer per task
    bool scale = false;

    static void run(void* context, std::uint32_t task, std::uint32_t, Realtime&) noexcept {
        auto* self = static_cast<Work*>(context);
        if (self->scale) {
            std::vector<float>& buffer = self->buffers[task];
            for (float& v : buffer) {
                v *= 0.999f;
            }
        }
    }
};

void runBlocks(bench::State& state, std::uint32_t workers, std::uint32_t tasks, bool scale) {
    const base::NonRealtime nrt;
    RealtimeThreadContext context(nrt, RealtimeThreadContext::Config{});
    Work work;
    work.scale = scale;
    for (std::uint32_t t = 0; t < tasks; ++t) {
        work.buffers.emplace_back(2 * 512, 0.5f);
    }
    TaskSet set;
    static_cast<void>(set.configure(nrt, tasks, {}));
    WorkerPool pool(nrt);
    if (workers > 0) {
        WorkerPool::Config config;
        config.workers = workers;
        config.requireRealtime = false; // measured with whatever scheduling the machine grants
        static_cast<void>(pool.start(nrt, config));
    }
    Executor executor;
    const TaskFunction fn{&Work::run, &work};
    state.setFrames(512).setSampleRate(48000.0).setItems(tasks);
    state.measure([&]() noexcept {
        RealtimeScope scope(context);
        static_cast<void>(executor.run(set, workers > 0 ? &pool : nullptr, fn, scope.token(), 5'000'000));
    });
    if (workers > 0) {
        pool.stop(nrt);
    }
}

} // namespace

KEEL_BENCH(executor_8_empty_tasks_serial) { runBlocks(state, 0, 8, false); }
KEEL_BENCH(executor_8_empty_tasks_1_worker) { runBlocks(state, 1, 8, false); }
KEEL_BENCH(executor_8_empty_tasks_2_workers) { runBlocks(state, 2, 8, false); }
KEEL_BENCH(executor_8_empty_tasks_4_workers) { runBlocks(state, 4, 8, false); }
KEEL_BENCH(executor_8_empty_tasks_8_workers) { runBlocks(state, 8, 8, false); }
KEEL_BENCH(executor_8_scale_2x512_serial) { runBlocks(state, 0, 8, true); }
KEEL_BENCH(executor_8_scale_2x512_2_workers) { runBlocks(state, 2, 8, true); }
KEEL_BENCH(executor_8_scale_2x512_4_workers) { runBlocks(state, 4, 8, true); }
KEEL_BENCH(executor_8_scale_2x512_8_workers) { runBlocks(state, 8, 8, true); }
