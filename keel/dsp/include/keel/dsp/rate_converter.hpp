#pragma once

#include <keel/dsp/rate_conversion_plan.hpp>

#include <array>
#include <concepts>

namespace keel::dsp {

struct RateConversionResult {
    uint32_t consumed = 0;
    uint32_t produced = 0;
    bool finished = false; ///< True only after flush has emitted the duration-preserving output.
    base::Error error{};
};

/// Mono fixed-ratio streaming FIR. Threads: prepare on Control with processing stopped; one RT
/// owner processes/flushes/resets/observes. Borrowed plan must remain alive and immutable.
/// Share a plan across channels, each with its own converter and identical call/flush sequence.
/// Fixed 2048-sample history; no processing allocation, I/O or locks. Double accumulation for
/// float and double. Block partition does not change arithmetic or the exact rational clock.
template <class Sample>
    requires(std::same_as<Sample, float> || std::same_as<Sample, double>)
class RateConverter {
public:
    static constexpr uint32_t kMaxBlockFrames = 65536;
    RateConverter() noexcept = default;
    RateConverter(const RateConverter&) = delete;
    RateConverter& operator=(const RateConverter&) = delete;

    /// Failure preserves the old binding/state. Successful preparation binds and resets.
    [[nodiscard]] base::Status prepare(const base::NonRealtime&, const RateConversionPlan& plan) noexcept {
        return restart(plan);
    }
    /// Borrow another already prepared, immutable plan and reset the stream, without allocation.
    /// One processing owner only. Both old/new plans must obey the documented borrower lifetime.
    /// This is an abrupt restart, not a continuous or click-free ratio transition. Failure is inert.
    [[nodiscard]] base::Status restart(const RateConversionPlan& plan) noexcept {
        if (!plan.valid()) {
            return base::baseError(base::BaseError::NotPrepared, "rate plan is not prepared");
        }
        plan_ = &plan;
        reset();
        return {};
    }
    /// O(1): samples outside the newly written interval are treated as zero.
    void reset() noexcept {
        received_ = 0;
        position_ = 0;
        fraction_ = 0;
        flushing_ = false;
    }

    /// Consume only what is needed to fill output or exhaust input. Retry the unconsumed suffix;
    /// empty input may drain already buffered output. Empty output consumes nothing. Both spans
    /// must be <= kMaxBlockFrames and must not overlap. Only [0,produced) of output is written.
    /// Invalid calls return an error without changing state/output. Non-finite input propagates.
    [[nodiscard]] RateConversionResult process(std::span<const Sample> input,
                                               std::span<Sample> output) noexcept {
        auto result = validate(input.size(), output.size());
        if (result.error.isSet()) {
            return result;
        }
        if (flushing_) {
            result.error =
                base::baseError(base::BaseError::InvalidArgument, "reset rate converter after flush");
            return result;
        }
        if (input.size() > RateConversionPlan::kMaxInputFrames - received_) {
            result.error = base::baseError(base::BaseError::Capacity, "rate conversion stream limit");
            return result;
        }
        if (!input.empty() && !output.empty()) {
            const auto inAddress = reinterpret_cast<uintptr_t>(input.data());
            const auto outAddress = reinterpret_cast<uintptr_t>(output.data());
            const bool overlaps = inAddress <= outAddress ? outAddress - inAddress < input.size_bytes()
                                                          : inAddress - outAddress < output.size_bytes();
            if (overlaps) {
                result.error =
                    base::baseError(base::BaseError::InvalidArgument, "rate conversion spans overlap");
                return result;
            }
        }
        while (result.produced < output.size()) {
            const uint64_t needed = position_ + plan_->lookaheadInputFrames();
            while (received_ <= needed && result.consumed < input.size()) {
                history_[received_ & kMask] = input[result.consumed++];
                ++received_;
            }
            if (received_ <= needed) {
                break;
            }
            output[result.produced++] = next();
        }
        return result;
    }

    /// End input only after all source samples have been consumed. Repeated calls zero-pad the
    /// right boundary until ceil(N * output/input) samples have been emitted. Empty output also
    /// closes input. No extra FIR tail beyond the source duration is emitted; reset before reuse.
    /// Output time zero is source time zero; live delivery requires radius+1 initial samples.
    [[nodiscard]] RateConversionResult flush(std::span<Sample> output) noexcept {
        auto result = validate(0, output.size());
        if (result.error.isSet()) {
            return result;
        }
        flushing_ = true;
        while (position_ < received_ && result.produced < output.size()) {
            output[result.produced++] = next();
        }
        result.finished = position_ >= received_;
        return result;
    }
    [[nodiscard]] uint64_t inputFrames() const noexcept { return received_; }
    [[nodiscard]] uint64_t nextInputFrame() const noexcept { return position_; }
    [[nodiscard]] uint32_t phaseNumerator() const noexcept { return fraction_; }
    [[nodiscard]] static constexpr uint64_t historyBytes() noexcept { return sizeof(Sample) * (kMask + 1); }

private:
    [[nodiscard]] RateConversionResult validate(size_t input, size_t output) const noexcept {
        RateConversionResult result;
        if (!plan_) {
            result.error = base::baseError(base::BaseError::NotPrepared, "rate converter is not prepared");
        } else if (input > kMaxBlockFrames || output > kMaxBlockFrames) {
            result.error = base::baseError(base::BaseError::Capacity, "rate conversion block limit");
        }
        return result;
    }
    Sample next() noexcept {
        const uint64_t scaled = uint64_t{fraction_} * RateConversionPlan::kPhases;
        const uint32_t row = static_cast<uint32_t>(scaled / plan_->outputRate());
        const double blend = static_cast<double>(scaled % plan_->outputRate()) / plan_->outputRate();
        const auto a = plan_->phase(row), b = plan_->phase(row + 1);
        const int64_t first = static_cast<int64_t>(position_) - plan_->lookaheadInputFrames();
        double sum = 0;
        for (uint32_t k = 0; k < a.size(); ++k) {
            const int64_t index = first + k;
            if (index >= 0 && static_cast<uint64_t>(index) < received_) {
                const double weight = a[k] + blend * (b[k] - a[k]);
                sum += static_cast<double>(history_[static_cast<uint64_t>(index) & kMask]) * weight;
            }
        }
        const uint64_t step = uint64_t{fraction_} + plan_->inputRate();
        position_ += step / plan_->outputRate();
        fraction_ = static_cast<uint32_t>(step % plan_->outputRate());
        return static_cast<Sample>(sum);
    }
    static constexpr uint32_t kMask = 2047; // > 2*maximum radius + maximum integer step.
    const RateConversionPlan* plan_ = nullptr;
    std::array<Sample, kMask + 1> history_{};
    uint64_t received_ = 0;
    uint64_t position_ = 0;
    uint32_t fraction_ = 0;
    bool flushing_ = false;
};

} // namespace keel::dsp
