#pragma once

// Keel benchmark harness (docs/adr/0016). Non-realtime only.
//
//   KEEL_BENCH(audio_fill_512) {
//       Buffer<float> buffer(nrt, 2, 512);
//       state.setFrames(512).setSampleRate(48000.0);
//       state.measure([&]() noexcept { fill(buffer.view(), 0.5f); });
//   }
//
// measure() first calibrates a batch size so that one timed sample spans at least ~20 µs (the
// monotonic clock resolves 100 ns on Windows), runs warm-up batches, then times batches until the
// minimum sample count and duration are reached. Every reported number is per call of the
// callable. Sample storage is reserved before timing starts, so the harness itself never
// allocates while the callable runs (benchmarks may register the thread as realtime).
// The runner reports min, median, p90, p99, max and mean nanoseconds, MEDIAN cycles per call beside
// the mean of the same distribution, nanoseconds per frame and the percentage of the realtime budget
// when frames and sample rate are set, plus heap allocations per call in guarded builds. The `busy`
// column is the mean divided by the median: 1.0 on a quiet machine, and larger the more the run met
// contention, because a mean carries the outliers a median rejects. Cycles used to be a mean printed
// beside columns that were all medians, with nothing saying so, and two sessions read the same run
// as steady or catastrophic depending which column they looked at (A Moment In Time, 2026-09-21). Results can be written as JSON (--json <path>) for
// scripts/bench_compare.py. On a hybrid CPU the runner pins itself to the performance cores
// (base::performanceCoreMask; --no-pin lifts it) and records the mask in the JSON.

#include <keel/base/clock.hpp>

#include <cstdint>
#include <utility>
#include <vector>

namespace keel::bench {

struct Options {
    double minSeconds = 0.25;
    uint32_t minSamples = 20;
    uint32_t maxSamples = 20000;
    uint32_t warmupBatches = 2;
    uint64_t minBatchNanos = 20000; ///< a timed batch spans at least this long
    uint32_t maxBatch = 1u << 20;
};

class State {
public:
    State& setFrames(uint64_t framesPerCall) noexcept {
        frames_ = framesPerCall;
        return *this;
    }
    State& setSampleRate(double sampleRate) noexcept {
        sampleRate_ = sampleRate;
        return *this;
    }
    State& setItems(uint64_t itemsPerCall) noexcept {
        items_ = itemsPerCall;
        return *this;
    }

    template <class Fn>
    void measure(Fn&& fn) {
        beginMeasurement();
        batch_ = 1;
        for (;;) {
            const Sample start = sampleClocks();
            for (uint32_t i = 0; i < batch_; ++i) {
                fn();
            }
            const uint64_t elapsed = sampleClocks().nanos - start.nanos;
            if (elapsed >= options_.minBatchNanos || batch_ >= options_.maxBatch) {
                break;
            }
            batch_ *= 2;
        }
        for (uint32_t w = 0; w < options_.warmupBatches; ++w) {
            for (uint32_t i = 0; i < batch_; ++i) {
                fn();
            }
        }
        while (shouldContinue()) {
            const Sample start = sampleClocks();
            for (uint32_t i = 0; i < batch_; ++i) {
                fn();
            }
            record(start);
        }
        endMeasurement();
    }

    [[nodiscard]] uint64_t frames() const noexcept { return frames_; }
    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }
    [[nodiscard]] uint64_t items() const noexcept { return items_; }
    [[nodiscard]] uint32_t batch() const noexcept { return batch_; }
    [[nodiscard]] const std::vector<double>& nanosPerCall() const noexcept { return nanos_; }
    [[nodiscard]] const std::vector<double>& cyclesPerCall() const noexcept { return cycles_; }
    [[nodiscard]] uint64_t totalCalls() const noexcept { return totalCalls_; }
    [[nodiscard]] double allocationsPerCall() const noexcept { return allocationsPerCall_; }
    [[nodiscard]] bool allocationsMeasured() const noexcept { return allocationsMeasured_; }
    /// The fraction of elapsed time this thread was actually on a core, over the whole measurement.
    /// 1.0 when nothing took the core away; below it when something did. This is the only number
    /// here that can see a UNIFORM slowdown - a statistic over the samples cannot, because a
    /// uniformly scaled run is self-consistent (see Distribution::busy).
    ///
    /// It is COARSE, and reads slightly over 1.0 often enough that the table clamps what it prints.
    /// Windows accounts thread time by charging whichever thread is running when the scheduler's
    /// timer fires, so the figure is quantised at about 15.6 ms however fine the units look; over a
    /// run of a second or more the error is a per cent or two, which is why the threshold that
    /// matters (kMinOccupancy) sits well clear of 1.0 rather than just under it.
    [[nodiscard]] double occupancy() const noexcept { return occupancy_; }
    /// How busy the WHOLE MACHINE was while this benchmark ran, 0 to 1, or a negative number where
    /// the platform does not report it. This is the signal that actually tracks the error: neither
    /// the spread of the samples nor this thread's own occupancy can see a machine that is loaded
    /// elsewhere, and both were measured failing to (keel/base/clock.hpp).
    [[nodiscard]] double machineLoad() const noexcept { return machineLoad_; }

    State() { reserveSamples(); }

    /// Storage is reserved here, before the benchmark body runs, so measure() never allocates.
    void setOptions(const Options& options) {
        options_ = options;
        reserveSamples();
    }

private:
    struct Sample {
        uint64_t nanos;
        uint64_t cycles;
    };

    void beginMeasurement() noexcept;
    void reserveSamples();
    bool shouldContinue() const noexcept;
    Sample sampleClocks() const noexcept;
    void record(const Sample& start) noexcept;
    void endMeasurement() noexcept;

    Options options_{};
    std::vector<double> nanos_;
    std::vector<double> cycles_;
    uint32_t batch_ = 1;
    uint64_t frames_ = 0;
    double sampleRate_ = 0.0;
    uint64_t items_ = 0;
    uint64_t totalNanos_ = 0;
    uint64_t totalCalls_ = 0;
    uint64_t allocationsAtStart_ = 0;
    uint64_t callsAtStart_ = 0;
    uint64_t wallAtStart_ = 0;      ///< for occupancy: elapsed time across the whole measurement
    uint64_t threadCpuAtStart_ = 0; ///< and how much of it this thread was running
    base::CpuTime systemCpuAtStart_{}; ///< and what the rest of the machine was doing meanwhile
    double allocationsPerCall_ = 0.0;
    double occupancy_ = 1.0;
    double machineLoad_ = -1.0;
    bool allocationsMeasured_ = false;
};

/// Prevents the optimiser from discarding a computed value.
template <class T>
inline void doNotOptimize(const T& value) noexcept {
    const volatile T* sink = &value;
    static_cast<void>(*sink);
}

using BenchFunction = void (*)(State& state);

struct BenchCase {
    const char* name;
    const char* file;
    int line;
    BenchFunction function;
    BenchCase* next;
};

void registerBench(BenchCase& benchCase) noexcept;

struct Registrar {
    explicit Registrar(BenchCase& benchCase) noexcept { registerBench(benchCase); }
};

/// Runs every registered benchmark. Arguments: --filter <substring>, --json <path>, --min-seconds <s>, --list.
int runAll(int argc, char** argv);

} // namespace keel::bench

#define KEEL_BENCH(identifier)                                                                               \
    static void keelBenchFunction_##identifier(::keel::bench::State& state);                                \
    static ::keel::bench::BenchCase keelBenchCase_##identifier{#identifier, __FILE__, __LINE__,             \
                                                                &keelBenchFunction_##identifier, nullptr};   \
    static ::keel::bench::Registrar keelBenchRegistrar_##identifier{keelBenchCase_##identifier};             \
    static void keelBenchFunction_##identifier([[maybe_unused]] ::keel::bench::State& state)

#define KEEL_BENCH_EXPANDED(identifier) KEEL_BENCH(identifier)
