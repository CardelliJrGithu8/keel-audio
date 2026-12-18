#pragma once

#include <keel/base/assert.hpp>
#include <keel/base/platform.hpp>
#include <keel/base/types.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

// Per-block delivery of one parameter's final plain value (docs/ARCHITECTURE.md §7, ADR-0007).
//
// A Lane is a view: it owns nothing and is valid for the block it was produced for. Three shapes:
//
//   Constant  one value for the whole block: the common case, and what an inactive parameter costs.
//   Runs      piecewise-linear: a sequence of Run records, each ramping from `from` at `start` to
//             `to` at `start + length`. The next run starts where the previous one's block-visible
//             part ends, and may start at a different value (a step: modulation is held per control
//             interval, host values apply at ticks). The last run's nominal length may extend past the
//             block, in which case the block sees only its first frames — the ramp still heads for
//             `to` at its nominal end, which keeps the trajectory identical whatever the block plan.
//   Samples   one value per frame, for audio-rate modulation.
//
// Products iterate runs (`forEachRun`) and render each with a constant or a linear ramp; the value
// at frame f of a run is from + (to - from) * (f - start) / length, in single precision.
//
// Threads: realtime. Allocation: none.

namespace keel::params {

using Frames = base::Frames;

/// One piece of a piecewise-linear lane: `from` at its nominal start, `to` at its nominal end
/// `length` frames later. A run continued from an earlier block keeps its nominal geometry and
/// records in `phase` how many of its frames elapsed before this block, so that the value at any
/// frame is computed with exactly the arithmetic a single uncut block would use.
struct Run {
    Frames start = 0;   ///< first block frame the run covers
    Frames length = 1;  ///< nominal length, >= 1; may run past the block
    float from = 0.0f;  ///< value at the nominal start (phase frames before `start`)
    float to = 0.0f;    ///< value at the nominal end
    Frames phase = 0;   ///< frames of the run already elapsed before `start`

    /// Value at `frame` (relative to the block). Frames before `start` read as the run's start.
    [[nodiscard]] constexpr float at(Frames frame) const noexcept {
        if (from == to) {
            return from;
        }
        const Frames offset = phase + (frame > start ? frame - start : 0);
        if (offset == 0) {
            return from;
        }
        if (offset >= length) {
            return to;
        }
        return from + (to - from) * (static_cast<float>(offset) / static_cast<float>(length));
    }
};

class Lane {
public:
    enum class Kind : std::uint8_t { Constant, Runs, Samples };

    constexpr Lane() noexcept = default;

    [[nodiscard]] static constexpr Lane constant(float value, Frames frames) noexcept {
        Lane lane;
        lane.kind_ = Kind::Constant;
        lane.frames_ = frames;
        lane.constant_ = value;
        return lane;
    }

    /// `runs` must be non-empty, ordered by `start`, begin at frame 0 and start inside the block.
    [[nodiscard]] static constexpr Lane runs(std::span<const Run> runs, Frames frames) noexcept {
        KEEL_EXPECT(!runs.empty() && runs.front().start == 0);
        Lane lane;
        lane.kind_ = Kind::Runs;
        lane.frames_ = frames;
        lane.runs_ = runs;
        return lane;
    }

    [[nodiscard]] static constexpr Lane samples(std::span<const float> values) noexcept {
        Lane lane;
        lane.kind_ = Kind::Samples;
        lane.frames_ = static_cast<Frames>(values.size());
        lane.samples_ = values;
        return lane;
    }

    [[nodiscard]] constexpr Kind kind() const noexcept { return kind_; }
    [[nodiscard]] constexpr Frames frames() const noexcept { return frames_; }
    [[nodiscard]] constexpr bool isConstant() const noexcept { return kind_ == Kind::Constant; }

    /// The constant of a Constant lane (the first value otherwise).
    [[nodiscard]] constexpr float constantValue() const noexcept { return first(); }
    [[nodiscard]] constexpr std::span<const Run> runs() const noexcept { return runs_; }
    [[nodiscard]] constexpr std::span<const float> samples() const noexcept { return samples_; }

    /// Value at the first frame of the block.
    [[nodiscard]] constexpr float first() const noexcept {
        switch (kind_) {
        case Kind::Constant:
            return constant_;
        case Kind::Runs:
            return runs_.front().at(0);
        case Kind::Samples:
            return samples_.empty() ? 0.0f : samples_.front();
        }
        return constant_;
    }

    /// Value at the last frame of the block (frames() - 1); the first value for an empty block.
    [[nodiscard]] constexpr float last() const noexcept {
        if (frames_ == 0) {
            return first();
        }
        return at(frames_ - 1);
    }

    /// Value at `frame`; frames past the block hold the last value.
    [[nodiscard]] constexpr float at(Frames frame) const noexcept {
        switch (kind_) {
        case Kind::Constant:
            return constant_;
        case Kind::Runs: {
            // Runs are few (one per control interval), so a scan from the back is the cheap search.
            std::size_t index = runs_.size();
            while (index > 1 && runs_[index - 1].start > frame) {
                --index;
            }
            return runs_[index - 1].at(frame);
        }
        case Kind::Samples:
            if (samples_.empty()) {
                return 0.0f;
            }
            return samples_[frame < samples_.size() ? frame : samples_.size() - 1];
        }
        return constant_;
    }

    /// Calls fn(start, count, from, to) once per block-visible piece, in order, covering every frame
    /// of the block exactly once. `to` is the value reached at start + count (the next piece's start),
    /// so a product ramping per sample uses (to - from) / count. A Samples lane yields one piece per
    /// frame; products that support audio-rate lanes should read samples() directly instead.
    template <class Fn>
    constexpr void forEachRun(Fn&& fn) const noexcept(noexcept(fn(Frames{}, Frames{}, 0.0f, 0.0f))) {
        if (frames_ == 0) {
            return;
        }
        switch (kind_) {
        case Kind::Constant:
            fn(Frames{0}, frames_, constant_, constant_);
            return;
        case Kind::Runs:
            for (std::size_t i = 0; i < runs_.size(); ++i) {
                const Run& run = runs_[i];
                if (run.start >= frames_) {
                    break;
                }
                const Frames end = (i + 1 < runs_.size() && runs_[i + 1].start < frames_) ? runs_[i + 1].start : frames_;
                const Frames count = end - run.start;
                fn(run.start, count, run.at(run.start), run.at(run.start + count));
            }
            return;
        case Kind::Samples:
            for (Frames f = 0; f < frames_; ++f) {
                fn(f, Frames{1}, samples_[f], f + 1 < frames_ ? samples_[f + 1] : samples_[f]);
            }
            return;
        }
    }

    /// Expands the lane into `out`, which must hold frames() values. Every value is what at()
    /// returns for that frame, so a rendered lane is bit-identical whatever the block plan.
    void render(std::span<float> out) const noexcept {
        KEEL_EXPECT(out.size() >= frames_);
        switch (kind_) {
        case Kind::Constant:
            for (Frames f = 0; f < frames_; ++f) {
                out[f] = constant_;
            }
            return;
        case Kind::Runs:
            for (std::size_t i = 0; i < runs_.size(); ++i) {
                const Run& run = runs_[i];
                if (run.start >= frames_) {
                    break;
                }
                const Frames end = (i + 1 < runs_.size() && runs_[i + 1].start < frames_) ? runs_[i + 1].start : frames_;
                for (Frames f = run.start; f < end; ++f) {
                    out[f] = run.at(f);
                }
            }
            return;
        case Kind::Samples:
            for (Frames f = 0; f < frames_; ++f) {
                out[f] = samples_[f];
            }
            return;
        }
    }

private:
    Kind kind_ = Kind::Constant;
    Frames frames_ = 0;
    float constant_ = 0.0f;
    std::span<const Run> runs_{};
    std::span<const float> samples_{};
};

} // namespace keel::params
