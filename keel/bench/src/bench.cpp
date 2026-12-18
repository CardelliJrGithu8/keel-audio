#include <keel/bench/bench.hpp>

#include <keel/bench/resume.hpp>
#include <keel/bench/statistics.hpp>

#include <keel/base/clock.hpp>
#include <keel/base/cpu.hpp>
#include <keel/base/platform.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/base/thread.hpp>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <string>
#include <vector>

namespace keel::bench {
namespace {

BenchCase* gHead = nullptr;
uint64_t gPinnedMask = 0; ///< the affinity the runner pinned itself to (0: none)
Resume gResume;           ///< the machine's last resume from sleep, read once at start

/// A span as a person says it: seconds under two minutes, minutes under two hours, then hours and minutes.
std::string spoken(double seconds) {
    if (seconds < 120.0) {
        return std::format("{:.0f} s", seconds);
    }
    if (seconds < 7200.0) {
        return std::format("{:.0f} min", seconds / 60.0);
    }
    const auto minutes = static_cast<long long>(seconds / 60.0);
    return std::format("{} h {} min", minutes / 60, minutes % 60);
}

struct Result {
    std::string name;
    uint64_t calls = 0;
    uint32_t samples = 0;
    uint32_t batch = 1;
    double minNs = 0.0;
    double medianNs = 0.0;
    double p90Ns = 0.0;
    double p99Ns = 0.0;
    double maxNs = 0.0;
    double meanNs = 0.0;
    /// The MEDIAN cycles per call, so that it is the same statistic as every nanosecond column
    /// beside it. See `meanCyclesPerCall`: the gap between the two is what a busy machine looks like.
    double cyclesPerCall = 0.0;
    double meanCyclesPerCall = 0.0;
    double occupancy = 1.0; ///< fraction of elapsed time the thread was actually on a core
    double machineLoad = -1.0; ///< and what the whole machine was doing, negative where unreported
    uint64_t frames = 0;
    double sampleRate = 0.0;
    uint64_t items = 0;
    double nsPerFrame = 0.0;
    double nsPerItem = 0.0;
    double budgetPercent = 0.0;
    bool allocationsMeasured = false;
    double allocations = 0.0;
};

Result summarise(const BenchCase& benchCase, const State& state) {
    Result result;
    result.name = benchCase.name;
    // ONE FUNCTION FOR BOTH DISTRIBUTIONS, which is the fix rather than the comment that used to be
    // here. Cycles were a mean and nanoseconds a median, computed nine lines apart and printed as
    // adjacent columns with nothing saying which was which; taking both from distributionOf() means
    // the two cannot drift apart again without somebody editing statistics.hpp, where the reason is
    // written down. A Moment In Time's finding, 2026-09-21.
    const Distribution ns = distributionOf(state.nanosPerCall());
    const Distribution cycles = distributionOf(state.cyclesPerCall());
    result.samples = static_cast<uint32_t>(ns.samples);
    result.batch = state.batch();
    result.calls = state.totalCalls();
    result.minNs = ns.min;
    result.maxNs = ns.max;
    result.medianNs = ns.median;
    result.p90Ns = ns.p90;
    result.p99Ns = ns.p99;
    result.meanNs = ns.mean;
    result.cyclesPerCall = cycles.median;
    result.meanCyclesPerCall = cycles.mean;
    result.frames = state.frames();
    result.sampleRate = state.sampleRate();
    result.items = state.items();
    if (result.frames != 0) {
        result.nsPerFrame = result.medianNs / static_cast<double>(result.frames);
        if (result.sampleRate > 0.0) {
            const double budgetNs = static_cast<double>(result.frames) / result.sampleRate * 1.0e9;
            result.budgetPercent = result.medianNs / budgetNs * 100.0;
        }
    }
    if (result.items != 0) {
        result.nsPerItem = result.medianNs / static_cast<double>(result.items);
    }
    result.occupancy = state.occupancy();
    result.machineLoad = state.machineLoad();
    result.allocationsMeasured = state.allocationsMeasured();
    result.allocations = state.allocationsPerCall();
    return result;
}

std::string jsonEscape(const std::string& text) {
    std::string out;
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    return out;
}

const char* compilerName() noexcept {
#if KEEL_COMPILER_CLANG
    return "clang";
#elif KEEL_COMPILER_MSVC
    return "msvc";
#else
    return "gcc";
#endif
}

const char* configurationName() noexcept {
#if KEEL_GUARDED
    return "Guarded";
#elif defined(NDEBUG)
    return "Release";
#else
    return "Debug";
#endif
}

bool writeJson(const char* path, const std::vector<Result>& results) {
    std::FILE* file = std::fopen(path, "wb");
    if (file == nullptr) {
        return false;
    }
    const base::CpuFeatures& cpu = base::cpu();
    const auto now = std::chrono::system_clock::now();
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
    std::string text = std::format(
        "{{\n  \"keel_bench\": 1,\n  \"timestamp\": {},\n  \"compiler\": \"{}\",\n  \"configuration\": \"{}\",\n"
        "  \"cpu\": {{ \"vendor\": \"{}\", \"logical_cores\": {}, \"avx2\": {}, \"fma\": {}, \"avx512f\": {}, \"neon\": {} }},\n"
        "  \"pinned_mask\": \"{:#x}\",\n"
        "  \"resumed\": {{ \"known\": {}, \"slept_seconds\": {:.1f}, \"seconds_ago\": {:.1f} }},\n"
        "  \"results\": [\n",
        static_cast<long long>(seconds), compilerName(), configurationName(), jsonEscape(cpu.vendor), cpu.logicalCores,
        cpu.avx2 ? "true" : "false", cpu.fma ? "true" : "false", cpu.avx512f ? "true" : "false",
        cpu.neon ? "true" : "false", gPinnedMask, gResume.known ? "true" : "false", gResume.sleptSeconds, gResume.secondsAgo);
    for (std::size_t i = 0; i < results.size(); ++i) {
        const Result& r = results[i];
        text += std::format(
            "    {{ \"name\": \"{}\", \"calls\": {}, \"samples\": {}, \"batch\": {}, \"min_ns\": {:.2f}, \"median_ns\": {:.2f}, "
            "\"p90_ns\": {:.2f}, \"p99_ns\": {:.2f}, \"max_ns\": {:.2f}, \"mean_ns\": {:.2f}, "
            "\"cycles_median\": {:.1f}, \"cycles_mean\": {:.1f}, \"occupancy\": {:.3f}, \"machine_load\": {:.3f}, "
            "\"frames\": {}, \"sample_rate\": {:.1f}, \"items\": {}, \"ns_per_frame\": {:.4f}, \"ns_per_item\": {:.4f}, "
            "\"budget_percent\": {:.5f}, \"allocations\": {} }}{}\n",
            jsonEscape(r.name), r.calls, r.samples, r.batch, r.minNs, r.medianNs, r.p90Ns, r.p99Ns, r.maxNs, r.meanNs,
            r.cyclesPerCall, r.meanCyclesPerCall, r.occupancy, r.machineLoad, r.frames, r.sampleRate, r.items,
            r.nsPerFrame, r.nsPerItem, r.budgetPercent,
            r.allocationsMeasured ? std::format("{:.3f}", r.allocations) : std::string("null"),
            i + 1 < results.size() ? "," : "");
    }
    text += "  ]\n}\n";
    const bool ok = std::fwrite(text.data(), 1, text.size(), file) == text.size();
    std::fclose(file);
    return ok;
}

} // namespace

void registerBench(BenchCase& benchCase) noexcept {
    benchCase.next = gHead;
    gHead = &benchCase;
}

void State::reserveSamples() {
    nanos_.reserve(options_.maxSamples);
    cycles_.reserve(options_.maxSamples);
}

void State::beginMeasurement() noexcept {
    nanos_.clear();
    cycles_.clear();
    totalNanos_ = 0;
    totalCalls_ = 0;
    callsAtStart_ = 0;
    allocationsMeasured_ = base::guard::isCompiledIn();
    allocationsAtStart_ = base::guard::allocationCount();
    wallAtStart_ = base::monotonicNanos();
    threadCpuAtStart_ = base::threadCpuNanos();
    systemCpuAtStart_ = base::systemCpuTime();
}

bool State::shouldContinue() const noexcept {
    if (nanos_.size() >= options_.maxSamples) {
        return false;
    }
    if (nanos_.size() < options_.minSamples) {
        return true;
    }
    return static_cast<double>(totalNanos_) < options_.minSeconds * 1.0e9;
}

State::Sample State::sampleClocks() const noexcept { return Sample{base::monotonicNanos(), base::cycleCount()}; }

void State::record(const Sample& start) noexcept {
    const Sample end = sampleClocks();
    const uint64_t elapsed = end.nanos - start.nanos;
    const double perCall = static_cast<double>(elapsed) / static_cast<double>(batch_);
    nanos_.push_back(perCall); // capacity reserved in beginMeasurement
    cycles_.push_back(static_cast<double>(end.cycles - start.cycles) / static_cast<double>(batch_));
    totalNanos_ += elapsed;
    totalCalls_ += batch_;
}

void State::endMeasurement() noexcept {
    const uint64_t allocations = base::guard::allocationCount() - allocationsAtStart_;
    // Calibration and warm-up batches are included in the allocation window; they are a small
    // fraction of the calls, so the per-call figure stays accurate for the steady state.
    const uint64_t calibrationCalls = static_cast<uint64_t>(batch_) * (options_.warmupBatches + 1) + (batch_ - 1);
    const uint64_t calls = totalCalls_ + calibrationCalls;
    allocationsPerCall_ = calls == 0 ? 0.0 : static_cast<double>(allocations) / static_cast<double>(calls);
    // Both spans cover the whole measurement, warm-up and harness overhead included, because the
    // question is what fraction of the elapsed time this thread held a core - and the harness's own
    // work is this thread's too.
    const uint64_t wall = base::monotonicNanos() - wallAtStart_;
    const uint64_t cpu = base::threadCpuNanos() - threadCpuAtStart_;
    occupancy_ = wall == 0 ? 1.0 : static_cast<double>(cpu) / static_cast<double>(wall);
    const base::CpuTime systemNow = base::systemCpuTime();
    const uint64_t systemTotal = systemNow.total - systemCpuAtStart_.total;
    const uint64_t systemBusy = systemNow.busy - systemCpuAtStart_.busy;
    machineLoad_ = systemTotal == 0 ? -1.0 : static_cast<double>(systemBusy) / static_cast<double>(systemTotal);
}

int runAll(int argc, char** argv) {
    const char* filter = nullptr;
    const char* jsonPath = nullptr;
    Options options;
    bool list = false;
    bool pin = true;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--filter") == 0 && i + 1 < argc) {
            filter = argv[++i];
        } else if (std::strcmp(argv[i], "--json") == 0 && i + 1 < argc) {
            jsonPath = argv[++i];
        } else if (std::strcmp(argv[i], "--min-seconds") == 0 && i + 1 < argc) {
            options.minSeconds = std::atof(argv[++i]);
        } else if (std::strcmp(argv[i], "--list") == 0) {
            list = true;
        } else if (std::strcmp(argv[i], "--no-pin") == 0) {
            pin = false;
        } else if (std::strcmp(argv[i], "--help") == 0) {
            std::printf("usage: %s [--filter <substring>] [--json <path>] [--min-seconds <s>] [--list] [--no-pin]\n", argv[0]);
            return 0;
        }
    }

    std::vector<BenchCase*> cases;
    for (BenchCase* c = gHead; c != nullptr; c = c->next) {
        cases.push_back(c);
    }
    std::sort(cases.begin(), cases.end(),
              [](const BenchCase* a, const BenchCase* b) { return std::strcmp(a->name, b->name) < 0; });
    if (list) {
        for (const BenchCase* c : cases) {
            std::printf("%s\n", c->name);
        }
        return 0;
    }

    // A hybrid CPU's scheduler moves a busy thread between core kinds at will (MMCSS does not
    // stop it), and a kernel can run several times slower on an efficiency core: measure on the
    // performance cores unless told otherwise.
    if (pin) {
        const base::NonRealtime nrt;
        const uint64_t mask = base::performanceCoreMask(nrt);
        const uint32_t logical = base::hardwareThreadCount();
        if (mask != 0 && static_cast<uint32_t>(std::popcount(mask)) < logical &&
            base::setCurrentThreadAffinity(nrt, mask).ok()) {
            gPinnedMask = mask;
            std::printf("pinned to the %d performance-core logical processors of %u (mask %#llx); --no-pin lifts it\n",
                        std::popcount(mask), logical, static_cast<unsigned long long>(mask));
        }
    }
    // HOW LONG AGO THE MACHINE WOKE (backlog row 102, UnReal Reverb's ask). A run soon after a long sleep
    // reads slow while the machine catches up - their canary read 3.4 ns 48 minutes after a four-hour
    // battery sleep - and nothing else in this output could say so. Printed on every run, and marked under
    // an hour, because the one measured case was 48 minutes after waking and nothing measured says how
    // much sooner, or later, is safe: the mark is a prompt to look at the canary, not a verdict.
    gResume = lastResume();
    if (gResume.known) {
        std::printf("the machine resumed from a %s sleep %s ago%s\n", spoken(gResume.sleptSeconds).c_str(),
                    spoken(gResume.secondsAgo).c_str(),
                    gResume.secondsAgo < 3600.0 ? "; under an hour: read the spsc canary before trusting this run" : "");
    } else {
#if defined(_WIN32)
        std::printf("no resume from sleep in the System log\n");
#else
        std::printf("the last resume from sleep is not read on this platform\n");
#endif
    }
    // "cycles" is now the MEDIAN, like every other column, and "busy" is the mean divided by it -
    // 1.0 on a quiet machine, and larger the more the run met contention, because a mean carries the
    // outliers a median rejects. That column is free: it is the difference between two numbers the
    // runner already had, and it is the "was this machine busy" indicator neither of two sessions
    // had when they needed it today.
    // THE `cycles` COLUMN IS GONE FROM THE TABLE and the machine's own load takes its place. The
    // cycle counter is the TSC, which ticks at a fixed rate and not at the core's, so cycles per call
    // is the wall time in another unit - a constant multiple of the nanoseconds printed beside it,
    // carrying nothing the median does not already say. UnReal Reverb read 71,431.3 cycles against
    // 29,526.10 ns and recovered exactly this machine's 2.419 GHz TSC rate, and took a throughput
    // figure for a latency one partly because the column looked like core cycles. Both figures stay
    // in the JSON for anyone who wants ticks.
    //
    // THREE COLUMNS, THREE DIFFERENT QUESTIONS, and only the last of them can say a number is worth
    // keeping: `busy` is whether the interference was uneven, `onCPU` is whether this thread held a
    // core, and `load` is what the whole machine was doing. The first two were measured failing on
    // 2026-09-21 - 1.0x on a run 73 % too high, and 100 % occupancy on a run 46 % too high with the
    // load sitting on the other half of the processor.
    // The p99 cell carries a '*' when the row has too few samples for a 99th percentile
    // (formatP99Cell, statistics.hpp), and one line under the table says what the mark means. The
    // header's trailing space lines "p99 ns" up with the digits rather than with the mark. The column
    // is 11 wide, one more than the others, so the mark fits beside a p99 of up to 1e8 ns.
    std::printf("%-44s %10s %11s %6s %6s %6s %9s %9s %8s %7s\n", "benchmark", "median ns", "p99 ns ", "busy", "onCPU",
                "load", "ns/frame", "budget %", "allocs", "batch");
    std::vector<Result> results;
    std::uint32_t contended = 0;
    std::uint32_t loaded = 0;
    std::uint32_t underpowered = 0;
    for (BenchCase* c : cases) {
        if (filter != nullptr && std::strstr(c->name, filter) == nullptr) {
            continue;
        }
        State state;
        state.setOptions(options);
        c->function(state);
        if (state.totalCalls() == 0) {
            continue; // the benchmark skipped itself (unsupported target)
        }
        Result result = summarise(*c, state);
        const std::string allocs = result.allocationsMeasured ? std::format("{:.2f}", result.allocations) : "n/a";
        const double busy = result.cyclesPerCall > 0.0 ? result.meanCyclesPerCall / result.cyclesPerCall : 1.0;
        if (busy >= kBusyRatio) {
            ++contended;
        }
        if (result.machineLoad > kQuietLoad) {
            ++loaded;
        }
        const std::string load =
            result.machineLoad < 0.0 ? std::string("n/a") : std::format("{:.0f}%", result.machineLoad * 100.0);
        if (tailUnderpowered(result.samples, 0.99)) {
            ++underpowered;
        }
        const std::string p99 = formatP99Cell(result.p99Ns, result.samples);
        std::printf("%-44s %10.1f %11s %5.1fx %5.0f%% %6s %9.4f %9.5f %8s %7u\n", result.name.c_str(),
                    result.medianNs, p99.c_str(), busy, std::min(result.occupancy, 1.0) * 100.0, load.c_str(),
                    result.nsPerFrame, result.budgetPercent, allocs.c_str(), result.batch);
        std::fflush(stdout);
        results.push_back(std::move(result));
    }
    if (contended > 0) {
        // Said once, at the end, where the person reading the table is: a number measured while the
        // machine was doing something else is not comparable with one that was not, and this is a run
        // to take again rather than a result to write down.
        // The narrow true statement, and it is narrow on purpose. The first wording said "this
        // machine was doing something else while they ran", which reads as though 1.0x meant it was
        // not - and a session filtering on that kept a row taken at 100 % load and four times too
        // high (A Moment In Time, 2026-09-21). `busy` sees UNEVEN interference. Interference that
        // slows every call alike leaves it at 1.0 with every number in the row still wrong, which is
        // what `onCPU` is for.
        std::printf("\n%u benchmark(s) had some calls much slower than the rest (busy >= %.1fx).\n", contended,
                    kBusyRatio);
    }
    if (underpowered > 0) {
        // Worded for the failing side only (formatP99Footnote, statistics.hpp). 299 samples do not
        // certify a p99: they make it 95 % likely that the set holds one value above the true 99th
        // percentile, and the cell is still a point estimate. The JSON already carries every row's
        // `samples`, so it needs no flag of its own.
        std::printf("\n%s\n", formatP99Footnote(underpowered).c_str());
    }
    if (loaded > 0) {
        std::printf("\n%u benchmark(s) ran while this machine was more than %.0f%% busy, so their timings are not "
                    "comparable with a quiet run. THIS is the column to filter on: `busy` reads 1.0x on runs that "
                    "are uniformly wrong, and `onCPU` reads 100%% when the load is on cores this thread was not "
                    "pinned to. Both were measured doing exactly that on 2026-09-21.\n",
                    loaded, kQuietLoad * 100.0);
    }
    if (jsonPath != nullptr) {
        if (!writeJson(jsonPath, results)) {
            std::fprintf(stderr, "keel bench: cannot write %s\n", jsonPath);
            return 1;
        }
        std::printf("wrote %s\n", jsonPath);
    }
    return 0;
}

} // namespace keel::bench
