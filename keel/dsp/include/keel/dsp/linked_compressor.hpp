#pragma once

#include <keel/base/memory.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/dsp/dynamics_types.hpp>
#include <keel/dsp/filters.hpp>
#include <keel/dsp/level_detector.hpp>
#include <keel/dsp/smoother.hpp>

#include <array>
#include <cstdint>

namespace keel::dsp {

/// Allocation bounds and identity of a LinkedCompressor. Out-of-range values make prepare() fail.
struct LinkedCompressorConfig {
    double sampleRate = 48000.0;          ///< 8 kHz to 768 kHz
    std::uint32_t channels = 2;           ///< 1 to 64
    std::uint32_t sidechainChannels = 0;  ///< external key channels process() accepts, 0 to 64
    double maxLookaheadSeconds = 0.0;     ///< 0 to 0.5 s; bounds the delay memory
};

/// The controls. setSettings() clamps every field to its range (NaN lands on the lower bound).
struct LinkedCompressorSettings {
    float thresholdDb = -18.0f;       ///< -120 to +24 dB
    float ratio = 4.0f;               ///< 1 to +infinity
    float kneeDb = 6.0f;              ///< 0 to 48 dB, centred on the threshold
    float attackSeconds = 0.005f;     ///< time constant of a rising gain reduction, 0 to 10 s
    float releaseSeconds = 0.100f;    ///< time constant of a falling gain reduction, 0 to 60 s
    LevelDetection detection = LevelDetection::Peak;
    float rmsSeconds = 0.030f;        ///< mean-square time constant for Rms detection, 0.1 ms to 10 s
    ChannelLink link = ChannelLink::Max;
    float makeupDb = 0.0f;            ///< -24 to +48 dB
    float lookaheadSeconds = 0.0f;    ///< 0 to Config::maxLookaheadSeconds; delays the audio
    float sidechainHighPassHz = 0.0f; ///< 0 (off), else 10 Hz to min(20 kHz, 0.45 rate); detector only
};

/// Feed-forward downward compressor for 1 to 64 channels with channel linking, an optional external
/// key, a key high-pass and lookahead.
///
/// Threads: Control calls prepare() with processing stopped. One Realtime owner calls reset(),
/// setSettings(), process() and the observers; nothing else may run concurrently with them. The owner
/// copies reduction() out through its own rt primitive when another thread shows it.
/// Memory: prepare() makes the only allocation, the lookahead rings (channels times a power of two of
/// at least maxLookahead + 1 samples). Everything else allocates, locks and calls libm nothing.
/// Samples: float. Latency: latency() frames. Tail: the same (the delayed audio).
///
/// Structure (docs/DYNAMICS.md section 5): per channel, the key (the input, or external key channel
/// c mod sidechainChannels) passes the optional high-pass and a LevelDetector's measurement stage;
/// linking combines the powers; the level in dB meets the soft-knee curve of GainReductionCurve; each
/// channel's LevelDetector follows the resulting gain reduction with the attack and release time
/// constants (log-domain smoothing after the curve, Giannoulis, Massberg and Reiss, JAES 2012); the
/// gain 10^((makeup - reduction) / 20) multiplies the input delayed by the lookahead.
///
/// Determinism: the output is a function of the inputs, the Config and the frames at which
/// setSettings() was called, counted from reset(). Settings take effect at the first control tick
/// (every kControlInterval frames from reset()) at or after the call. Threshold, knee, ratio (as the
/// slope 1 - 1/ratio), makeup, the Peak-to-Rms mix, the two link mixes and the key high-pass frequency
/// (in octaves) glide through two cascaded smoothers of kSmoothingSeconds (99 %) each at the ticks and
/// ramp per sample in between, so no setting steps the key level or the gain. Time constants apply at
/// the tick (the followers keep their state). A lookahead change crossfades the delayed audio along a
/// smoothstep over lookaheadFadeFrames() frames from a tick; a further change waits for the fade.
/// Output is bit-identical for every block partition, including zero-frame calls.
///
/// Numerical limits: a non-finite input sample is replaced by zero in the audio and in the key; keys
/// are limited to +/-1e6 for detection. Denormal prevention is the caller's rt::DenormalGuard
/// (docs/DSP_DESIGN.md section 1); the key high-pass adds dsp::kAntiDenormal like every svfTick().
class LinkedCompressor {
public:
    using Config = LinkedCompressorConfig;
    using Settings = LinkedCompressorSettings;

    static constexpr std::uint32_t kMaxChannels = 64;
    static constexpr double kMinSampleRate = 8000.0;
    static constexpr double kMaxSampleRate = 768000.0;
    static constexpr double kMaxLookaheadLimitSeconds = 0.5;
    /// Settings are read and smoothers advance every kControlInterval frames from reset().
    static constexpr std::uint32_t kControlInterval = 32;
    /// 99 % settling time of the smoothed settings (docs/DSP_DESIGN.md section 1, smoothing).
    static constexpr float kSmoothingSeconds = 0.05f;
    /// A lookahead change crossfades over this time rounded up to whole control intervals.
    static constexpr double kLookaheadFadeSeconds = 0.005;
    static constexpr float kMinMakeupDb = -24.0f;
    static constexpr float kMaxMakeupDb = 48.0f;
    static constexpr float kMinSidechainHz = 10.0f;
    static constexpr float kMaxSidechainHz = 20000.0f;
    static constexpr double kMaxSidechainRatio = 0.45;
    /// Switching the key high-pass on glides it up from this frequency, and switching it off glides it
    /// down to here before it stops, where it is transparent to any key above 20 Hz (3e-5 dB).
    static constexpr float kSidechainRestHz = 1.0f;

    LinkedCompressor() noexcept = default;
    LinkedCompressor(const LinkedCompressor&) = delete;
    LinkedCompressor& operator=(const LinkedCompressor&) = delete;

    /// Validates the Config, allocates the rings and resets. A failure (InvalidArgument, OutOfMemory)
    /// leaves the previous preparation and state untouched. The current settings are kept and
    /// re-clamped to the new bounds.
    [[nodiscard]] base::Status prepare(const base::NonRealtime& nrt, const Config& config) noexcept;

    /// Clears the rings, filters, detectors and readings, restarts the control grid at frame 0 and
    /// jumps every smoothed value and the lookahead to the current settings.
    void reset() noexcept KEEL_RT;

    /// Stores clamped settings; they take effect at the next control tick. O(1).
    void setSettings(const Settings& settings) noexcept KEEL_RT;

    /// Compresses `frames` frames. inputs and outputs hold config().channels pointers; an output may
    /// be the same buffer as any input, and a key may be the same buffer as any input or output. A
    /// non-null `sidechain` holds config().sidechainChannels pointers and replaces the inputs as the
    /// key for this call. Null pointers are allowed only when frames is zero.
    /// Precondition: prepared; sidechain is null when config().sidechainChannels is 0.
    void process(const float* const* inputs, float* const* outputs, std::uint32_t frames,
                 const float* const* sidechain = nullptr) noexcept KEEL_RT;

    /// Frames between an input and its output: the lookahead in frames (the target of a fade in flight).
    [[nodiscard]] std::uint32_t latency() const noexcept { return lookahead_; }

    /// The largest current and block-maximum reduction across channels.
    [[nodiscard]] GainReductionReading reduction() const noexcept KEEL_RT;
    /// One channel's readings; zeros for an invalid index.
    [[nodiscard]] GainReductionReading reduction(std::uint32_t channel) const noexcept KEEL_RT;

    [[nodiscard]] bool prepared() const noexcept { return ring_ != nullptr; }
    [[nodiscard]] const Config& config() const noexcept { return config_; }
    /// The clamped settings most recently stored.
    [[nodiscard]] const Settings& settings() const noexcept { return settings_; }
    /// Frames processed since reset(); the control grid counts from here.
    [[nodiscard]] std::uint64_t position() const noexcept { return position_; }
    /// Frames of the lookahead crossfade at the prepared rate (whole control intervals).
    [[nodiscard]] std::uint32_t lookaheadFadeFrames() const noexcept { return fadeFrames_; }

private:
    void applySettings() noexcept KEEL_RT;
    void controlTick(bool jump) noexcept KEEL_RT;
    void designHighPass(float hz) noexcept KEEL_RT;
    void render(const float* const* inputs, float* const* outputs, const float* const* sidechain,
                std::uint32_t offset, std::uint32_t frames) noexcept KEEL_RT;

    Config config_{};
    Settings settings_{};
    bool settingsChanged_ = true;
    base::UniqueAligned<float[]> ring_;
    std::uint32_t ringMask_ = 0;
    std::uint32_t ringSize_ = 1;
    std::uint32_t maxLookahead_ = 0;
    std::uint32_t fadeFrames_ = kControlInterval;
    std::uint64_t position_ = 0;
    double inverseChannels_ = 1.0;

    // Lookahead: the delay in use, the delay a fade leaves, frames left in the fade, and the target.
    std::uint32_t lookahead_ = 0;
    std::uint32_t fadeFrom_ = 0;
    std::uint32_t fadeLeft_ = 0;
    std::uint32_t lookaheadTarget_ = 0;

    bool highPassOn_ = false; ///< the key high-pass runs (it rests at kSidechainRestHz before stopping)
    float highPassHz_ = 0.0f; ///< frequency of the coefficients in use
    SvfCoefficients highPassCoefficients_{};

    // Per-sample ramps between control ticks: value, value at the next tick, step per sample. The
    // mixes run from 0 to 1: detection Peak to Rms, link Off to linked, and linked Max to Mean.
    float threshold_ = 0.0f, thresholdEnd_ = 0.0f, thresholdStep_ = 0.0f;
    float halfKnee_ = 0.0f, halfKneeEnd_ = 0.0f, halfKneeStep_ = 0.0f;
    float slope_ = 0.0f, slopeEnd_ = 0.0f, slopeStep_ = 0.0f;
    float makeup_ = 0.0f, makeupEnd_ = 0.0f, makeupStep_ = 0.0f;
    float rmsMix_ = 0.0f, rmsMixEnd_ = 0.0f, rmsMixStep_ = 0.0f;
    float linkMix_ = 0.0f, linkMixEnd_ = 0.0f, linkMixStep_ = 0.0f;
    float meanMix_ = 0.0f, meanMixEnd_ = 0.0f, meanMixStep_ = 0.0f;
    using Glide = detail::CascadeGlide;
    Glide thresholdGlide_, halfKneeGlide_, slopeGlide_, makeupGlide_, rmsGlide_, linkGlide_, meanGlide_;
    Glide highPassGlide_; ///< log2 of the key high-pass frequency; ticks only while the filter runs

    std::array<LevelDetector, kMaxChannels> detectors_{};
    std::array<SvfState, kMaxChannels> highPass_{};
    std::array<double, kMaxChannels> power_{};
    std::array<float, kMaxChannels> reductionNow_{};
    std::array<float, kMaxChannels> reductionMax_{};
};

} // namespace keel::dsp
