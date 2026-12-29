#pragma once

#include <keel/base/memory.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/dsp/dynamics_types.hpp>
#include <keel/dsp/peak_window.hpp>
#include <keel/dsp/true_peak.hpp>

#include <array>
#include <cstdint>
#include <memory>

namespace keel::dsp {

/// What a LookaheadLimiter holds under its ceiling.
enum class LimiterDetection : std::uint8_t {
    SamplePeak, ///< every output sample
    TruePeak, ///< the oversampled points of ITU-R BS.1770 Annex 2 (dsp::TruePeakDetector), within a declared
              ///< bound
};

/// Allocation bounds and identity of a LookaheadLimiter. Out-of-range values make prepare() fail. The
/// lookahead and the detection set the latency, so both are fixed for a preparation.
struct LookaheadLimiterConfig {
    double sampleRate = 48000.0;     ///< 8 kHz to 768 kHz
    std::uint32_t channels = 2;      ///< 1 to 64
    double lookaheadSeconds = 0.005; ///< 1 ms to 100 ms, rounded to whole frames
    LimiterDetection detection = LimiterDetection::SamplePeak;
};

/// The controls. setSettings() clamps every field to its range (NaN lands on the lower bound).
struct LookaheadLimiterSettings {
    float ceilingDb = -1.0f;             ///< -60 to +12 dBFS
    float releaseSeconds = 0.050f;       ///< time constant of the recovery in dB, 0 to 10 s
    ChannelLink link = ChannelLink::Max; ///< Off, or Max (Mean counts as Max)
};

/// Lookahead peak limiter for 1 to 64 channels: the output stays at or below the ceiling.
///
/// Threads: Control calls prepare() with processing stopped. One Realtime owner calls reset(),
/// setSettings(), process() and the observers; nothing else may run concurrently with them.
/// Memory: prepare() makes the only allocations: per channel an audio ring of bit_ceil(latency + 1)
/// samples, two gain rings of bit_ceil(lookahead + 2) samples and a PeakWindow of lookahead + 1
/// entries, plus the TruePeakDetector in TruePeak mode. Nothing else allocates, locks or calls libm.
/// Samples: float. Latency: latency() = lookaheadFrames() + detectorLatency(). Tail: the same.
///
/// Gain path (docs/DYNAMICS.md section 9), per channel and per frame, with L = lookaheadFrames():
///   r = min(1, ceiling (1 - 2^-22) / peak), the required gain of the frame's peak (its magnitude, or
///   in TruePeak mode the detector's reading of the same sample and the three points after it);
///   m = the minimum of r over the last L + 1 frames (PeakWindow, Minimum);
///   h = min(m, the previous attenuation released toward 0 dB with the release time constant, in log2
///   units, so a recovery takes the same time from any depth);
///   a = the mean of h over the last L + 1 frames (a running sum re-added from its ring every L + 1
///   frames), capped at the r of the frame it multiplies, so the gain reaches every requirement at the
///   sample that needs it, and moves at most 1 / (L + 1) per sample.
/// With link Max every channel takes the smallest channel gain, which keeps every channel under the
/// ceiling; the link glides between the channel's own gain and that minimum, which never exceeds the own.
///
/// Guarantee (SamplePeak and TruePeak): every output sample's magnitude is at or below ceilingGain() as it
/// was in the frame that read the sample's peak (the frame it entered in SamplePeak mode, detectorLatency()
/// frames later in TruePeak mode), in float arithmetic, with no tolerance: the 2^-22 relative margin
/// (-2.1e-6 dB) absorbs the rounding of the division, the conversion and the final product. In TruePeak
/// mode the output's oversampled points can exceed the ceiling, because the gain varies across the
/// interpolation kernel; docs/DYNAMICS.md section 9 declares the measured bound.
///
/// Determinism: the output is a function of the inputs, the Config and the frames at which
/// setSettings() was called, counted from reset(). Settings take effect at the first control tick
/// (every kControlInterval frames from reset()) at or after the call; the ceiling (in dB) and the link
/// glide through two cascaded smoothers of kSmoothingSeconds and ramp per sample in between; the release
/// time applies at the tick. Output is bit-identical for every block partition, zero-frame calls included.
///
/// Numerical limits: a non-finite input sample is replaced by zero; a reading that overflows the detector
/// counts as infinite (gain zero). Denormal prevention is the caller's rt::DenormalGuard; the release
/// snaps to 0 dB once it is within kReleaseSnapLog2 of it, so a limiter at rest applies exactly unity.
class LookaheadLimiter {
public:
    using Config = LookaheadLimiterConfig;
    using Settings = LookaheadLimiterSettings;

    static constexpr std::uint32_t kMaxChannels = 64;
    static constexpr double kMinSampleRate = 8000.0;
    static constexpr double kMaxSampleRate = 768000.0;
    static constexpr double kMinLookaheadSeconds = 0.001;
    static constexpr double kMaxLookaheadSeconds = 0.1;
    static constexpr float kMinCeilingDb = -60.0f;
    static constexpr float kMaxCeilingDb = 12.0f;
    static constexpr float kMaxReleaseSeconds = 10.0f;
    /// Settings are read and glides advance every kControlInterval frames from reset().
    static constexpr std::uint32_t kControlInterval = 32;
    /// 99 % settling time of one stage of the ceiling and link glides.
    static constexpr float kSmoothingSeconds = 0.05f;
    /// The required gain aims this fraction of the ceiling: 1 - 2^-22.
    static constexpr double kCeilingMargin = 1.0 - 0x1p-22;
    /// An attenuation below this many log2 units (5.7e-6 dB) snaps to none.
    static constexpr double kReleaseSnapLog2 = 0x1p-20;

    LookaheadLimiter() noexcept;
    ~LookaheadLimiter();
    LookaheadLimiter(const LookaheadLimiter&) = delete;
    LookaheadLimiter& operator=(const LookaheadLimiter&) = delete;

    /// Validates the Config, allocates and resets. A failure (InvalidArgument, OutOfMemory) leaves the
    /// previous preparation and state untouched. The current settings are kept.
    ///
    /// **A rate outside [kMinSampleRate, kMaxSampleRate] is refused, and hosts do ask for one.** The
    /// VST3 validator's Process Format test ends its sweep on odd rates, 1234.5678 Hz first. A product
    /// that hands this refusal straight back from its own configure fails to LOAD there, which is what
    /// EARTHQUAKE did (45 of 47 validator tests, 2026-09-23, fixed product-side): decide what the
    /// product does without its limiter at such a rate - bypass it, or run unprotected and say so -
    /// rather than propagating it. No ordinary rate reaches the edge, so nothing else will show it.
    [[nodiscard]] base::Status prepare(const base::NonRealtime& nrt, const Config& config) noexcept;

    /// Clears the rings, windows, detector, attenuations and readings, restarts the control grid at
    /// frame 0 and jumps the ceiling and the link to the current settings.
    void reset() noexcept KEEL_RT;

    /// Stores clamped settings; they take effect at the next control tick. O(1).
    void setSettings(const Settings& settings) noexcept KEEL_RT;

    /// Limits `frames` frames. inputs and outputs hold config().channels pointers; an output may be the
    /// same buffer as any input. Null pointers are allowed only when frames is zero.
    /// Precondition: prepared.
    void process(const float* const* inputs, float* const* outputs, std::uint32_t frames) noexcept KEEL_RT;

    /// Frames between an input and its output.
    [[nodiscard]] std::uint32_t latency() const noexcept { return lookahead_ + detectorLatency_; }
    /// The lookahead in frames: the attack ramp and the hold are one frame longer.
    [[nodiscard]] std::uint32_t lookaheadFrames() const noexcept { return lookahead_; }
    /// The true-peak detector's alignment delay (0 in SamplePeak mode and from 176.4 kHz on).
    [[nodiscard]] std::uint32_t detectorLatency() const noexcept { return detectorLatency_; }

    /// The linear ceiling at the last frame processed (exactly 10^(ceilingDb / 20) in double once settled).
    [[nodiscard]] double ceilingGain() const noexcept { return ceiling_; }

    /// The largest current and block-maximum reduction across channels, from the gains applied.
    [[nodiscard]] GainReductionReading reduction() const noexcept KEEL_RT;
    /// One channel's readings; zeros for an invalid index.
    [[nodiscard]] GainReductionReading reduction(std::uint32_t channel) const noexcept KEEL_RT;

    [[nodiscard]] bool prepared() const noexcept { return storage_ != nullptr; }
    [[nodiscard]] const Config& config() const noexcept { return config_; }
    /// The clamped settings most recently stored.
    [[nodiscard]] const Settings& settings() const noexcept { return settings_; }
    /// Frames processed since reset(); the control grid counts from here.
    [[nodiscard]] std::uint64_t position() const noexcept { return position_; }

private:
    using Glide = detail::CascadeGlide;

    void applySettings() noexcept KEEL_RT;
    void controlTick(bool jump) noexcept KEEL_RT;
    void render(const float* const* inputs, float* const* outputs, std::uint32_t offset,
                std::uint32_t frames) noexcept KEEL_RT;

    Config config_{};
    Settings settings_{};
    bool settingsChanged_ = true;

    // Per channel, stride_ floats: the audio ring (audioSize_), then the required gains and the held
    // gains (gainSize_ each). Rings are indexed by the frame position masked to their power-of-two size.
    base::UniqueAligned<float[]> storage_;
    std::unique_ptr<PeakWindow<float>[]> windows_;
    std::unique_ptr<TruePeakDetector<float>> truePeak_;
    std::uint32_t stride_ = 0;
    std::uint32_t audioSize_ = 0;
    std::uint32_t gainSize_ = 0;
    std::uint32_t lookahead_ = 0;
    std::uint32_t box_ = 1; ///< lookahead_ + 1: the hold and the average
    double inverseBox_ = 1.0;
    std::uint32_t detectorLatency_ = 0;
    std::uint32_t resumCountdown_ = 1; ///< frames until the running sums are re-added from their rings
    std::uint64_t position_ = 0;

    double keep_ = 0.0; ///< per-sample factor of the attenuation while releasing
    double ceiling_ = 1.0, ceilingEnd_ = 1.0, ceilingStep_ = 0.0;
    float mix_ = 1.0f, mixEnd_ = 1.0f, mixStep_ = 0.0f;
    Glide ceilingGlide_, mixGlide_;

    std::array<double, kMaxChannels> attenuation_{}; ///< log2 units, >= 0
    std::array<double, kMaxChannels> sum_{};
    std::array<float, kMaxChannels> previousNeed_{}; ///< TruePeak: the last reading's own requirement
    std::array<float, kMaxChannels> own_{};
    std::array<float, kMaxChannels> gainNow_{};
    std::array<float, kMaxChannels> gainLeast_{};
};

} // namespace keel::dsp
