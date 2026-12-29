// The convolution engine: the partition scheme, exactness against a direct convolution at zero
// latency, bit-identical output under every block plan and worker count, an abandoned job's
// silence and the restart after it, the true-stereo matrix and a response swap, silence for a
// null or mismatched response, a long tail, realtime safety.

#include <keel/base/clock.hpp>
#include <keel/conv/convolver.hpp>
#include <keel/conv/impulse_response.hpp>
#include <keel/conv/scheme.hpp>
#include <keel/rt/realtime.hpp>
#include <keel/rt/scope.hpp>
#include <keel/rt/testing/controlled_worker.hpp>
#include <keel/rt/wake.hpp>
#include <keel/rt/worker_pool.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

using namespace keel;
using keel::base::Frames;
using keel::base::NonRealtime;

namespace {

constexpr double kRate = 48000.0;

/// A deadline no scheduler delay reaches, for a test whose subject is results rather than timing:
/// the audio thread's budget and the workers' barrier both get it, since either one passing
/// abandons a block (docs/TESTING.md, executor suites under load).
constexpr std::uint64_t kNoSchedulerDelayReaches = 60'000'000'000;

std::vector<float> pseudoRandom(std::size_t n, uint32_t seed, float amplitude = 0.5f) {
    std::vector<float> data(n);
    uint32_t state = seed;
    for (float& v : data) {
        state = state * 1664525u + 1013904223u;
        v = amplitude * (static_cast<float>(state >> 8) / 8388608.0f - 1.0f);
    }
    return data;
}

/// A decaying noise response of `taps` frames (a plausible room).
std::vector<float> roomResponse(std::size_t taps, uint32_t seed) {
    std::vector<float> ir = pseudoRandom(taps, seed, 1.0f);
    for (std::size_t i = 0; i < taps; ++i) {
        ir[i] *= static_cast<float>(std::exp(-6.0 * static_cast<double>(i) / static_cast<double>(taps)));
    }
    ir[0] = 1.0f;
    return ir;
}

/// y = x * h in double precision.
std::vector<float> direct(const std::vector<float>& x, const std::vector<float>& h) {
    std::vector<float> y(x.size(), 0.0f);
    for (std::size_t n = 0; n < x.size(); ++n) {
        double sum = 0.0;
        const std::size_t taps = std::min(h.size(), n + 1);
        for (std::size_t m = 0; m < taps; ++m) {
            sum += static_cast<double>(h[m]) * static_cast<double>(x[n - m]);
        }
        y[n] = static_cast<float>(sum);
    }
    return y;
}

float peakOf(const std::vector<float>& a) {
    float peak = 0.0f;
    for (const float v : a) {
        peak = std::fmax(peak, std::fabs(v));
    }
    return peak;
}

float worstDifference(const std::vector<float>& a, const std::vector<float>& b, std::size_t from = 0) {
    float worst = 0.0f;
    for (std::size_t i = from; i < a.size() && i < b.size(); ++i) {
        worst = std::fmax(worst, std::fabs(a[i] - b[i]));
    }
    return worst;
}

std::size_t differences(const std::vector<float>& a, const std::vector<float>& b) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
        n += a[i] != b[i] ? 1u : 0u;
    }
    return n;
}

/// Runs a mono convolver over `input` in blocks of the given sizes (cycling); with a context, as a
/// realtime thread with `workers` and a budget of `budgetNanos` per block.
std::vector<float> runMono(conv::Convolver& engine, const conv::ImpulseResponse* ir, const std::vector<float>& input,
                           const std::vector<Frames>& blocks, rt::WorkerSource* workers = nullptr,
                           rt::RealtimeThreadContext* context = nullptr, std::uint64_t budgetNanos = kNoSchedulerDelayReaches) {
    std::vector<float> output(input.size(), 0.0f);
    engine.reset();
    std::size_t position = 0;
    std::size_t cycle = 0;
    while (position < input.size()) {
        const Frames count = static_cast<Frames>(std::min<std::size_t>(blocks[cycle % blocks.size()], input.size() - position));
        const float* in = input.data() + position;
        float* out = output.data() + position;
        engine.setImpulseResponse(ir);
        if (context != nullptr) {
            rt::RealtimeScope scope(*context);
            engine.process(&in, &out, count, workers, &scope.token(), budgetNanos);
        } else {
            engine.process(&in, &out, count);
        }
        position += count;
        ++cycle;
    }
    return output;
}

/// A worker source that stalls the job it is given, as a host's thread pool would that took a
/// level's tasks and then lost its threads: it marks the level after the push as handed out
/// without running it, and a participant of its own waits inside the job at that level. The
/// audio thread's budget passes and the job is abandoned; the set stays busy until finish()
/// runs the level's tasks (each returns at once, the job being abandoned) and the participant
/// leaves. It helps once. The participant's thread exists before the first block, because
/// dispatch() runs on the audio thread, which may not start one.
class StalledJob final : public rt::WorkerSource {
public:
    explicit StalledJob(const NonRealtime& nrt)
        : context_(nrt, {}), closingContext_(nrt, {}), thread_([this]() { participate(); }) {}
    ~StalledJob() override {
        if (set_ != nullptr && !left_.load(std::memory_order_acquire)) {
            rt::RealtimeScope scope(closingContext_); // a test that stopped early still lets the job go
            finish(scope.token());
        }
        start_.store(true, std::memory_order_release); // a participant never dispatched leaves at once
        thread_.join();
    }
    StalledJob(const StalledJob&) = delete;
    StalledJob& operator=(const StalledJob&) = delete;

    [[nodiscard]] std::uint32_t workerCount() const noexcept override { return 1; }
    [[nodiscard]] bool realtimeReady() const noexcept override { return true; }
    bool dispatch(rt::TaskSet& set, rt::Realtime&) noexcept override {
        if (set_ != nullptr) {
            return false;
        }
        set_ = &set;
        job_ = set.job();
        set.hold(1);
        set.closeLevel(1);
        start_.store(true, std::memory_order_release);
        // Back to the audio thread once the participant is inside the job, so that the set is
        // busy from here until finish().
        const std::uint64_t deadline = base::monotonicNanos() + kNoSchedulerDelayReaches;
        while (set.participants() == 0) {
            if (base::monotonicNanos() > deadline) {
                gateFailed_.store(true, std::memory_order_release);
                break;
            }
            rt::spinPause();
        }
        return true;
    }

    /// The job lets go: the stalled level's tasks run, and the participant leaves the set.
    void finish(rt::Realtime& rt) noexcept {
        if (set_ == nullptr) {
            return;
        }
        for (std::uint32_t i = 0; i < set_->levelSize(1); ++i) {
            set_->runIndexed(1, i, 2, rt);
        }
        if (!rt::testing::waitFor(left_, kNoSchedulerDelayReaches)) {
            gateFailed_.store(true, std::memory_order_release);
        }
    }
    /// The order the test imposes did not happen (a wait for the participant timed out).
    [[nodiscard]] bool gateFailed() const noexcept { return gateFailed_.load(std::memory_order_acquire); }

private:
    void participate() noexcept {
        if (!rt::testing::waitFor(start_, 600'000'000'000) || set_ == nullptr) {
            return;
        }
        {
            rt::RealtimeScope scope(context_);
            static_cast<void>(set_->run(1, scope.token(), base::monotonicNanos() + kNoSchedulerDelayReaches, job_));
        }
        set_->release();
        left_.store(true, std::memory_order_release);
    }

    rt::RealtimeThreadContext context_;        ///< the participant's
    rt::RealtimeThreadContext closingContext_; ///< the destructor's, on the test's thread
    std::atomic<bool> start_{false};
    std::atomic<bool> left_{false};
    std::atomic<bool> gateFailed_{false};
    rt::TaskSet* set_ = nullptr;
    std::uint64_t job_ = 0;
    std::thread thread_;
};

} // namespace

KEEL_TEST(conv_scheme_standard_grows_by_four_with_offsets_at_least_the_size) {
    const conv::Scheme scheme = conv::Scheme::standard(128, 100000);
    KEEL_CHECK(scheme.validate().ok());
    KEEL_CHECK_EQ(scheme.head(), 128u);
    KEEL_REQUIRE(scheme.levelCount() >= 4);
    KEEL_CHECK_EQ(scheme.level(0).size, 128u);
    KEEL_CHECK_EQ(scheme.level(0).offset, 128u);
    KEEL_CHECK_EQ(scheme.level(0).partitions, 3u);
    KEEL_CHECK_EQ(scheme.level(1).size, 512u);
    KEEL_CHECK_EQ(scheme.level(1).offset, 512u);
    KEEL_CHECK_EQ(scheme.level(2).size, 2048u);
    KEEL_CHECK_EQ(scheme.level(2).offset, 2048u);
    for (std::uint32_t k = 0; k < scheme.levelCount(); ++k) {
        KEEL_CHECK(scheme.level(k).offset >= scheme.level(k).size);
        KEEL_CHECK(scheme.level(k).size <= 16384u);
    }
    KEEL_CHECK(scheme.coverage() >= 100000u);
    KEEL_CHECK(scheme == conv::Scheme::standard(128, 100000));
    KEEL_CHECK(scheme != conv::Scheme::standard(64, 100000));
    KEEL_CHECK(!conv::Scheme::standard(100, 1000).validate().ok()); // not a power of two
    const conv::Scheme tiny = conv::Scheme::standard(64, 60);
    KEEL_CHECK_EQ(tiny.levelCount(), 0u); // the head alone covers it
    KEEL_CHECK(tiny.validate().ok());
}

KEEL_TEST(conv_matches_a_direct_convolution_at_zero_latency) {
    const NonRealtime nrt;
    const conv::Scheme scheme = conv::Scheme::standard(64, 6000);
    conv::ImpulseResponse ir;
    KEEL_REQUIRE(ir.configure(nrt, scheme, 1, 1, 5000, kRate).ok());
    const std::vector<float> taps = roomResponse(5000, 3);
    KEEL_REQUIRE(ir.setChannel(nrt, 0, 0, taps).ok());
    KEEL_CHECK_EQ(ir.partitionsUsed(0), 3u);
    conv::Convolver engine;
    KEEL_REQUIRE(engine.prepare(nrt, scheme, 1, 1, 512).ok());
    KEEL_CHECK_EQ(engine.latency(), 0u);
    const std::vector<float> input = pseudoRandom(20000, 11);
    const std::vector<float> expected = direct(input, taps);
    const std::vector<float> output = runMono(engine, &ir, input, {480});
    const float worst = worstDifference(output, expected);
    KEEL_CHECK(worst < 2e-4f * peakOf(expected));
    KEEL_CHECK_NEAR(output[0], input[0], 1e-6f); // zero latency: tap 0 is 1
    engine.setImpulseResponse(&ir);
    KEEL_CHECK_EQ(engine.tail(), 5000u);
    KEEL_CHECK_EQ(engine.stats().silentBlocks, std::uint64_t{0});
}

KEEL_TEST(conv_output_is_identical_under_every_block_plan_and_worker_count) {
    const NonRealtime nrt;
    const conv::Scheme scheme = conv::Scheme::standard(64, 20000);
    conv::ImpulseResponse ir;
    KEEL_REQUIRE(ir.configure(nrt, scheme, 1, 1, 18000, kRate).ok());
    KEEL_REQUIRE(ir.setChannel(nrt, 0, 0, roomResponse(18000, 5)).ok());
    conv::Convolver engine;
    KEEL_REQUIRE(engine.prepare(nrt, scheme, 1, 1, 512).ok());
    const std::vector<float> input = pseudoRandom(30000, 21);
    const std::vector<float> reference = runMono(engine, &ir, input, {512});
    KEEL_CHECK(peakOf(reference) > 0.1f);
    for (const std::vector<Frames>& plan : {std::vector<Frames>{1}, std::vector<Frames>{7}, std::vector<Frames>{97},
                                            std::vector<Frames>{3, 129, 511, 2, 64}}) {
        KEEL_CHECK_EQ(differences(runMono(engine, &ir, input, plan), reference), std::size_t{0});
    }
    // Deadlines no scheduler delay reaches, on both sides, so that no block can be abandoned: this
    // test is about results, and abandonment has a test of its own (below). With a 50 ms budget
    // and the workers' default 500 ms barrier it failed on both Guarded legs of one gate on
    // 2026-10-01, beside another session's job holding about ten cores: one block silent, the rest
    // restarted. Instrumented runs found the same signature by two paths, both the test thread
    // (a normal-priority stand-in for an audio thread) losing the CPU: preempted 50 to 78 ms, it
    // came back past its budget and gave up at the next barrier, where a worker was microseconds
    // from done (192 CPU burners); starved 2.3 to 2.6 s while it held a task, a worker gave up at
    // its barrier (the test process at BelowNormal under 64 burners). No worker wake was lost.
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    for (const std::uint32_t workers : {0u, 1u, 2u, 4u}) {
        rt::WorkerPool pool(nrt);
        rt::WorkerPool::Config config;
        config.workers = workers;
        config.requireRealtime = false;
        config.barrierNanos = kNoSchedulerDelayReaches;
        if (workers > 0) {
            KEEL_REQUIRE(pool.start(nrt, config).ok());
        }
        const std::vector<float> output =
            runMono(engine, &ir, input, {512}, workers > 0 ? &pool : nullptr, &context, kNoSchedulerDelayReaches);
        KEEL_CHECK_EQ(differences(output, reference), std::size_t{0});
        if (workers > 0) {
            KEEL_CHECK(engine.executor().stats().parallelBlocks > 0);
            pool.stop(nrt);
        }
    }
    KEEL_CHECK_EQ(engine.stats().silentBlocks, std::uint64_t{0});
}

KEEL_TEST(conv_an_abandoned_job_is_silent_until_it_lets_go_and_the_tail_restarts) {
    // Block 7's job is stalled by its worker source: it is abandoned when the audio thread's 2 ms
    // budget passes, and block 8 finds the stalled participant still inside it. Both blocks are
    // silent and counted. The job lets go before block 9, which resets the engine, so from there
    // the output is a fresh engine's for the input from block 9 on, sample for sample; before
    // block 7 it is the reference. Nothing waits on the scheduler, only on the stall, so the whole
    // recovery runs the same way under any load.
    const NonRealtime nrt;
    const conv::Scheme scheme = conv::Scheme::standard(64, 20000);
    conv::ImpulseResponse ir;
    KEEL_REQUIRE(ir.configure(nrt, scheme, 1, 1, 18000, kRate).ok());
    KEEL_REQUIRE(ir.setChannel(nrt, 0, 0, roomResponse(18000, 5)).ok());
    conv::Convolver engine;
    KEEL_REQUIRE(engine.prepare(nrt, scheme, 1, 1, 512).ok());
    const std::vector<float> input = pseudoRandom(30000, 21);
    const std::vector<float> reference = runMono(engine, &ir, input, {512});
    constexpr std::size_t kStalled = 7;
    constexpr std::size_t kRestart = kStalled + 2;
    StalledJob stall(nrt);
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    std::vector<float> output(input.size(), 1.0f); // silence has to be written
    engine.reset();
    std::size_t block = 0;
    for (std::size_t position = 0; position < input.size(); position += 512, ++block) {
        const Frames count = static_cast<Frames>(std::min<std::size_t>(512, input.size() - position));
        const float* in = input.data() + position;
        float* out = output.data() + position;
        rt::RealtimeScope scope(context);
        if (block == kRestart) {
            stall.finish(scope.token());
        }
        engine.setImpulseResponse(&ir);
        engine.process(&in, &out, count, block == kStalled ? &stall : nullptr, &scope.token(), 2'000'000);
    }
    KEEL_REQUIRE(!stall.gateFailed());
    KEEL_CHECK_EQ(engine.executor().stats().abandonedBlocks, std::uint64_t{1});
    KEEL_CHECK_EQ(engine.stats().silentBlocks, std::uint64_t{2}); // the abandoned block, and the one the job still held
    KEEL_CHECK_EQ(engine.stats().resets, std::uint64_t{1});
    const std::size_t stalledAt = kStalled * 512;
    const std::size_t restartAt = kRestart * 512;
    KEEL_CHECK_EQ(differences(std::vector<float>(output.begin(), output.begin() + stalledAt),
                              std::vector<float>(reference.begin(), reference.begin() + stalledAt)),
                  std::size_t{0});
    KEEL_CHECK_EQ(peakOf(std::vector<float>(output.begin() + stalledAt, output.begin() + restartAt)), 0.0f);
    conv::Convolver fresh;
    KEEL_REQUIRE(fresh.prepare(nrt, scheme, 1, 1, 512).ok());
    const std::vector<float> restarted = runMono(fresh, &ir, std::vector<float>(input.begin() + restartAt, input.end()), {512});
    const std::vector<float> after(output.begin() + restartAt, output.end());
    KEEL_CHECK_EQ(differences(after, restarted), std::size_t{0});
    KEEL_CHECK(differences(after, std::vector<float>(reference.begin() + restartAt, reference.end())) > 0); // the tail did restart
}

KEEL_TEST(conv_true_stereo_matrix_and_a_response_swap) {
    const NonRealtime nrt;
    const conv::Scheme scheme = conv::Scheme::standard(32, 400);
    // Four impulses at different delays and gains: LL 10 (1.0), LR 20 (0.5), RL 30 (0.25), RR 40 (0.125).
    auto impulse = [](std::size_t delay, float gain) {
        std::vector<float> taps(300, 0.0f);
        taps[delay] = gain;
        return taps;
    };
    conv::ImpulseResponse ir;
    KEEL_REQUIRE(ir.configure(nrt, scheme, 2, 2, 300, kRate).ok());
    KEEL_REQUIRE(ir.setChannel(nrt, 0, 0, impulse(10, 1.0f)).ok());
    KEEL_REQUIRE(ir.setChannel(nrt, 0, 1, impulse(20, 0.5f)).ok());
    KEEL_REQUIRE(ir.setChannel(nrt, 1, 0, impulse(30, 0.25f)).ok());
    KEEL_REQUIRE(ir.setChannel(nrt, 1, 1, impulse(40, 0.125f)).ok());
    conv::Convolver engine;
    KEEL_REQUIRE(engine.prepare(nrt, scheme, 2, 2, 256).ok());
    const std::vector<float> left = pseudoRandom(4000, 31);
    const std::vector<float> right = pseudoRandom(4000, 32);
    std::vector<float> outLeft(4000, 0.0f);
    std::vector<float> outRight(4000, 0.0f);
    for (std::size_t position = 0; position < 4000; position += 200) {
        const float* in[2] = {left.data() + position, right.data() + position};
        float* out[2] = {outLeft.data() + position, outRight.data() + position};
        engine.setImpulseResponse(&ir);
        engine.process(in, out, 200);
    }
    float worst = 0.0f;
    for (std::size_t n = 40; n < 4000; ++n) {
        worst = std::fmax(worst, std::fabs(outLeft[n] - (left[n - 10] + 0.25f * right[n - 30])));
        worst = std::fmax(worst, std::fabs(outRight[n] - (0.5f * left[n - 20] + 0.125f * right[n - 40])));
    }
    KEEL_CHECK(worst < 1e-5f);
    // Swapping the response mid-stream applies the new one to the whole input history: the head
    // switches at once and every level within one of its chunks (a level writes its contribution
    // up to `offset` frames ahead, here at most 128), so from the swap plus the largest write-ahead
    // on, the output equals a fresh run with the new response.
    conv::ImpulseResponse other;
    KEEL_REQUIRE(other.configure(nrt, scheme, 2, 2, 300, kRate).ok());
    KEEL_REQUIRE(other.setChannel(nrt, 0, 0, impulse(100, 0.75f)).ok());
    KEEL_REQUIRE(other.setChannel(nrt, 0, 1, impulse(0, 0.0f)).ok());
    KEEL_REQUIRE(other.setChannel(nrt, 1, 0, impulse(0, 0.0f)).ok());
    KEEL_REQUIRE(other.setChannel(nrt, 1, 1, impulse(200, 0.5f)).ok());
    engine.reset();
    for (std::size_t position = 0; position < 4000; position += 200) {
        const float* in[2] = {left.data() + position, right.data() + position};
        float* out[2] = {outLeft.data() + position, outRight.data() + position};
        engine.setImpulseResponse(position < 2000 ? &ir : &other);
        engine.process(in, out, 200);
    }
    worst = 0.0f;
    for (std::size_t n = 2000 + 256; n < 4000; ++n) {
        worst = std::fmax(worst, std::fabs(outLeft[n] - 0.75f * left[n - 100]));
        worst = std::fmax(worst, std::fabs(outRight[n] - 0.5f * right[n - 200]));
    }
    KEEL_CHECK(worst < 1e-5f);
}

KEEL_TEST(conv_null_or_mismatched_responses_are_silent_and_process_is_realtime_safe) {
    const NonRealtime nrt;
    const conv::Scheme scheme = conv::Scheme::standard(64, 2000);
    conv::Convolver engine;
    KEEL_REQUIRE(engine.prepare(nrt, scheme, 1, 1, 256).ok());
    const std::vector<float> input = pseudoRandom(1024, 41);
    std::vector<float> output(1024, 1.0f);
    const float* in = input.data();
    float* out = output.data();
    engine.setImpulseResponse(nullptr);
    engine.process(&in, &out, 256);
    KEEL_CHECK_EQ(peakOf(std::vector<float>(output.begin(), output.begin() + 256)), 0.0f);
    KEEL_CHECK_EQ(engine.stats().silentBlocks, std::uint64_t{1});
    conv::ImpulseResponse wrong;
    KEEL_REQUIRE(wrong.configure(nrt, conv::Scheme::standard(128, 2000), 1, 1, 1000, kRate).ok());
    engine.setImpulseResponse(&wrong);
    KEEL_CHECK_EQ(engine.impulseResponse(), nullptr);
    KEEL_CHECK_EQ(engine.stats().mismatches, std::uint64_t{1});
    conv::ImpulseResponse stereo;
    KEEL_REQUIRE(stereo.configure(nrt, scheme, 2, 2, 1000, kRate).ok());
    engine.setImpulseResponse(&stereo);
    KEEL_CHECK_EQ(engine.stats().mismatches, std::uint64_t{2});
    conv::ImpulseResponse ir;
    KEEL_REQUIRE(ir.configure(nrt, scheme, 1, 1, 1500, kRate).ok());
    KEEL_REQUIRE(ir.setChannel(nrt, 0, 0, roomResponse(1500, 9)).ok());
    engine.setImpulseResponse(&ir);
    KEEL_CHECK_EQ(engine.impulseResponse(), &ir);
    rt::RealtimeThreadContext context(nrt, rt::RealtimeThreadContext::Config{});
    KEEL_CHECK_REALTIME_SAFE("convolver block", [&]() noexcept {
        rt::RealtimeScope scope(context);
        engine.process(&in, &out, 256, nullptr, &scope.token(), 10'000'000);
    });
    KEEL_CHECK(peakOf(std::vector<float>(output.begin(), output.begin() + 256)) > 0.0f);
}

KEEL_TEST(conv_a_response_taken_away_is_silence_at_once_and_a_fresh_start_when_one_returns) {
    // The header's "null or a mismatched scheme ... means silence", held where it matters: after
    // sound, with a tail in every ring. Until 2026-11-11 a block without a response added the rings
    // it no longer wrote to, and replayed the last tail a ring's length at a time for as long as the
    // response stayed away (found by reading, in the framework review of that date).
    const NonRealtime nrt;
    constexpr std::size_t taps = 6000;
    const conv::Scheme scheme = conv::Scheme::standard(64, taps);
    KEEL_CHECK(scheme.levelCount() >= 2);
    conv::ImpulseResponse ir;
    KEEL_REQUIRE(ir.configure(nrt, scheme, 1, 1, taps, kRate).ok());
    KEEL_REQUIRE(ir.setChannel(nrt, 0, 0, roomResponse(taps, 5)).ok());
    conv::ImpulseResponse wrong;
    KEEL_REQUIRE(wrong.configure(nrt, conv::Scheme::standard(128, taps), 1, 1, taps, kRate).ok());
    conv::Convolver engine;
    KEEL_REQUIRE(engine.prepare(nrt, scheme, 1, 1, 256).ok());
    constexpr Frames kBlock = 256;
    const auto run = [&](conv::Convolver& on, const conv::ImpulseResponse* response, const std::vector<float>& input) {
        std::vector<float> output(input.size(), 1.0f);
        for (std::size_t at = 0; at < input.size(); at += kBlock) {
            const float* in = input.data() + at;
            float* out = output.data() + at;
            on.setImpulseResponse(response);
            on.process(&in, &out, kBlock);
        }
        return output;
    };
    // Sound, with a tail still to come.
    const std::vector<float> before = pseudoRandom(16 * kBlock, 11);
    KEEL_CHECK(peakOf(run(engine, &ir, before)) > 0.1f);
    KEEL_CHECK_EQ(engine.stats().silentBlocks, std::uint64_t{0});
    // The response goes: exact zeros from the first block, for far longer than any ring is long,
    // although the input goes on. First taken away, then replaced by one of another scheme.
    const std::vector<float> during = pseudoRandom(128 * kBlock, 12);
    const std::vector<float> silent = run(engine, nullptr, during);
    const float peakWithout = peakOf(silent);
    const std::vector<float> refused = run(engine, &wrong, during);
    const float peakRefused = peakOf(refused);
    std::printf("    %zu frames without a response peak at %g; %zu with a refused one at %g\n", silent.size(),
                static_cast<double>(peakWithout), refused.size(), static_cast<double>(peakRefused));
    KEEL_CHECK_EQ(peakWithout, 0.0f);
    KEEL_CHECK_EQ(peakRefused, 0.0f);
    KEEL_CHECK_EQ(engine.stats().silentBlocks, std::uint64_t{256});
    KEEL_CHECK_EQ(engine.stats().mismatches, std::uint64_t{128});
    KEEL_CHECK_EQ(engine.stats().resets, std::uint64_t{0}); // nothing is reset while there is nothing to play
    // The response returns: the output is that of an engine that never heard anything before, bit
    // for bit - no tail of the input from before the gap, none of what was fed in during it.
    const std::vector<float> after = pseudoRandom(64 * kBlock, 13);
    const std::vector<float> resumed = run(engine, &ir, after);
    conv::Convolver fresh;
    KEEL_REQUIRE(fresh.prepare(nrt, scheme, 1, 1, 256).ok());
    const std::vector<float> reference = run(fresh, &ir, after);
    KEEL_CHECK_EQ(differences(resumed, reference), std::size_t{0});
    KEEL_CHECK(peakOf(resumed) > 0.1f);
    KEEL_CHECK_EQ(engine.stats().resets, std::uint64_t{1});
    // A fresh engine told it has no response has nothing to start afresh: no reset is counted.
    conv::Convolver idle;
    KEEL_REQUIRE(idle.prepare(nrt, scheme, 1, 1, 256).ok());
    KEEL_CHECK_EQ(peakOf(run(idle, nullptr, before)), 0.0f);
    KEEL_CHECK_EQ(differences(run(idle, &ir, after), reference), std::size_t{0});
    KEEL_CHECK_EQ(idle.stats().resets, std::uint64_t{0});
}

KEEL_TEST(conv_long_response_reproduces_itself_from_an_impulse) {
    const NonRealtime nrt;
    constexpr std::size_t taps = 60000;
    const conv::Scheme scheme = conv::Scheme::standard(128, taps);
    KEEL_CHECK(scheme.levelCount() >= 4);
    conv::ImpulseResponse ir;
    KEEL_REQUIRE(ir.configure(nrt, scheme, 1, 1, taps, kRate).ok());
    const std::vector<float> response = roomResponse(taps, 77);
    KEEL_REQUIRE(ir.setChannel(nrt, 0, 0, response).ok());
    conv::Convolver engine;
    KEEL_REQUIRE(engine.prepare(nrt, scheme, 1, 1, 512).ok());
    std::vector<float> input(taps + 1024, 0.0f);
    input[0] = 1.0f;
    const std::vector<float> output = runMono(engine, &ir, input, {512});
    float worst = 0.0f;
    for (std::size_t n = 0; n < taps; ++n) {
        worst = std::fmax(worst, std::fabs(output[n] - response[n]));
    }
    KEEL_CHECK(worst < 1e-4f);
    KEEL_CHECK(peakOf(std::vector<float>(output.begin() + taps, output.end())) < 1e-6f); // nothing beyond the tail
    KEEL_CHECK_EQ(engine.stats().silentBlocks, std::uint64_t{0});
}
