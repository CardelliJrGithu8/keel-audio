#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/types.hpp>
#include <keel/conv/impulse_response.hpp>
#include <keel/conv/scheme.hpp>
#include <keel/dsp/fft.hpp>
#include <keel/rt/task_set.hpp>

#include <cstdint>
#include <optional>
#include <vector>

// The convolution engine (docs/CONVOLUTION.md §3): zero-latency partitioned convolution of
// `inputs` channels into `outputs` channels through an impulse response matrix. Per block:
//
//   push     the block's input into the head history and every level's chunk ring; note the
//            chunks that complete inside the block (absolute positions, so every block plan
//            sees the same chunks)
//   level k  for each completed chunk: transform the last 2 * size input samples, push the
//            spectrum into the level's frequency-domain delay line, multiply-accumulate the
//            delay line against the partition spectra of every (input, output) pair, inverse
//            transform, and write the chunk's contribution into the level's output ring at
//            its absolute position (offset frames after the chunk)
//   head     the direct convolution of the first `head` taps (a forward dot product per frame)
//   reduce   the head plus every level's ring, in level order, into the staged output
//
// The tasks form one rt::TaskSet (push before the level and head tasks, reduce after them) run
// through an rt::Executor (docs/MULTICORE.md): with workers the levels run in parallel, the
// sums are the same for any worker count, and the host output is written only from the staged
// copy after the job completed. A block whose job was abandoned or skipped is silent and the
// engine resets itself at the next block it can (the tail restarts). Without a realtime token
// the same tasks run in sequence on the calling thread.
//
// The impulse response is set per block (a pointer the product keeps alive for the block, from
// an rt::Handoff); null or a mismatched scheme or channel count means silence, counted: exact
// zeros from the first such block, whatever tail was sounding. The engine then starts afresh at the
// first block that has a response again, so neither the input from before the gap nor what was fed
// in during it sounds afterwards (one reset, counted).

namespace keel::conv {

class Convolver {
public:
    struct Stats {
        std::uint64_t blocks = 0;
        std::uint64_t silentBlocks = 0; ///< abandoned or skipped jobs, and blocks without a usable response
        std::uint64_t mismatches = 0;   ///< responses refused for their scheme or channel count
        std::uint64_t resets = 0;       ///< self-resets: after a failed job, and at the first response after a time without one
    };

    [[nodiscard]] base::Status prepare(const base::NonRealtime& nrt, const Scheme& scheme, std::uint32_t inputs,
                                       std::uint32_t outputs, base::Frames maxFrames);
    /// Clears every history, delay line and ring. Realtime-safe; not while a job runs.
    void reset() noexcept;
    void release() noexcept;

    /// The response for the block (or null). Realtime-safe.
    void setImpulseResponse(const ImpulseResponse* response) noexcept;
    [[nodiscard]] const ImpulseResponse* impulseResponse() const noexcept { return ir_; }

    /// Convolves `frames` samples of every input into every output (fully overwritten).
    /// `workers` and `rt` may be null (serial, on the calling thread).
    void process(const float* const* in, float* const* out, base::Frames frames, rt::WorkerSource* workers = nullptr,
                 rt::Realtime* rt = nullptr, std::uint64_t budgetNanos = 0) noexcept;

    [[nodiscard]] bool isPrepared() const noexcept { return prepared_; }
    [[nodiscard]] const Scheme& scheme() const noexcept { return scheme_; }
    [[nodiscard]] std::uint32_t inputs() const noexcept { return inputs_; }
    [[nodiscard]] std::uint32_t outputs() const noexcept { return outputs_; }
    [[nodiscard]] base::Frames maxFrames() const noexcept { return maxFrames_; }
    [[nodiscard]] base::Frames latency() const noexcept { return 0; }
    /// Frames the response still sounds after its input stops: its length.
    [[nodiscard]] std::uint32_t tail() const noexcept { return ir_ != nullptr ? ir_->length() : 0; }
    [[nodiscard]] std::uint64_t position() const noexcept { return position_; }
    [[nodiscard]] const Stats& stats() const noexcept { return stats_; }
    [[nodiscard]] const rt::Executor& executor() const noexcept { return executor_; }
    [[nodiscard]] std::uint32_t taskCount() const noexcept { return static_cast<std::uint32_t>(levels_.size()) + 3; }

private:
    struct LevelState {
        std::uint32_t size = 0;
        std::uint32_t offset = 0;
        std::uint32_t partitions = 0;
        std::vector<float> chunkRings; ///< inputs x (chunkMask + 1)
        std::uint32_t chunkMask = 0;
        std::vector<dsp::Complex> delayLine; ///< inputs x partitions x (size + 1)
        std::uint32_t writeSlot = 0;
        std::vector<float> outRings; ///< outputs x (outMask + 1)
        std::uint32_t outMask = 0;
        std::vector<std::uint32_t> completions; ///< offsets inside the block at which chunks complete
        std::uint32_t completionCount = 0;
        std::optional<dsp::RealFft> fft;
        std::vector<float> window;             ///< 2 * size
        std::vector<dsp::Complex> spectrum;    ///< size + 1
        std::vector<dsp::Complex> accumulator; ///< size + 1
        std::vector<float> timeOut;            ///< 2 * size
    };

    static void runTask(void* context, std::uint32_t task, std::uint32_t worker, rt::Realtime& rt) noexcept;
    void runTaskBody(std::uint32_t task) noexcept;
    void pushInput() noexcept;
    void runLevel(std::uint32_t level) noexcept;
    void runHead() noexcept;
    void reduce() noexcept;
    void writeSilence(float* const* out, base::Frames frames) const noexcept;

    Scheme scheme_{};
    std::uint32_t inputs_ = 0;
    std::uint32_t outputs_ = 0;
    base::Frames maxFrames_ = 0;
    bool prepared_ = false;
    bool needsReset_ = false;
    std::vector<LevelState> levels_;
    std::vector<float> headRings_;  ///< inputs x (headMask_ + 1)
    std::uint32_t headMask_ = 0;
    std::vector<float> headLinear_; ///< inputs x (head + maxFrames)
    std::vector<float> headOut_;    ///< outputs x maxFrames
    std::vector<float> stagedIn_;   ///< inputs x maxFrames
    std::vector<float> stagedOut_;  ///< outputs x maxFrames
    std::uint64_t position_ = 0;    ///< input frames pushed since reset()
    base::Frames jobFrames_ = 0;
    const ImpulseResponse* ir_ = nullptr;
    const ImpulseResponse* jobIr_ = nullptr;
    rt::TaskSet tasks_;
    rt::Executor executor_;
    std::vector<rt::TaskEdge> edges_;
    Stats stats_{};
};

} // namespace keel::conv
