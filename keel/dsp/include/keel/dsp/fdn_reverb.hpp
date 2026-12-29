#pragma once

#include <keel/base/memory.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/dsp/smoother.hpp>

#include <array>
#include <cstdint>

namespace keel::dsp {

/// Allocation bounds and identity of an FdnReverb. Out-of-range values make prepare() fail.
///
/// sampleRate: any finite rate of at least FdnReverb::kMinSampleRate (1 Hz), so every rate a host
/// can deliver (until 2026-12-05 the window was 8 to 384 kHz). The network is specified in
/// seconds and rounded to whole frames at the prepared rate, so its times hold at every rate.
/// What changes at the ends, measured from 1 Hz to 2 MHz (fdn_reverb_test.cpp, "defined at
/// every rate"): far below audio rates the lengths reach their floors - a line is never shorter
/// than the modulation allpass's centre plus three frames, a diffuser than two frames, and the
/// damping clamp's upper bound, 0.45 fs, wins below 222 Hz - so the times there are longer than
/// asked; above, memory and reset() grow linearly with the rate (memoryBytes() with 16 lines,
/// maxSize 2 and a 2 s pre-delay: 2.1 MB at 48 kHz, 8.4 MB at 192 kHz, 67 MB at 2 MHz). prepare() fails with
/// Capacity when a line at maxSize or the pre-delay would exceed 2^30 frames (from about
/// 6 GHz at maxSize 2); rates between 2 MHz and there run the same code, unmeasured.
struct FdnReverbConfig {
    double sampleRate = 48000.0;     ///< 1 Hz and up (above); 0, negative and non-finite fail
    std::uint32_t maxFrames = 4096;  ///< largest frame count of one process() call, at least 1
    std::uint32_t lineCount = 8;     ///< 8 or 16 delay lines
    double maxSize = 2.0;            ///< largest size setting, 0.25 to 2; bounds the line memory
    double maxPreDelaySeconds = 0.5; ///< largest pre-delay, 0 to 2 s; bounds the pre-delay memory
    std::uint64_t seed = 1;          ///< the modulation's phases and rate spread derive from it
};

/// The controls. setSettings() clamps every field to its range (NaN lands on the lower bound).
struct FdnReverbSettings {
    float decaySeconds = 2.0f;     ///< T60 well below dampingHz, 0.1 to 60 s
    float highDecayRatio = 0.5f;   ///< T60 well above dampingHz divided by decaySeconds, 0.05 to 1
    float dampingHz = 4000.0f;     ///< transition frequency of the decay shelf, 100 Hz to min(20 kHz, 0.45 fs)
    float size = 1.0f;             ///< scales every line length, 0.25 to Config::maxSize
    float preDelaySeconds = 0.0f;  ///< 0 to Config::maxPreDelaySeconds
    float diffusion = 0.7f;        ///< input allpass gain as a fraction of kMaxDiffuserGain, 0 to 1
    float modulationDepth = 0.5f;  ///< delay excursion as a fraction of kMaxModulationSeconds, 0 to 1
    float modulationHz = 0.5f;     ///< 0.05 to 5 Hz (each modulated line runs within +/-15 % of it)
    float width = 1.0f;            ///< 0 is mono (both outputs equal), 1 is the network's own decorrelation
    bool freeze = false;           ///< lossless network, muted input, modulation faded out
};

/// Stereo feedback-delay-network reverberator; writes the wet signal only (the product mixes).
///
/// Threads: Control calls prepare() with processing stopped. One Realtime owner calls reset(),
/// setSettings(), process() and the observers; nothing else may run concurrently with them.
/// Memory: prepare() makes the only allocations (delay rings and a prime table, sized from the
/// Config); everything else is realtime-safe, allocation- and lock-free, with no libm calls.
/// Samples: float. Latency: 0. Tail: tailSeconds() (infinite while frozen).
///
/// Structure (docs/ALGORITHMIC_REVERB.md has the derivations and the measurements):
///   input -> pre-delay -> four Schroeder allpass diffusers per channel -> N delay lines whose
///   outputs pass a first-order absorption shelf and feed back through a normalised Hadamard
///   matrix. Line lengths are distinct primes at the prepared rate for the current size. Half the
///   lines carry a first-order allpass whose coefficient follows a seeded sine, which moves their
///   delay by up to kMaxModulationSeconds without the loss an interpolating read would add. Each
///   output is an orthogonal (Walsh) combination of the lines, each line read a few milliseconds
///   beyond its end at an offset of its own per channel: read at the same instant, the lines are
///   correlated through paths that visit the same lines in another order, and so are the outputs.
///
/// Determinism: the output is a function of the inputs, the Config and the frames at which
/// setSettings() was called, counted from reset(). Settings take effect at the first control
/// tick (every kControlInterval frames from reset()) at or after the call and ramp per sample
/// until the next tick, so block boundaries never change a sample (bit-identical for any
/// partition, including zero-frame calls). The same seed after reset() reproduces the output.
///
/// Numerical limits: a decay shorter than a few line round trips (about 0.3 s at size 1) is set
/// by the diffusion and the first reflections rather than by the absorption; one pass never
/// attenuates by more than 120 dB. Non-finite input samples are replaced by zero, and inputs are
/// clamped to +/-kInputLimit, so the network cannot be poisoned. Denormal prevention is the
/// caller's rt::DenormalGuard (docs/DSP_DESIGN.md section 1); under it the tail reaches exact zero.
class FdnReverb {
public:
    using Config = FdnReverbConfig;
    using Settings = FdnReverbSettings;

    /// The lowest Config::sampleRate prepare() accepts; there is no highest (see FdnReverbConfig).
    static constexpr double kMinSampleRate = 1.0;
    static constexpr std::uint32_t kMaxLines = 16;
    static constexpr std::uint32_t kDiffuserStages = 4;
    /// Settings are read and smoothers advance every kControlInterval frames from reset().
    static constexpr std::uint32_t kControlInterval = 32;

    static constexpr float kMinDecaySeconds = 0.1f;
    static constexpr float kMaxDecaySeconds = 60.0f;
    static constexpr float kMinHighDecayRatio = 0.05f;
    static constexpr float kMinDampingHz = 100.0f;
    static constexpr float kMaxDampingHz = 20000.0f;
    static constexpr float kMinSize = 0.25f;
    static constexpr float kMaxSizeLimit = 2.0f;
    static constexpr float kMaxPreDelayLimitSeconds = 2.0f;
    static constexpr float kMinModulationHz = 0.05f;
    static constexpr float kMaxModulationHz = 5.0f;
    /// Largest Schroeder allpass gain of the input diffusers (diffusion 1).
    static constexpr float kMaxDiffuserGain = 0.7f;
    /// Largest delay excursion of a modulated line (modulationDepth 1): 2.4 samples at 48 kHz.
    static constexpr double kMaxModulationSeconds = 50.0e-6;
    /// Line lengths at size 1 spread exponentially between these two.
    static constexpr double kShortestLineSeconds = 0.030;
    static constexpr double kLongestLineSeconds = 0.090;
    /// Output taps read each line this much beyond its end (an offset per line and per channel).
    static constexpr double kMinOutputTapSeconds = 0.001;
    static constexpr double kMaxOutputTapSeconds = 0.009;
    /// 99 % settling time of every smoothed setting (docs/DSP_DESIGN.md section 1, smoothing).
    static constexpr float kSmoothingSeconds = 0.08f;
    /// A length (size, pre-delay) approaches its target exponentially with this 99 % time and
    /// never moves faster than kMaxLengthSlew samples per sample, which bounds the pitch glide.
    static constexpr double kLengthSmoothingSeconds = 0.3;
    static constexpr double kMaxLengthSlew = 0.25;
    static constexpr float kInputLimit = 1.0e6f;

    FdnReverb() noexcept = default;
    FdnReverb(const FdnReverb&) = delete;
    FdnReverb& operator=(const FdnReverb&) = delete;

    /// Validates the Config, allocates every ring and resets. A failure (InvalidArgument,
    /// Capacity, OutOfMemory) leaves the previous preparation and state untouched. The current
    /// settings are kept and re-clamped to the new bounds.
    [[nodiscard]] base::Status prepare(const base::NonRealtime& nrt, const Config& config) noexcept;

    /// Clears every ring and state, restarts the control grid and the modulation at frame 0, and
    /// jumps every smoothed value to the current settings (no glide after a reset). It writes
    /// every ring sample, so its cost is proportional to memoryBytes() and grows with the rate.
    void reset() noexcept KEEL_RT;

    /// Stores clamped settings; they take effect at the next control tick. O(1).
    void setSettings(const Settings& settings) noexcept KEEL_RT;

    /// Renders `frames` wet frames. Inputs and outputs may alias each other exactly (in place);
    /// partial overlap is not supported. Null pointers are allowed only for frames == 0.
    /// Precondition: prepared, frames <= Config::maxFrames.
    void process(const float* inLeft, const float* inRight, float* outLeft, float* outRight,
                 std::uint32_t frames) noexcept KEEL_RT;

    [[nodiscard]] static constexpr std::uint32_t latency() noexcept { return 0; }

    /// Seconds after the input stops until the wet output is at least 90 dB below its level at
    /// that moment, estimated from the settings' targets (path delays plus 1.5 times the decay
    /// and the diffusers' ring-down); +infinity while freeze is set.
    [[nodiscard]] double tailSeconds() const noexcept KEEL_RT;

    [[nodiscard]] bool prepared() const noexcept { return storage_ != nullptr; }
    /// Bytes owned through prepare() - the rings and the prime table - fixed for a configuration,
    /// never growing while processing, 0 before the first prepare(). A product's cost model reads
    /// this rather than estimating it (High Wired Nerves asked, 2026-09-18).
    [[nodiscard]] std::size_t memoryBytes() const noexcept { return memoryBytes_; }
    [[nodiscard]] const Config& config() const noexcept { return config_; }
    /// The clamped settings most recently stored.
    [[nodiscard]] const Settings& settings() const noexcept { return settings_; }
    /// Frames processed since reset(); the control grid and the modulation count from here.
    [[nodiscard]] std::uint64_t position() const noexcept { return position_; }
    /// The length, in samples, that line `line` settles at for the size last applied at a
    /// control tick (a prime, larger than every lower line's). 0 for an invalid index.
    [[nodiscard]] std::uint32_t lineLengthTarget(std::uint32_t line) const noexcept;
    /// The length, in samples, of diffuser `stage` of `channel` (a prime). 0 for invalid indices.
    [[nodiscard]] std::uint32_t diffuserLength(std::uint32_t channel, std::uint32_t stage) const noexcept;
    /// How many samples beyond the end of line `line` output `channel` (0 left, 1 right) reads it.
    /// 0 for invalid indices.
    [[nodiscard]] std::uint32_t outputTapOffset(std::uint32_t channel, std::uint32_t line) const noexcept;
    /// The coefficient of the first-order allpass on modulated line `2 m + 1` (every odd line carries
    /// one) at the last frame processed: it follows that line's sine at the control ticks and ramps per
    /// sample in between. 0 for `m` of lineCount / 2 or more. An observer for tests: nothing else shows
    /// the modulation, whose effect on the output is too small to measure a staircase in.
    [[nodiscard]] float modulationCoefficient(std::uint32_t m) const noexcept {
        return m < lines_ / 2 ? allpass_[m] : 0.0f;
    }
    /// The energy the feedback network holds: the squares of the last samples written to each line
    /// over its current length (rounded to whole samples) plus the square of each line's shelf state.
    /// It leaves out the diffusers, the pre-delay and what the output taps read beyond each line. An
    /// odd-numbered line reads through the modulation allpass, ceil(kMaxModulationSeconds x rate) + 1
    /// samples nearer the head, so its window also counts that many samples the allpass has already
    /// taken in, and leaves out the allpass's output state. A diagnostic: it reads every line, the sum
    /// of the line lengths (at most about 16 x 2 x kLongestLineSeconds x rate: 138 000 reads at
    /// 48 kHz, 1.1 million at 384 kHz), so a test calls it between blocks, never an audio path per
    /// block. 0 before the first prepare().
    [[nodiscard]] double storedEnergy() const noexcept KEEL_RT;

private:
    struct Ring {
        std::uint32_t offset = 0; ///< first slot inside storage_
        std::uint32_t mask = 0;   ///< capacity - 1 (a power of two)
    };

    void applySettings() noexcept KEEL_RT;
    void retargetLines(float size) noexcept KEEL_RT;
    void controlTick(bool jump) noexcept KEEL_RT;
    void render(const float* inLeft, const float* inRight, float* outLeft, float* outRight,
                std::uint32_t frames) noexcept KEEL_RT;
    [[nodiscard]] float readSlot(const Ring& ring, std::uint64_t slot, float fraction) const noexcept KEEL_RT;

    Config config_{};
    Settings settings_{};
    bool settingsChanged_ = true;
    float appliedSize_ = -1.0f;

    base::UniqueAligned<float[]> storage_;
    base::UniqueAligned<std::uint64_t[]> primeBits_;
    std::uint32_t storageSize_ = 0;
    std::uint32_t primeLimit_ = 0;
    std::size_t memoryBytes_ = 0;
    std::uint32_t lines_ = 8;
    std::uint32_t allpassCenter_ = 1; ///< mean delay of a modulated line's allpass, whole samples
    std::uint32_t maxTapOffset_ = 0;  ///< largest output tap offset, samples
    float lineScale_ = 0.0f;          ///< 1 / sqrt(lines_)
    double sampleRate_ = 48000.0;
    double modulationSamples_ = 0.0;  ///< kMaxModulationSeconds at the prepared rate
    double lengthCoefficient_ = 0.0;  ///< per-tick exponential step toward a length target
    std::uint64_t position_ = 0;

    std::array<Ring, kMaxLines> lineRing_{};
    std::array<Ring, 2> preDelayRing_{};
    std::array<std::array<Ring, kDiffuserStages>, 2> diffuserRing_{};
    std::array<std::array<std::uint32_t, kDiffuserStages>, 2> diffuserDelay_{};
    std::array<double, kMaxLines> lineBaseSamples_{}; ///< length at size 1 before the prime search
    std::array<float, kMaxLines> signInLeft_{}, signInRight_{}, signOutLeft_{}, signOutRight_{};
    std::array<std::uint32_t, kMaxLines> tapLeft_{}, tapRight_{};

    // Every ramped quantity keeps its running value, the value it reaches at the next control
    // tick and its per-sample step. A tick restarts from the end value, not from the running sum,
    // so rounding never accumulates and a settled value is exactly constant.
    std::array<double, kMaxLines> length_{}, lengthEnd_{}, lengthStep_{};
    std::array<std::uint32_t, kMaxLines> lengthTarget_{};
    std::array<float, kMaxLines> b0_{}, b1_{}, a1_{};
    std::array<float, kMaxLines> b0End_{}, b1End_{}, a1End_{};
    std::array<float, kMaxLines> b0Step_{}, b1Step_{}, a1Step_{};
    std::array<float, kMaxLines> shelfState_{};
    std::array<float, kMaxLines> lineOut_{};

    // Per modulated line (the odd lines): allpass coefficient, its input and output history, and
    // the sine's phase in turns, its rate ratio and its phase at reset.
    std::array<float, kMaxLines / 2> allpass_{}, allpassEnd_{}, allpassStep_{};
    std::array<float, kMaxLines / 2> allpassIn_{}, allpassOut_{};
    std::array<double, kMaxLines / 2> lfoPhase_{}, lfoRatio_{}, lfoStart_{};

    double preDelay_ = 0.0, preDelayEnd_ = 0.0, preDelayStep_ = 0.0;
    std::uint32_t preDelayTarget_ = 0;
    float diffuserGain_ = 0.0f, diffuserGainEnd_ = 0.0f, diffuserGainStep_ = 0.0f;
    float inputGain_ = 0.0f, inputGainEnd_ = 0.0f, inputGainStep_ = 0.0f;
    float mixDirect_ = 1.0f, mixDirectEnd_ = 1.0f, mixDirectStep_ = 0.0f;
    float mixCross_ = 0.0f, mixCrossEnd_ = 0.0f, mixCrossStep_ = 0.0f;

    // Smoothed at the control rate: amplitude loss below and above the damping frequency in
    // nepers per sample, the freeze amount, the prewarped damping frequency, and the rest.
    ExpSmoother lossLow_, lossHigh_, freeze_, warp_, diffusion_, depth_, rate_, width_;
};

} // namespace keel::dsp
