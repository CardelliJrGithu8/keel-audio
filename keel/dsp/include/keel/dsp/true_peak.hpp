#pragma once

#include <keel/base/assert.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <utility>

// True-peak level estimation with the semantics of ITU-R BS.1770-5 Annex 2: oversample, rectify,
// keep the maximum. Design, measurements and limits: docs/LOUDNESS_METERING.md sections 3 and 5.
//
// The oversampling factor follows the Annex: 4x below 88.2 kHz, 2x below 176.4 kHz, none from there
// on, so every rate is read on a grid of at least 176.4 kHz. The interpolator is a Kaiser-windowed
// sinc prototype with 48 taps per oversampled point and its cutoff at the input Nyquist frequency.
// That cutoff makes it a Nyquist filter: the oversampled point that coincides with an input sample
// is that sample, so a reading is never below the sample peak and only the points between samples
// need taps. The prototype is symmetric about an input sample, so the delay is a whole number of
// input samples (24 when oversampling, none otherwise).

namespace keel::dsp {

namespace detail {

/// Taps per oversampled point and Kaiser parameter of the interpolator, chosen by measurement
/// (docs/LOUDNESS_METERING.md section 3).
inline constexpr std::uint32_t kTruePeakTapsPerPhase = 48;
inline constexpr double kTruePeakKaiserBeta = 7.0;

/// The Annex 2 oversampling factor for a sample rate in Hz.
[[nodiscard]] constexpr std::uint32_t truePeakFactor(double sampleRate) noexcept {
    return sampleRate < 88200.0 ? 4u : (sampleRate < 176400.0 ? 2u : 1u);
}

/// Writes the interpolator rows for oversampled points 1 .. factor - 1 to
/// rows[(point - 1) * tapsPerPhase, point * tapsPerPhase), each row ordered oldest input first and
/// scaled to unit DC gain. Preconditions: factor >= 2, tapsPerPhase even and >= 2, beta >= 0.
/// Non-realtime (libm); allocates nothing. Exposed so tests can measure other candidates.
void designTruePeakRows(std::uint32_t factor, std::uint32_t tapsPerPhase, double beta, double* rows) noexcept;

} // namespace detail

/// Streaming inter-sample peak estimation per channel.
/// Threads: prepare on Control while processing is stopped; one Realtime owner calls reset, tick
/// and process. prepare allocates the rows and a mirrored history of 48 samples per channel; nothing
/// else allocates, locks or calls libm. Float and double samples; the arithmetic uses the sample type.
///
/// tick(channel, x) returns the largest magnitude among the oversampled points that input x
/// completes: the points at times n - latency() + p / factor() for p in [0, factor()), n the index of
/// x. A lookahead limiter aligns its gain with the reading by delaying its audio by latency() samples.
/// Channels are independent. State advances one input sample at a time, so readings do not depend
/// on block boundaries. A non-finite input reads as +infinity for its own tick and enters the history
/// as zero, so later readings stay finite.
template <class Sample = float>
    requires(std::same_as<Sample, float> || std::same_as<Sample, double>)
class TruePeakDetector {
public:
    static constexpr std::uint32_t kTapsPerPhase = detail::kTruePeakTapsPerPhase;
    static constexpr std::uint32_t kMaxChannels = 64;
    static constexpr double kMinSampleRate = 8000.0;
    static constexpr double kMaxSampleRate = 768000.0;

    TruePeakDetector() noexcept = default;
    TruePeakDetector(const TruePeakDetector&) = delete;
    TruePeakDetector& operator=(const TruePeakDetector&) = delete;

    /// Sample rate in [8 kHz, 768 kHz], 1 to 64 channels. Success resets every channel; failure keeps
    /// the previous preparation and state.
    [[nodiscard]] base::Status prepare(const base::NonRealtime&, double sampleRate,
                                       std::uint32_t channelCount) noexcept {
        if (!(sampleRate >= kMinSampleRate && sampleRate <= kMaxSampleRate)) {
            return base::baseError(base::BaseError::InvalidArgument, "true-peak sample rate out of range");
        }
        if (channelCount == 0 || channelCount > kMaxChannels) {
            return base::baseError(base::BaseError::InvalidArgument, "true-peak channel count out of range");
        }
        const std::uint32_t factor = detail::truePeakFactor(sampleRate);
        const std::size_t rowValues = std::size_t{factor - 1} * kTapsPerPhase;
        const std::size_t historyValues = factor > 1 ? std::size_t{channelCount} * 2 * kTapsPerPhase : 0;
        std::unique_ptr<Sample[]> rows(rowValues != 0 ? new (std::nothrow) Sample[rowValues] : nullptr);
        std::unique_ptr<Sample[]> history(historyValues != 0 ? new (std::nothrow) Sample[historyValues]
                                                             : nullptr);
        std::unique_ptr<std::uint32_t[]> writes(new (std::nothrow) std::uint32_t[channelCount]);
        if ((rowValues != 0 && !rows) || (historyValues != 0 && !history) || !writes) {
            return base::baseError(base::BaseError::OutOfMemory, "true-peak allocation failed");
        }
        if (rowValues != 0) {
            double design[3 * kTapsPerPhase];
            detail::designTruePeakRows(factor, kTapsPerPhase, detail::kTruePeakKaiserBeta, design);
            for (std::size_t i = 0; i < rowValues; ++i) {
                rows[i] = static_cast<Sample>(design[i]);
            }
        }
        rows_ = std::move(rows);
        history_ = std::move(history);
        writes_ = std::move(writes);
        factor_ = factor;
        channels_ = channelCount;
        reset();
        return {};
    }

    // The members below are Realtime but carry no KEEL_RT: inline template members stay unannotated so
    // that Clang infers their effects per instantiation and checks them from every KEEL_RT caller
    // (docs/CODING_STANDARD.md, RS-7).

    /// Clears every channel's history, as if the stream had been silent.
    void reset() noexcept {
        const std::size_t historyValues = factor_ > 1 ? std::size_t{channels_} * 2 * kTapsPerPhase : 0;
        for (std::size_t i = 0; i < historyValues; ++i) {
            history_[i] = Sample{0};
        }
        for (std::uint32_t channel = 0; channel < channels_; ++channel) {
            writes_[channel] = 0;
        }
    }

    /// The reading of one input sample (see the class comment). Precondition: channel < channels().
    [[nodiscard]] Sample tick(std::uint32_t channel, Sample input) noexcept {
        KEEL_EXPECT(channel < channels_);
        if (channel >= channels_) {
            return Sample{0};
        }
        return step(channel, input);
    }

    /// The largest reading of a run of input samples; zero for an empty run. Null input is allowed
    /// only when frames is zero.
    [[nodiscard]] Sample process(std::uint32_t channel, const Sample* input, std::uint32_t frames) noexcept {
        if (frames == 0) {
            return Sample{0};
        }
        KEEL_EXPECT(input != nullptr && channel < channels_);
        if (input == nullptr || channel >= channels_) {
            return Sample{0};
        }
        Sample peak{0};
        for (std::uint32_t frame = 0; frame < frames; ++frame) {
            const Sample value = step(channel, input[frame]);
            peak = value > peak ? value : peak;
        }
        return peak;
    }

    /// Oversampling factor (1, 2 or 4); 0 before preparation.
    [[nodiscard]] std::uint32_t factor() const noexcept { return factor_; }
    /// Input samples from an input to the tick() that reflects it at oversampled point 0.
    [[nodiscard]] std::uint32_t latency() const noexcept { return factor_ > 1 ? kTapsPerPhase / 2 : 0; }
    [[nodiscard]] std::uint32_t channels() const noexcept { return channels_; }

private:
    [[nodiscard]] static Sample magnitude(Sample value) noexcept {
        return value < Sample{0} ? -value : value;
    }

    [[nodiscard]] Sample step(std::uint32_t channel, Sample input) noexcept {
        constexpr Sample limit = std::numeric_limits<Sample>::max();
        const bool finite = input >= -limit && input <= limit;
        const Sample x = finite ? input : Sample{0};
        Sample peak = magnitude(x);
        if (factor_ > 1) {
            // A mirrored ring: each sample is written twice so the last 48 inputs read contiguously.
            Sample* base = history_.get() + std::size_t{channel} * 2 * kTapsPerPhase;
            const std::uint32_t write = writes_[channel];
            base[write] = x;
            base[write + kTapsPerPhase] = x;
            const Sample* window = base + write + 1;
            writes_[channel] = write + 1 == kTapsPerPhase ? 0 : write + 1;
            peak = magnitude(window[kTapsPerPhase - 1 - kTapsPerPhase / 2]);
            for (std::uint32_t point = 1; point < factor_; ++point) {
                const Sample* row = rows_.get() + std::size_t{point - 1} * kTapsPerPhase;
                // Four fixed lanes: a compiler may vectorise them without changing the sum order.
                Sample lane0{0};
                Sample lane1{0};
                Sample lane2{0};
                Sample lane3{0};
                for (std::uint32_t tap = 0; tap < kTapsPerPhase; tap += 4) {
                    lane0 += row[tap] * window[tap];
                    lane1 += row[tap + 1] * window[tap + 1];
                    lane2 += row[tap + 2] * window[tap + 2];
                    lane3 += row[tap + 3] * window[tap + 3];
                }
                const Sample value = magnitude((lane0 + lane1) + (lane2 + lane3));
                peak = value > peak ? value : peak;
            }
        }
        return finite ? peak : std::numeric_limits<Sample>::infinity();
    }

    std::unique_ptr<Sample[]> rows_;
    std::unique_ptr<Sample[]> history_;
    std::unique_ptr<std::uint32_t[]> writes_;
    std::uint32_t factor_ = 0;
    std::uint32_t channels_ = 0;
};

} // namespace keel::dsp
