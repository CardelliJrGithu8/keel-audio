#pragma once

#include <keel/base/memory.hpp>
#include <keel/dsp/adaa_waveshaper.hpp>
#include <keel/dsp/halfband.hpp>

#include <array>
#include <limits>
#include <utility>

namespace keel::examples {

/// Installed example composition, not a stable public DSP API. One audio owner for the
/// entire path; borrowed curve stays immutable/alive. Prepare/destroy while stopped.
/// Exactly in-place or disjoint buffers. No partial overlap. Oversampler uses float FIRs;
/// drive and the nonlinear calculation use double. Output FIR ringing can exceed curve bounds.
template <class Curve>
class ShapingPath {
public:
    ShapingPath() = default;
    ShapingPath(const ShapingPath&) = delete;
    ShapingPath& operator=(const ShapingPath&) = delete;

    /// Invalid configuration or scratch allocation failure preserves the previous setup. The factor is
    /// 1, 2 or 4, the ones this example is measured at (the Oversampler itself also takes 8 since 2026-12-10).
    /// Oversampler's internal Control allocations retain its existing failure policy.
    [[nodiscard]] bool prepare(const base::NonRealtime& nrt, const Curve& curve, uint32_t channels,
                               uint32_t factor, uint32_t maxFrames, bool antialias = true) {
        if (!curve.valid() || channels == 0 || channels > 2 || !dsp::Oversampler::validFactor(factor) ||
            factor > 4 || maxFrames == 0 || maxFrames > 4096) {
            return false;
        }
        auto scratch = base::allocateAlignedArray<float>(nrt, maxFrames * factor);
        if (!scratch) {
            return false;
        }
        dsp::Oversampler oversampler;
        oversampler.prepare(nrt, channels, factor, maxFrames);
        for (auto& unit : units_) {
            if (!unit.prepare(nrt, curve)) {
                return false;
            }
        }
        scratch_ = std::move(scratch);
        oversampler_ = std::move(oversampler);
        channels_ = channels;
        maxFrames_ = maxFrames;
        antialias_ = antialias;
        return true;
    }

    void reset() noexcept {
        oversampler_.reset();
        for (auto& unit : units_) {
            unit.reset();
        }
    }

    /// Linearized nominal group delay, including ADAA's fractional sample at the inner rate.
    /// Not a pure delay: filters and ADAA also change amplitude. No host compensation is applied.
    [[nodiscard]] double nominalDelaySamples() const noexcept {
        return channels_ == 0 ? 0 : oversampler_.latency() + (antialias_ ? .5 / oversampler_.factor() : 0);
    }

    /// Zero frames is always a no-op. Rejection leaves this channel's state and output intact.
    /// Input must be finite; at factors >1 its magnitude must be <=64 to bound float FIR work.
    /// Drive is constant for this call. Do not interpret host-block drive changes as smoothing.
    [[nodiscard]] bool process(uint32_t channel, const float* input, float* output, uint32_t frames,
                               double drive = 1) noexcept KEEL_RT {
        if (frames == 0) {
            return true;
        }
        if (channel >= channels_ || frames > maxFrames_ || !input || !output ||
            !(drive >= 0 && drive <= 64)) {
            return false;
        }
        const auto factor = oversampler_.factor();
        const float bound = factor == 1 ? std::numeric_limits<float>::max() : 64;
        for (uint32_t i = 0; i < frames; ++i) {
            if (!(input[i] >= -bound && input[i] <= bound)) {
                return false;
            }
        }
        auto& unit = units_[channel];
        if (factor == 1) {
            for (uint32_t i = 0; i < frames; ++i) {
                const double x = static_cast<double>(input[i]) * drive;
                output[i] = static_cast<float>(antialias_ ? unit.tick(x) : unit.transfer(x));
            }
            return true;
        }
        float* inner = scratch_.get();
        oversampler_.up(channel, input, frames, inner);
        for (uint32_t i = 0; i < frames * factor; ++i) {
            const double x = static_cast<double>(inner[i]) * drive;
            inner[i] = static_cast<float>(antialias_ ? unit.tick(x) : unit.transfer(x));
        }
        oversampler_.down(channel, inner, frames, output);
        return true;
    }

private:
    dsp::Oversampler oversampler_;
    base::UniqueAligned<float[]> scratch_;
    std::array<dsp::AdaaWaveshaper<double, Curve>, 2> units_;
    uint32_t channels_ = 0, maxFrames_ = 0;
    bool antialias_ = true;
};

} // namespace keel::examples
