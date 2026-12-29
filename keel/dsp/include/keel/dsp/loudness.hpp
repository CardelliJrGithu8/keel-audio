#pragma once

#include <keel/base/assert.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>

// Loudness metering after ITU-R BS.1770-5 Annex 1, with the EBU R 128 measures defined by EBU Tech
// 3341 (momentary, short-term, integrated and their maxima) and EBU Tech 3342 (loudness range).
// Derivations, sources, decisions, measured accuracy and limits: docs/LOUDNESS_METERING.md.

namespace keel::dsp {

namespace detail {
class LoudnessHistogram;
} // namespace detail

/// K-weighting: the two pre-filter stages of BS.1770-5 as bilinear-transform designs of one
/// continuous-time prototype per stage, H(s) = (high s^2 + mid s / Q + low) / (s^2 + s / Q + 1) with
/// s normalised to the stage's corner. The parameters below are the exact inversion of the
/// Recommendation's 48 kHz coefficients (docs/LOUDNESS_METERING.md section 2); the transform prewarps
/// each corner, so the 48 kHz design reproduces the published coefficients and every other rate keeps
/// the corners where they are.
struct KWeighting {
    static constexpr double kShelfFrequency = 1681.9744509555323; ///< Hz
    static constexpr double kShelfQ = 0.7071752369554193;
    static constexpr double kShelfHighGain = 1.5848647011308554; ///< +3.9998 dB
    static constexpr double kShelfMidGain = 1.2587209302325613;
    static constexpr double kShelfLowGain = 1.0;
    static constexpr double kHighPassFrequency = 38.13547087611305; ///< Hz
    static constexpr double kHighPassQ = 0.5003270373250421;
    static constexpr double kHighPassGain = 1.0049948987146884; ///< the published stage's passband gain

    /// One second-order section, a0 = 1: y = b0 x + b1 x1 + b2 x2 - a1 y1 - a2 y2.
    struct Section {
        double b0 = 1.0;
        double b1 = 0.0;
        double b2 = 0.0;
        double a1 = 0.0;
        double a2 = 0.0;
    };

    Section shelf{};
    Section highPass{};

    /// Both stages for a sample rate in Hz (8 kHz to 768 kHz). Two tan() calls; allocates nothing.
    [[nodiscard]] static KWeighting design(double sampleRate) noexcept;
};

/// Every reading at one instant, for a product to copy to its user interface. LUFS, except
/// loudnessRange in LU and integrationSeconds in seconds. Negative infinity means not defined yet.
struct LoudnessReadings {
    double momentary = -std::numeric_limits<double>::infinity();
    double shortTerm = -std::numeric_limits<double>::infinity();
    double integrated = -std::numeric_limits<double>::infinity();
    double loudnessRange = -std::numeric_limits<double>::infinity();
    double maxMomentary = -std::numeric_limits<double>::infinity();
    double maxShortTerm = -std::numeric_limits<double>::infinity();
    /// Time the integration has run since it was last reset; Tech 3341 asks meters to flag the
    /// loudness range as unsettled for its first 60 s.
    double integrationSeconds = 0.0;
};

/// BS.1770-5 / EBU R 128 loudness meter for 1 to 64 channels at 8 kHz to 768 kHz.
///
/// Threads: prepare on Control while stopped. One Realtime owner calls everything else, including the
/// readings; a product that shows them elsewhere copies readings() through its own rt primitive.
/// prepare allocates about 330 KB (two histograms) plus a few bytes per channel; nothing else
/// allocates, locks or does I/O.
///
/// Time grid. Everything runs on an absolute grid counted from reset(): a hop of round(rate / 10)
/// frames split into ten slices whose lengths differ by at most one frame. Each slice boundary
/// evaluates the momentary (last 40 slices, 400 ms) and short-term (last 300 slices, 3 s) windows and
/// their maxima; each hop boundary also closes a 400 ms gating block for the integrated loudness
/// (75 % overlap) and takes one short-term value for the loudness range (10 Hz). Windows are whole
/// hops, so a 400 ms block is exact at every rate that is a multiple of 10 Hz and within 2 frames of
/// it otherwise. Nothing depends on how a host splits blocks: readings between two calls are those of
/// the last slice boundary, bit-identical for every block partition.
///
/// Readings are negative infinity until defined: momentary after 400 ms and short-term after 3 s of
/// frames since reset(); integrated once a gating block passes both gates (absolute -70 LUFS,
/// relative -10 LU); loudness range once a short-term value passes both of its gates (-70 LUFS,
/// -20 LU); maxima once a window of their length lies wholly inside the running integration. Silence
/// reads negative infinity. The integrated loudness and the loudness range come from fixed histograms
/// whose error bounds docs/LOUDNESS_METERING.md section 4 derives and the tests assert.
///
/// Integration. resetIntegration() restarts the integrated loudness, the range and the maxima without
/// touching the filters or the momentary and short-term windows (Tech 3341's reset);
/// setIntegrationEnabled(false) pauses them and true continues (its stand-by). Only windows that start
/// on or after the next slice boundary following a restart or a continue contribute.
///
/// K-weighting runs in double per channel. Channel weights (BS.1770-5 Table 3: 1.0, 1.41 for the
/// surrounds, 0 to exclude an LFE) apply at every slice boundary to the energy of that slice, so a
/// change affects slices that end after it. A non-finite input sample makes the momentary and
/// short-term readings NaN (or +infinity) until their windows have passed it; it never reaches the
/// integrated loudness, the range or the maxima, and the filters restart from zero at the next hop.
class LoudnessMeter {
public:
    struct Config {
        double sampleRate = 48000.0;
        std::uint32_t channels = 2;
    };

    static constexpr std::uint32_t kMaxChannels = 64;
    static constexpr double kMinSampleRate = 8000.0;
    static constexpr double kMaxSampleRate = 768000.0;
    static constexpr double kMaxChannelWeight = 100.0;
    static constexpr std::uint32_t kSlicesPerHop = 10;
    static constexpr std::uint32_t kMomentarySlices = 40;
    static constexpr std::uint32_t kShortTermSlices = 300;
    static constexpr double kAbsoluteGateLufs = -70.0;
    static constexpr double kRelativeGateLu = -10.0;
    static constexpr double kRangeRelativeGateLu = -20.0;

    LoudnessMeter() noexcept;
    ~LoudnessMeter();
    LoudnessMeter(const LoudnessMeter&) = delete;
    LoudnessMeter& operator=(const LoudnessMeter&) = delete;

    /// Validates, allocates, designs the K-weighting, sets every weight to 1 and resets. Failure
    /// keeps the previous preparation and state.
    [[nodiscard]] base::Status prepare(const base::NonRealtime&, const Config& config) noexcept;

    /// Precondition: channel < channels() and 0 <= weight <= kMaxChannelWeight; otherwise ignored.
    void setChannelWeight(std::uint32_t channel, double weight) noexcept KEEL_RT;
    [[nodiscard]] double channelWeight(std::uint32_t channel) const noexcept KEEL_RT;

    /// Clears filters, windows, maxima and the integration; the grid restarts at frame 0 and the
    /// integration runs. Weights are kept.
    void reset() noexcept KEEL_RT;
    void resetIntegration() noexcept KEEL_RT;
    void setIntegrationEnabled(bool enabled) noexcept KEEL_RT;
    [[nodiscard]] bool integrationEnabled() const noexcept KEEL_RT { return running_; }

    /// channels() pointers to `frames` samples each. Null pointers are allowed only for frames == 0.
    void process(const float* const* channels, std::uint32_t frames) noexcept KEEL_RT;
    void process(const double* const* channels, std::uint32_t frames) noexcept KEEL_RT;

    [[nodiscard]] double momentary() const noexcept KEEL_RT;
    [[nodiscard]] double shortTerm() const noexcept KEEL_RT;
    [[nodiscard]] double integrated() const noexcept KEEL_RT;
    [[nodiscard]] double loudnessRange() const noexcept KEEL_RT;
    [[nodiscard]] double maxMomentary() const noexcept KEEL_RT;
    [[nodiscard]] double maxShortTerm() const noexcept KEEL_RT;
    [[nodiscard]] LoudnessReadings readings() const noexcept KEEL_RT;

    [[nodiscard]] bool prepared() const noexcept { return channelCount_ != 0; }
    [[nodiscard]] std::uint32_t channels() const noexcept { return channelCount_; }
    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }
    [[nodiscard]] std::uint32_t hopFrames() const noexcept { return hopFrames_; }
    [[nodiscard]] std::uint64_t framesSinceReset() const noexcept { return frames_; }
    [[nodiscard]] const KWeighting& weighting() const noexcept { return weighting_; }
    /// Bytes owned through prepare(): fixed for a configuration, never growing while processing.
    [[nodiscard]] std::size_t memoryBytes() const noexcept { return memoryBytes_; }

private:
    struct Channel {
        double shelf1 = 0.0;
        double shelf2 = 0.0;
        double highPass1 = 0.0;
        double highPass2 = 0.0;
        double energy = 0.0;
        double weight = 1.0;
    };

    template <class Sample>
    void run(const Sample* const* input, std::uint32_t frames) noexcept KEEL_RT;
    void completeSlice() noexcept KEEL_RT;
    void completeHop() noexcept KEEL_RT;
    [[nodiscard]] double windowEnergy(std::uint32_t slices) const noexcept KEEL_RT;
    [[nodiscard]] std::uint64_t nextSliceBoundary() const noexcept KEEL_RT;

    KWeighting weighting_{};
    std::unique_ptr<Channel[]> channels_;
    std::unique_ptr<double[]> ring_;
    std::unique_ptr<detail::LoudnessHistogram> blocks_;
    std::unique_ptr<detail::LoudnessHistogram> shortTerms_;
    std::array<std::uint32_t, kSlicesPerHop> sliceFrames_{};
    double sampleRate_ = 0.0;
    double momentaryScale_ = 0.0;
    double shortTermScale_ = 0.0;
    double absoluteGate_ = 0.0;
    double relativeGate_ = 0.0;
    double rangeGate_ = 0.0;
    double momentaryEnergy_ = 0.0;
    double shortTermEnergy_ = 0.0;
    double maxMomentaryEnergy_ = 0.0;
    double maxShortTermEnergy_ = 0.0;
    std::uint64_t frames_ = 0;
    std::uint64_t slices_ = 0;
    std::uint64_t runningSince_ = 0;
    std::uint64_t integrationFrames_ = 0;
    std::size_t memoryBytes_ = 0;
    std::uint32_t channelCount_ = 0;
    std::uint32_t hopFrames_ = 0;
    std::uint32_t sliceRemaining_ = 0;
    bool running_ = true;
};

} // namespace keel::dsp
