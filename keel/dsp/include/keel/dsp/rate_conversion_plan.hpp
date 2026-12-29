#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>

#include <memory>
#include <span>

namespace keel::dsp {

/// Fixed rational-rate, windowed-sinc coefficient bank. Threads: prepare/destroy on Control;
/// immutable observers on any reader. Stop all borrowers before reprepare/destruction. A plan
/// has a stable address and may be shared by independent channel converters; no refcount on RT.
/// Quality, transition band, lookahead and limits: docs/RATE_CONVERSION.md.
class RateConversionPlan {
public:
    static constexpr uint32_t kPhases = 1024;
    static constexpr uint64_t kMaxInputFrames = uint64_t{1} << 48;

    RateConversionPlan() noexcept = default;
    RateConversionPlan(const RateConversionPlan&) = delete;
    RateConversionPlan& operator=(const RateConversionPlan&) = delete;

    /// Rates 1..1e9; output/input in [1/8,8]. They may describe Hz or a rational playback ratio.
    /// Allocates at most maxTableBytes (default 16 MiB); failure preserves the previous plan.
    [[nodiscard]] base::Status prepare(const base::NonRealtime&, uint32_t inputRate, uint32_t outputRate,
                                       uint64_t maxTableBytes = 16ull << 20) noexcept;
    [[nodiscard]] bool valid() const noexcept { return coefficients_ != nullptr; }
    [[nodiscard]] uint32_t inputRate() const noexcept { return inputRate_; }
    [[nodiscard]] uint32_t outputRate() const noexcept { return outputRate_; }
    [[nodiscard]] uint32_t lookaheadInputFrames() const noexcept { return radius_; }
    [[nodiscard]] uint32_t taps() const noexcept { return radius_ * 2 + 1; }
    [[nodiscard]] uint64_t tableBytes() const noexcept {
        return valid() ? uint64_t{kPhases + 1} * taps() * sizeof(double) : 0;
    }
    /// Phase row 0..kPhases inclusive; an invalid index/unprepared plan returns an empty span.
    [[nodiscard]] std::span<const double> phase(uint32_t index) const noexcept KEEL_RT;
    /// Duration-preserving length ceil(inputFrames * output/input), including the final flush.
    /// Rejects unprepared plans or inputFrames > kMaxInputFrames without integer overflow.
    [[nodiscard]] base::Result<uint64_t> outputFrames(uint64_t inputFrames) const noexcept KEEL_RT;

private:
    std::unique_ptr<double[]> coefficients_;
    uint32_t inputRate_ = 0;
    uint32_t outputRate_ = 0;
    uint32_t radius_ = 0;
};

} // namespace keel::dsp
