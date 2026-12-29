#include <keel/dsp/linked_compressor.hpp>

#include <keel/base/assert.hpp>
#include <keel/dsp/conversions.hpp>
#include <keel/dsp/gain_reduction_curve.hpp>
#include <keel/dsp/math.hpp>

#include <bit>
#include <limits>
#include <utility>

namespace keel::dsp {
namespace {

// Magnitudes a key may reach before the high-pass and the detector (+120 dBFS).
constexpr float kKeyLimit = LevelDetector::kInputLimit;
constexpr double kInverseSqrt2 = 0.70710678118654752;

// NaN fails the first comparison and lands on the lower bound.
[[nodiscard]] float clampOrLow(float value, float low, float high) noexcept {
    const float raised = value > low ? value : low;
    return raised < high ? raised : high;
}

[[nodiscard]] float finiteOrZero(float x) noexcept {
    const float magnitude = x < 0.0f ? -x : x;
    return magnitude <= std::numeric_limits<float>::max() ? x : 0.0f;
}

[[nodiscard]] float limitKey(float x) noexcept {
    const float finite = finiteOrZero(x);
    return finite > kKeyLimit ? kKeyLimit : (finite < -kKeyLimit ? -kKeyLimit : finite);
}

// Starts a per-sample ramp from where the previous interval aimed to `next`, or jumps (reset).
void ramp(float& value, float& end, float& step, float next, bool jump) noexcept {
    value = jump ? next : end;
    end = next;
    step = (next - value) / static_cast<float>(LinkedCompressor::kControlInterval);
}

struct SineCosine {
    double sine;
    double cosine;
};

// sin x and cos x for |x| <= 1.42 by their Taylor series in Horner form, without libm: 16 terms leave
// a truncation below 1.42^33 / 33!, about 1e-32.
[[nodiscard]] SineCosine sineCosine(double x) noexcept {
    const double squared = x * x;
    double sine = 1.0;   // sin x = x (1 - x^2/(2*3) (1 - x^2/(4*5) (...)))
    double cosine = 1.0; // cos x = 1 - x^2/(1*2) (1 - x^2/(3*4) (...))
    for (int k = 16; k >= 1; --k) {
        const auto twice = static_cast<double>(2 * k);
        sine = 1.0 - squared / (twice * (twice + 1.0)) * sine;
        cosine = 1.0 - squared / ((twice - 1.0) * twice) * cosine;
    }
    return {x * sine, cosine};
}

[[nodiscard]] LinkedCompressorSettings clampSettings(const LinkedCompressorSettings& in,
                                                     const LinkedCompressorConfig& config) noexcept {
    LinkedCompressorSettings out = in;
    out.thresholdDb =
        clampOrLow(in.thresholdDb, GainReductionCurve::kMinThresholdDb, GainReductionCurve::kMaxThresholdDb);
    out.ratio = in.ratio >= 1.0f ? in.ratio : 1.0f;
    out.kneeDb = clampOrLow(in.kneeDb, 0.0f, GainReductionCurve::kMaxKneeDb);
    out.attackSeconds = clampOrLow(in.attackSeconds, 0.0f, LevelDetector::kMaxAttackSeconds);
    out.releaseSeconds = clampOrLow(in.releaseSeconds, 0.0f, LevelDetector::kMaxReleaseSeconds);
    out.detection = in.detection == LevelDetection::Rms ? LevelDetection::Rms : LevelDetection::Peak;
    out.rmsSeconds = clampOrLow(in.rmsSeconds, LevelDetector::kMinRmsSeconds, LevelDetector::kMaxRmsSeconds);
    out.link = (in.link == ChannelLink::Max || in.link == ChannelLink::Mean) ? in.link : ChannelLink::Off;
    out.makeupDb = clampOrLow(in.makeupDb, LinkedCompressor::kMinMakeupDb, LinkedCompressor::kMaxMakeupDb);
    out.lookaheadSeconds = clampOrLow(in.lookaheadSeconds, 0.0f, static_cast<float>(config.maxLookaheadSeconds));
    const auto nyquistLimit = static_cast<float>(LinkedCompressor::kMaxSidechainRatio * config.sampleRate);
    const float highest =
        nyquistLimit < LinkedCompressor::kMaxSidechainHz ? nyquistLimit : LinkedCompressor::kMaxSidechainHz;
    out.sidechainHighPassHz = in.sidechainHighPassHz > 0.0f
                                  ? clampOrLow(in.sidechainHighPassHz, LinkedCompressor::kMinSidechainHz, highest)
                                  : 0.0f;
    return out;
}

} // namespace

base::Status LinkedCompressor::prepare(const base::NonRealtime& nrt, const Config& config) noexcept {
    const bool valid = config.sampleRate >= kMinSampleRate && config.sampleRate <= kMaxSampleRate &&
                       config.channels >= 1 && config.channels <= kMaxChannels &&
                       config.sidechainChannels <= kMaxChannels && config.maxLookaheadSeconds >= 0.0 &&
                       config.maxLookaheadSeconds <= kMaxLookaheadLimitSeconds;
    if (!valid) {
        return base::baseError(base::BaseError::InvalidArgument, "invalid LinkedCompressor configuration");
    }
    const auto maxLookahead = static_cast<std::uint32_t>(config.maxLookaheadSeconds * config.sampleRate + 0.5);
    const std::uint32_t ringSize = std::bit_ceil(maxLookahead + 1);
    auto ring = base::allocateAlignedArray<float>(nrt, std::size_t{ringSize} * config.channels);
    if (!ring) {
        return base::baseError(base::BaseError::OutOfMemory, "LinkedCompressor ring allocation failed");
    }
    std::array<LevelDetector, kMaxChannels> detectors{};
    for (std::uint32_t channel = 0; channel < config.channels; ++channel) {
        if (!detectors[channel].prepare(nrt, {config.sampleRate})) {
            return base::baseError(base::BaseError::InvalidArgument, "LinkedCompressor detector rate rejected");
        }
    }

    // Everything that can fail has succeeded: commit.
    ring_ = std::move(ring);
    ringSize_ = ringSize;
    ringMask_ = ringSize - 1;
    maxLookahead_ = maxLookahead;
    config_ = config;
    detectors_ = detectors;
    inverseChannels_ = 1.0 / static_cast<double>(config.channels);
    const double intervals = kLookaheadFadeSeconds * config.sampleRate / static_cast<double>(kControlInterval);
    auto wholeIntervals = static_cast<std::uint32_t>(intervals);
    wholeIntervals += static_cast<double>(wholeIntervals) < intervals ? 1u : 0u;
    fadeFrames_ = kControlInterval * (wholeIntervals < 1 ? 1u : wholeIntervals);
    for (Glide* glide : {&thresholdGlide_, &halfKneeGlide_, &slopeGlide_, &makeupGlide_, &rmsGlide_, &linkGlide_,
                         &meanGlide_, &highPassGlide_}) {
        glide->configure(kSmoothingSeconds, config.sampleRate, static_cast<Frames>(kControlInterval));
    }
    settings_ = clampSettings(settings_, config_);
    highPassOn_ = false;
    settingsChanged_ = true;
    reset();
    return {};
}

void LinkedCompressor::reset() noexcept KEEL_RT {
    KEEL_EXPECT(prepared());
    if (!prepared()) {
        return;
    }
    float* const ring = ring_.get();
    const std::size_t samples = std::size_t{ringSize_} * config_.channels;
    for (std::size_t sample = 0; sample < samples; ++sample) {
        ring[sample] = 0.0f;
    }
    for (std::uint32_t channel = 0; channel < config_.channels; ++channel) {
        detectors_[channel].reset(0.0);
        highPass_[channel] = SvfState{};
        power_[channel] = 0.0;
        reductionNow_[channel] = 0.0f;
        reductionMax_[channel] = 0.0f;
    }
    position_ = 0;
    applySettings();
    settingsChanged_ = false;
    for (Glide* glide : {&thresholdGlide_, &halfKneeGlide_, &slopeGlide_, &makeupGlide_, &rmsGlide_, &linkGlide_,
                         &meanGlide_, &highPassGlide_}) {
        glide->snap();
    }
    lookahead_ = lookaheadTarget_;
    fadeFrom_ = lookaheadTarget_;
    fadeLeft_ = 0;
    controlTick(true);
}

void LinkedCompressor::setSettings(const Settings& settings) noexcept KEEL_RT {
    settings_ = clampSettings(settings, config_);
    settingsChanged_ = true;
}

void LinkedCompressor::applySettings() noexcept KEEL_RT {
    thresholdGlide_.setTarget(settings_.thresholdDb);
    halfKneeGlide_.setTarget(0.5f * settings_.kneeDb);
    slopeGlide_.setTarget(GainReductionCurve::slopeForRatio(settings_.ratio));
    makeupGlide_.setTarget(settings_.makeupDb);
    rmsGlide_.setTarget(settings_.detection == LevelDetection::Rms ? 1.0f : 0.0f);
    // Off keeps the Max-to-Mean mix where it was, so Mean -> Off -> Mean never sweeps through Max.
    linkGlide_.setTarget(settings_.link == ChannelLink::Off ? 0.0f : 1.0f);
    if (settings_.link != ChannelLink::Off) {
        meanGlide_.setTarget(settings_.link == ChannelLink::Mean ? 1.0f : 0.0f);
    }

    // The detectors always run their mean square; the Peak-to-Rms mix chooses what the curve reads.
    const LevelDetectorSettings timing{LevelDetection::Rms, settings_.attackSeconds, settings_.releaseSeconds,
                                       settings_.rmsSeconds};
    const LevelDetectorSettings& current = detectors_[0].settings();
    if (current.detection != LevelDetection::Rms || timing.attackSeconds != current.attackSeconds ||
        timing.releaseSeconds != current.releaseSeconds || timing.rmsSeconds != current.rmsSeconds) {
        for (std::uint32_t channel = 0; channel < config_.channels; ++channel) {
            detectors_[channel].setSettings(timing);
        }
    }

    // The key high-pass starts from rest (kSidechainRestHz, clear state) and glides in octaves; switched
    // off, it glides back to rest and stops at the tick that finds it settled there.
    if (settings_.sidechainHighPassHz > 0.0f) {
        if (!highPassOn_) {
            highPassOn_ = true;
            for (std::uint32_t channel = 0; channel < config_.channels; ++channel) {
                highPass_[channel] = SvfState{};
            }
            highPassGlide_.jump(fastLog2(kSidechainRestHz));
            designHighPass(kSidechainRestHz);
        }
        highPassGlide_.setTarget(fastLog2(settings_.sidechainHighPassHz));
    } else if (highPassOn_) {
        highPassGlide_.setTarget(fastLog2(kSidechainRestHz));
    }

    const double frames = static_cast<double>(settings_.lookaheadSeconds) * config_.sampleRate + 0.5;
    const auto target = static_cast<std::uint32_t>(frames);
    lookaheadTarget_ = target < maxLookahead_ ? target : maxLookahead_;
}

void LinkedCompressor::controlTick(bool jump) noexcept KEEL_RT {
    if (settingsChanged_) {
        applySettings();
        settingsChanged_ = false;
    }
    ramp(threshold_, thresholdEnd_, thresholdStep_, thresholdGlide_.tick(), jump);
    ramp(halfKnee_, halfKneeEnd_, halfKneeStep_, halfKneeGlide_.tick(), jump);
    ramp(slope_, slopeEnd_, slopeStep_, slopeGlide_.tick(), jump);
    ramp(makeup_, makeupEnd_, makeupStep_, makeupGlide_.tick(), jump);
    ramp(rmsMix_, rmsMixEnd_, rmsMixStep_, rmsGlide_.tick(), jump);
    ramp(linkMix_, linkMixEnd_, linkMixStep_, linkGlide_.tick(), jump);
    ramp(meanMix_, meanMixEnd_, meanMixStep_, meanGlide_.tick(), jump);
    if (highPassOn_) {
        const float octave = highPassGlide_.tick();
        if (settings_.sidechainHighPassHz <= 0.0f && highPassGlide_.settled()) {
            highPassOn_ = false;
        } else {
            const float hz = fastPow2(octave);
            if (hz != highPassHz_) {
                designHighPass(hz);
            }
        }
    }
    // A lookahead change starts a crossfade at a tick; one in flight finishes first.
    if (fadeLeft_ == 0 && lookaheadTarget_ != lookahead_) {
        fadeFrom_ = jump ? lookaheadTarget_ : lookahead_;
        lookahead_ = lookaheadTarget_;
        fadeLeft_ = jump ? 0 : fadeFrames_;
    }
}

// The Butterworth high-pass (k = 1/Q = sqrt 2) as a topology-preserving state-variable filter: the
// bilinear transform with prewarping of s^2 / (s^2 + sqrt(2) s + 1), the same response as the RBJ
// cookbook high-pass, but with coefficients that neither cancel nor leave the unit circle in float at
// low cutoffs and high rates, and that tolerate a change at every tick (docs/DYNAMICS.md section 5).
// tan(pi f / rate) comes from the series of sin and cos (pi f / rate <= 0.45 pi < 1.42) instead of libm.
void LinkedCompressor::designHighPass(float hz) noexcept KEEL_RT {
    const SineCosine angle = sineCosine(kPiD * static_cast<double>(hz) / config_.sampleRate);
    const double g = angle.sine / angle.cosine;
    const double k = 1.0 / kInverseSqrt2;
    const double a1 = 1.0 / (1.0 + g * (g + k));
    const double a2 = g * a1;
    highPassCoefficients_.a1 = static_cast<float>(a1);
    highPassCoefficients_.a2 = static_cast<float>(a2);
    highPassCoefficients_.a3 = static_cast<float>(g * a2);
    highPassCoefficients_.k = static_cast<float>(k);
    highPassHz_ = hz;
}

void LinkedCompressor::process(const float* const* inputs, float* const* outputs, std::uint32_t frames,
                               const float* const* sidechain) noexcept KEEL_RT {
    if (frames == 0) {
        return;
    }
    KEEL_EXPECT(prepared());
    if (!prepared()) {
        return;
    }
    bool valid = inputs != nullptr && outputs != nullptr;
    for (std::uint32_t channel = 0; valid && channel < config_.channels; ++channel) {
        valid = inputs[channel] != nullptr && outputs[channel] != nullptr;
    }
    KEEL_EXPECT(sidechain == nullptr || config_.sidechainChannels != 0);
    const float* const* key = config_.sidechainChannels != 0 ? sidechain : nullptr;
    for (std::uint32_t channel = 0; valid && key != nullptr && channel < config_.sidechainChannels; ++channel) {
        valid = key[channel] != nullptr;
    }
    KEEL_EXPECT(valid);
    if (!valid) {
        for (std::uint32_t channel = 0; outputs != nullptr && channel < config_.channels; ++channel) {
            for (std::uint32_t frame = 0; outputs[channel] != nullptr && frame < frames; ++frame) {
                outputs[channel][frame] = 0.0f;
            }
        }
        return;
    }
    for (std::uint32_t channel = 0; channel < config_.channels; ++channel) {
        reductionMax_[channel] = 0.0f;
    }
    std::uint32_t done = 0;
    while (done < frames) {
        const auto phase = static_cast<std::uint32_t>(position_ % kControlInterval);
        if (phase == 0) {
            controlTick(false);
        }
        const std::uint32_t remaining = frames - done;
        const std::uint32_t run = remaining < kControlInterval - phase ? remaining : kControlInterval - phase;
        render(inputs, outputs, key, done, run);
        done += run;
    }
}

void LinkedCompressor::render(const float* const* inputs, float* const* outputs, const float* const* key,
                              std::uint32_t offset, std::uint32_t frames) noexcept KEEL_RT {
    const std::uint32_t channels = config_.channels;
    const std::uint32_t keys = config_.sidechainChannels;
    float* const ring = ring_.get();
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        const std::uint32_t at = offset + frame;
        const auto write = static_cast<std::uint32_t>(position_) & ringMask_;
        threshold_ += thresholdStep_;
        halfKnee_ += halfKneeStep_;
        slope_ += slopeStep_;
        makeup_ += makeupStep_;
        rmsMix_ += rmsMixStep_;
        linkMix_ += linkMixStep_;
        meanMix_ += meanMixStep_;

        // Every input and key of the frame is read before any output is written, so buffers may alias.
        // A mix at exactly 0 or 1 takes its end value itself, so settled modes are exact.
        double loudest = 0.0;
        double sum = 0.0;
        for (std::uint32_t channel = 0; channel < channels; ++channel) {
            const float input = finiteOrZero(inputs[channel][at]);
            float keySample = limitKey(key != nullptr ? key[channel % keys][at] : input);
            if (highPassOn_) {
                keySample = svfTick(highPassCoefficients_, highPass_[channel], keySample).hp;
            }
            const double mean = detectors_[channel].power(keySample);
            const double instant = static_cast<double>(keySample) * static_cast<double>(keySample);
            const double power = rmsMix_ == 0.0f   ? instant
                                 : rmsMix_ == 1.0f ? mean
                                                   : instant + static_cast<double>(rmsMix_) * (mean - instant);
            power_[channel] = power;
            loudest = power > loudest ? power : loudest;
            sum += power;
            ring[std::size_t{channel} * ringSize_ + write] = input;
        }
        const double average = sum * inverseChannels_;
        const double shared = meanMix_ == 0.0f   ? loudest
                              : meanMix_ == 1.0f ? average
                                                 : loudest + static_cast<double>(meanMix_) * (average - loudest);
        const float sharedTarget =
            linkMix_ == 0.0f
                ? 0.0f
                : GainReductionCurve::reduction(LevelDetector::powerToDb(shared) - threshold_, halfKnee_, slope_);

        const std::uint32_t readNew = (write - lookahead_) & ringMask_;
        const std::uint32_t readOld = (write - fadeFrom_) & ringMask_;
        float fade = 1.0f;
        if (fadeLeft_ != 0) {
            const float t = static_cast<float>(fadeFrames_ - fadeLeft_ + 1) / static_cast<float>(fadeFrames_);
            fade = t * t * (3.0f - 2.0f * t); // smoothstep: no slope step at either end
        }
        for (std::uint32_t channel = 0; channel < channels; ++channel) {
            float target = sharedTarget;
            if (linkMix_ != 1.0f) {
                const double own = linkMix_ == 0.0f ? power_[channel]
                                                    : power_[channel] + static_cast<double>(linkMix_) *
                                                                            (shared - power_[channel]);
                target = GainReductionCurve::reduction(LevelDetector::powerToDb(own) - threshold_, halfKnee_, slope_);
            }
            const auto reductionDb = static_cast<float>(detectors_[channel].follow(static_cast<double>(target)));
            const float gain = dbToGain(makeup_ - reductionDb);
            const float* const line = ring + std::size_t{channel} * ringSize_;
            float delayed = line[readNew];
            if (fadeLeft_ != 0) {
                delayed = line[readOld] + fade * (delayed - line[readOld]);
            }
            outputs[channel][at] = gain * delayed;
            reductionNow_[channel] = reductionDb;
            reductionMax_[channel] = reductionDb > reductionMax_[channel] ? reductionDb : reductionMax_[channel];
        }
        fadeLeft_ -= fadeLeft_ != 0 ? 1u : 0u;
        ++position_;
    }
}

GainReductionReading LinkedCompressor::reduction() const noexcept KEEL_RT {
    GainReductionReading reading;
    for (std::uint32_t channel = 0; prepared() && channel < config_.channels; ++channel) {
        reading.currentDb = reductionNow_[channel] > reading.currentDb ? reductionNow_[channel] : reading.currentDb;
        reading.blockMaxDb = reductionMax_[channel] > reading.blockMaxDb ? reductionMax_[channel] : reading.blockMaxDb;
    }
    return reading;
}

GainReductionReading LinkedCompressor::reduction(std::uint32_t channel) const noexcept KEEL_RT {
    if (!prepared() || channel >= config_.channels) {
        return {};
    }
    return {reductionNow_[channel], reductionMax_[channel]};
}

} // namespace keel::dsp
