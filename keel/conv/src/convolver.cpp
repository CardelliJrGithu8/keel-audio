#include <keel/conv/convolver.hpp>

#include <keel/base/assert.hpp>
#include <keel/dsp/detail/fft_kernels.hpp>

#include <algorithm>
#include <cstring>

namespace keel::conv {
namespace {

[[nodiscard]] std::uint32_t powerOfTwoAtLeast(std::uint64_t value) noexcept {
    std::uint64_t size = 16;
    while (size < value) {
        size <<= 1;
    }
    return static_cast<std::uint32_t>(size);
}

constexpr std::uint32_t kPushTask = 0;

} // namespace

base::Status Convolver::prepare(const base::NonRealtime& nrt, const Scheme& scheme, std::uint32_t inputs,
                                std::uint32_t outputs, base::Frames maxFrames) {
    release();
    const base::Status valid = scheme.validate();
    if (!valid.ok()) {
        return valid;
    }
    if (inputs == 0 || outputs == 0 || inputs > 64 || outputs > 64 || maxFrames == 0) {
        return base::baseError(base::BaseError::InvalidArgument, "Convolver: channels 1..64, maxFrames > 0");
    }
    scheme_ = scheme;
    inputs_ = inputs;
    outputs_ = outputs;
    maxFrames_ = maxFrames;
    const std::uint32_t head = scheme.head();
    headMask_ = powerOfTwoAtLeast(static_cast<std::uint64_t>(head) + 2 * static_cast<std::uint64_t>(maxFrames)) - 1;
    headRings_.assign(static_cast<std::size_t>(inputs) * (headMask_ + 1), 0.0f);
    headLinear_.assign(static_cast<std::size_t>(inputs) * (head + maxFrames), 0.0f);
    headOut_.assign(static_cast<std::size_t>(outputs) * maxFrames, 0.0f);
    stagedIn_.assign(static_cast<std::size_t>(inputs) * maxFrames, 0.0f);
    stagedOut_.assign(static_cast<std::size_t>(outputs) * maxFrames, 0.0f);
    levels_.clear();
    levels_.resize(scheme.levelCount());
    for (std::uint32_t k = 0; k < scheme.levelCount(); ++k) {
        const Level& level = scheme.level(k);
        LevelState& state = levels_[k];
        state.size = level.size;
        state.offset = level.offset;
        state.partitions = level.partitions;
        state.chunkMask = powerOfTwoAtLeast(2ull * level.size + maxFrames) - 1;
        state.chunkRings.assign(static_cast<std::size_t>(inputs) * (state.chunkMask + 1), 0.0f);
        state.delayLine.assign(static_cast<std::size_t>(inputs) * level.partitions * (level.size + 1), dsp::Complex{});
        state.outMask = powerOfTwoAtLeast(static_cast<std::uint64_t>(level.offset) + level.size + 2ull * maxFrames) - 1;
        state.outRings.assign(static_cast<std::size_t>(outputs) * (state.outMask + 1), 0.0f);
        state.completions.assign(maxFrames / level.size + 2, 0);
        state.fft.emplace(nrt, 2 * level.size);
        state.window.assign(2 * static_cast<std::size_t>(level.size), 0.0f);
        state.spectrum.assign(static_cast<std::size_t>(level.size) + 1, dsp::Complex{});
        state.accumulator.assign(static_cast<std::size_t>(level.size) + 1, dsp::Complex{});
        state.timeOut.assign(2 * static_cast<std::size_t>(level.size), 0.0f);
    }
    // The task graph: push -> every level and the head -> reduce.
    const std::uint32_t levelCount = scheme.levelCount();
    const std::uint32_t headTask = levelCount + 1;
    const std::uint32_t reduceTask = levelCount + 2;
    edges_.clear();
    for (std::uint32_t task = 1; task <= headTask; ++task) {
        edges_.push_back(rt::TaskEdge{kPushTask, task});
        edges_.push_back(rt::TaskEdge{task, reduceTask});
    }
    const base::Status tasks = tasks_.configure(nrt, reduceTask + 1, edges_);
    if (!tasks.ok()) {
        release();
        return tasks;
    }
    prepared_ = true;
    reset();
    return {};
}

void Convolver::reset() noexcept {
    std::fill(headRings_.begin(), headRings_.end(), 0.0f);
    std::fill(headLinear_.begin(), headLinear_.end(), 0.0f);
    std::fill(headOut_.begin(), headOut_.end(), 0.0f);
    std::fill(stagedOut_.begin(), stagedOut_.end(), 0.0f);
    for (LevelState& state : levels_) {
        std::fill(state.chunkRings.begin(), state.chunkRings.end(), 0.0f);
        std::fill(state.delayLine.begin(), state.delayLine.end(), dsp::Complex{});
        std::fill(state.outRings.begin(), state.outRings.end(), 0.0f);
        state.writeSlot = 0;
        state.completionCount = 0;
    }
    position_ = 0;
    needsReset_ = false;
}

void Convolver::release() noexcept {
    prepared_ = false;
    levels_.clear();
    std::vector<float>().swap(headRings_);
    std::vector<float>().swap(headLinear_);
    std::vector<float>().swap(headOut_);
    std::vector<float>().swap(stagedIn_);
    std::vector<float>().swap(stagedOut_);
    position_ = 0;
    ir_ = nullptr;
    jobIr_ = nullptr;
    needsReset_ = false;
}

void Convolver::setImpulseResponse(const ImpulseResponse* response) noexcept {
    if (response != nullptr && (!response->valid() || response->scheme() != scheme_ || response->inputs() != inputs_ ||
                                response->outputs() != outputs_)) {
        ++stats_.mismatches;
        ir_ = nullptr;
        return;
    }
    ir_ = response;
}

void Convolver::writeSilence(float* const* out, base::Frames frames) const noexcept {
    for (std::uint32_t o = 0; o < outputs_; ++o) {
        std::memset(out[o], 0, sizeof(float) * frames);
    }
}

// --- the tasks ------------------------------------------------------------------------------------

void Convolver::pushInput() noexcept {
    const base::Frames frames = jobFrames_;
    const std::uint64_t start = position_;
    for (std::uint32_t i = 0; i < inputs_; ++i) {
        const float* src = stagedIn_.data() + static_cast<std::size_t>(i) * maxFrames_;
        float* headRing = headRings_.data() + static_cast<std::size_t>(i) * (headMask_ + 1);
        for (base::Frames f = 0; f < frames; ++f) {
            headRing[static_cast<std::uint32_t>(start + f) & headMask_] = src[f];
        }
        for (LevelState& state : levels_) {
            float* ring = state.chunkRings.data() + static_cast<std::size_t>(i) * (state.chunkMask + 1);
            for (base::Frames f = 0; f < frames; ++f) {
                ring[static_cast<std::uint32_t>(start + f) & state.chunkMask] = src[f];
            }
        }
    }
    // Chunks complete on the absolute grid: at every multiple of the size in (start, start + frames].
    for (LevelState& state : levels_) {
        state.completionCount = 0;
        const std::uint64_t rem = start % state.size;
        std::uint64_t offset = state.size - rem; // frames until the next grid point
        while (offset <= frames && state.completionCount < state.completions.size()) {
            state.completions[state.completionCount++] = static_cast<std::uint32_t>(offset);
            offset += state.size;
        }
    }
}

void Convolver::runLevel(std::uint32_t level) noexcept {
    LevelState& state = levels_[level];
    const ImpulseResponse* ir = jobIr_;
    if (ir == nullptr || !state.fft.has_value()) {
        return;
    }
    const std::uint32_t size = state.size;
    const std::uint32_t bins = size + 1;
    const std::uint32_t used = std::min(ir->partitionsUsed(level), state.partitions);
    const std::uint32_t spectrumFloats = 2 * bins;
    const dsp::detail::FftKernels& kernels = dsp::detail::fftKernels();
    for (std::uint32_t c = 0; c < state.completionCount; ++c) {
        const std::uint64_t completion = position_ + state.completions[c]; // absolute frame after the chunk
        const std::uint64_t chunkStart = completion - size;
        // Analysis: the last 2 * size samples of every input into the delay line's next slot.
        for (std::uint32_t i = 0; i < inputs_; ++i) {
            const float* ring = state.chunkRings.data() + static_cast<std::size_t>(i) * (state.chunkMask + 1);
            const std::uint64_t windowStart = completion - 2ull * size;
            for (std::uint32_t n = 0; n < 2 * size; ++n) {
                state.window[n] = ring[static_cast<std::uint32_t>(windowStart + n) & state.chunkMask];
            }
            dsp::Complex* slot = state.delayLine.data() + (static_cast<std::size_t>(i) * state.partitions + state.writeSlot) * bins;
            state.fft->forward(state.window, std::span<dsp::Complex>(slot, bins));
        }
        // Synthesis per output: the delay line against the partitions, then the inverse transform.
        for (std::uint32_t o = 0; o < outputs_; ++o) {
            std::fill(state.accumulator.begin(), state.accumulator.end(), dsp::Complex{});
            float* acc = reinterpret_cast<float*>(state.accumulator.data());
            for (std::uint32_t i = 0; i < inputs_; ++i) {
                for (std::uint32_t p = 0; p < used; ++p) {
                    const std::uint32_t slotIndex = (state.writeSlot + state.partitions - p) % state.partitions;
                    const dsp::Complex* slot = state.delayLine.data() + (static_cast<std::size_t>(i) * state.partitions + slotIndex) * bins;
                    kernels.mulAccumulateDup(acc, reinterpret_cast<const float*>(slot), ir->spectrumC(level, i, o, p),
                                             ir->spectrumD(level, i, o, p), spectrumFloats);
                }
            }
            state.fft->inverse(state.accumulator, state.timeOut);
            // The last `size` samples are the linear convolution of the chunk: they belong at
            // chunkStart + offset, `offset - size` frames ahead of the completion (never behind).
            float* ring = state.outRings.data() + static_cast<std::size_t>(o) * (state.outMask + 1);
            const std::uint64_t target = chunkStart + state.offset;
            for (std::uint32_t n = 0; n < size; ++n) {
                ring[static_cast<std::uint32_t>(target + n) & state.outMask] = state.timeOut[size + n];
            }
        }
        state.writeSlot = (state.writeSlot + 1) % state.partitions;
    }
}

void Convolver::runHead() noexcept {
    const base::Frames frames = jobFrames_;
    const std::uint32_t head = scheme_.head();
    const std::size_t linearSpan = static_cast<std::size_t>(head) + maxFrames_;
    const std::uint64_t end = position_ + frames;
    for (std::uint32_t i = 0; i < inputs_; ++i) {
        const float* ring = headRings_.data() + static_cast<std::size_t>(i) * (headMask_ + 1);
        float* linear = headLinear_.data() + static_cast<std::size_t>(i) * linearSpan;
        const std::uint64_t start = end - head - frames; // x[position - head] first
        for (std::uint32_t n = 0; n < head + frames; ++n) {
            linear[n] = ring[static_cast<std::uint32_t>(start + n) & headMask_];
        }
    }
    const ImpulseResponse* ir = jobIr_;
    for (std::uint32_t o = 0; o < outputs_; ++o) {
        float* out = headOut_.data() + static_cast<std::size_t>(o) * maxFrames_;
        std::memset(out, 0, sizeof(float) * frames);
        if (ir == nullptr) {
            continue;
        }
        for (std::uint32_t i = 0; i < inputs_; ++i) {
            const std::span<const float> reversed = ir->headReversed(i, o);
            const float* linear = headLinear_.data() + static_cast<std::size_t>(i) * linearSpan;
            for (base::Frames f = 0; f < frames; ++f) {
                const float* window = linear + f + 1; // x[position + f - (head - 1)] first
                float sum = 0.0f;
                for (std::uint32_t m = 0; m < head; ++m) {
                    sum += reversed[m] * window[m];
                }
                out[f] += sum;
            }
        }
    }
}

void Convolver::reduce() noexcept {
    const base::Frames frames = jobFrames_;
    for (std::uint32_t o = 0; o < outputs_; ++o) {
        float* out = stagedOut_.data() + static_cast<std::size_t>(o) * maxFrames_;
        const float* head = headOut_.data() + static_cast<std::size_t>(o) * maxFrames_;
        std::memcpy(out, head, sizeof(float) * frames);
        for (const LevelState& state : levels_) {
            const float* ring = state.outRings.data() + static_cast<std::size_t>(o) * (state.outMask + 1);
            for (base::Frames f = 0; f < frames; ++f) {
                out[f] += ring[static_cast<std::uint32_t>(position_ + f) & state.outMask];
            }
        }
    }
}

void Convolver::runTaskBody(std::uint32_t task) noexcept {
    const std::uint32_t levelCount = static_cast<std::uint32_t>(levels_.size());
    if (task == kPushTask) {
        pushInput();
    } else if (task <= levelCount) {
        runLevel(task - 1);
    } else if (task == levelCount + 1) {
        runHead();
    } else {
        reduce();
    }
}

void Convolver::runTask(void* context, std::uint32_t task, std::uint32_t worker, rt::Realtime& rt) noexcept {
    static_cast<void>(worker);
    static_cast<void>(rt);
    static_cast<Convolver*>(context)->runTaskBody(task);
}

// --- the block ----------------------------------------------------------------------------------

void Convolver::process(const float* const* in, float* const* out, base::Frames frames, rt::WorkerSource* workers,
                        rt::Realtime* rt, std::uint64_t budgetNanos) noexcept {
    ++stats_.blocks;
    if (!prepared_ || frames == 0 || frames > maxFrames_) {
        if (frames != 0) {
            writeSilence(out, frames);
            ++stats_.silentBlocks;
        }
        return;
    }
    if (ir_ == nullptr) {
        // No response, or one that was refused: silence, as the header says. The output rings still
        // hold what the last response made of the input before it left, and adding them replays it, a
        // ring's length at a time, for as long as there is no response - which, until 2026-11-11, is
        // what a block without one did after sound. So the engine starts afresh at the first block
        // with a response: nothing from before the gap, and nothing fed in during it, sounds after it.
        // An engine that has made no sound since its last reset has nothing to start afresh.
        writeSilence(out, frames);
        ++stats_.silentBlocks;
        needsReset_ = needsReset_ || position_ != 0;
        return;
    }
    if (needsReset_) {
        if (tasks_.busy()) { // a late job still owns the state
            writeSilence(out, frames);
            ++stats_.silentBlocks;
            return;
        }
        reset();
        ++stats_.resets;
    }
    for (std::uint32_t i = 0; i < inputs_; ++i) {
        std::memcpy(stagedIn_.data() + static_cast<std::size_t>(i) * maxFrames_, in[i], sizeof(float) * frames);
    }
    jobFrames_ = frames;
    jobIr_ = ir_;
    bool completed = true;
    if (rt != nullptr) {
        const rt::Executor::Outcome outcome =
            executor_.run(tasks_, workers, rt::TaskFunction{&Convolver::runTask, this}, *rt, budgetNanos);
        completed = outcome == rt::Executor::Outcome::Completed;
    } else {
        for (std::uint32_t task = 0; task < taskCount(); ++task) {
            runTaskBody(task);
        }
    }
    if (!completed) {
        writeSilence(out, frames);
        ++stats_.silentBlocks;
        needsReset_ = true; // the state may be half advanced: start the tail afresh when free
        return;
    }
    for (std::uint32_t o = 0; o < outputs_; ++o) {
        std::memcpy(out[o], stagedOut_.data() + static_cast<std::size_t>(o) * maxFrames_, sizeof(float) * frames);
    }
    position_ += frames;
}

} // namespace keel::conv
