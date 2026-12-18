#include <keel/base/assert.hpp>
#include <keel/dsp/conversions.hpp>
#include <keel/dsp/level_detector.hpp>
#include <keel/dsp/lookahead_limiter.hpp>
#include <keel/dsp/math.hpp>

#include <bit>
#include <limits>
#include <new>
#include <utility>

namespace keel::dsp {
namespace {

// ln(10) / 20: decibels to the natural exponent of an amplitude.
constexpr double kLn10Over20 = 0.11512925464970229;

// NaN fails the first comparison and lands on the lower bound.
[[nodiscard]] float clampOrLow(float value, float low, float high) noexcept {
    const float raised = value > low ? value : low;
    return raised < high ? raised : high;
}

[[nodiscard]] float finiteOrZero(float x) noexcept {
    const float magnitude = x < 0.0f ? -x : x;
    return magnitude <= std::numeric_limits<float>::max() ? x : 0.0f;
}

// Starts a per-sample ramp from where the previous interval aimed to `next`, or jumps (reset).
template <class T>
void ramp(T& value, T& end, T& step, T next, bool jump) noexcept {
    value = jump ? next : end;
    end = next;
    step = (next - value) / static_cast<T>(LookaheadLimiter::kControlInterval);
}

[[nodiscard]] LookaheadLimiterSettings clampSettings(const LookaheadLimiterSettings& in) noexcept {
    LookaheadLimiterSettings out = in;
    out.ceilingDb =
        clampOrLow(in.ceilingDb, LookaheadLimiter::kMinCeilingDb, LookaheadLimiter::kMaxCeilingDb);
    out.releaseSeconds = clampOrLow(in.releaseSeconds, 0.0f, LookaheadLimiter::kMaxReleaseSeconds);
    out.link = in.link == ChannelLink::Off ? ChannelLink::Off : ChannelLink::Max;
    return out;
}

} // namespace

LookaheadLimiter::LookaheadLimiter() noexcept = default;
LookaheadLimiter::~LookaheadLimiter() = default;

base::Status LookaheadLimiter::prepare(const base::NonRealtime& nrt, const Config& config) noexcept {
    const bool valid =
        config.sampleRate >= kMinSampleRate && config.sampleRate <= kMaxSampleRate && config.channels >= 1 &&
        config.channels <= kMaxChannels && config.lookaheadSeconds >= kMinLookaheadSeconds &&
        config.lookaheadSeconds <= kMaxLookaheadSeconds &&
        (config.detection == LimiterDetection::SamplePeak || config.detection == LimiterDetection::TruePeak);
    if (!valid) {
        return base::baseError(base::BaseError::InvalidArgument, "invalid LookaheadLimiter configuration");
    }
    const auto lookahead = static_cast<std::uint32_t>(config.lookaheadSeconds * config.sampleRate + 0.5);
    const std::uint32_t box = lookahead + 1;

    std::unique_ptr<TruePeakDetector<float>> truePeak;
    std::uint32_t detectorLatency = 0;
    if (config.detection == LimiterDetection::TruePeak) {
        truePeak.reset(new (std::nothrow) TruePeakDetector<float>());
        if (!truePeak) {
            return base::baseError(base::BaseError::OutOfMemory,
                                   "LookaheadLimiter detector allocation failed");
        }
        const base::Status status = truePeak->prepare(nrt, config.sampleRate, config.channels);
        if (!status) {
            return status;
        }
        detectorLatency = truePeak->latency();
    }
    const std::uint32_t audioSize = std::bit_ceil(lookahead + detectorLatency + 1);
    const std::uint32_t gainSize = std::bit_ceil(box + 1);
    const std::uint32_t stride = audioSize + 2 * gainSize;
    auto storage = base::allocateAlignedArray<float>(nrt, std::size_t{stride} * config.channels);
    std::unique_ptr<PeakWindow<float>[]> windows(new (std::nothrow) PeakWindow<float>[config.channels]);
    if (!storage || !windows) {
        return base::baseError(base::BaseError::OutOfMemory, "LookaheadLimiter allocation failed");
    }
    for (std::uint32_t channel = 0; channel < config.channels; ++channel) {
        const base::Status status = windows[channel].prepare(nrt, {box, PeakWindowMode::Minimum});
        if (!status) {
            return status;
        }
    }

    // Everything that can fail has succeeded: commit.
    storage_ = std::move(storage);
    windows_ = std::move(windows);
    truePeak_ = std::move(truePeak);
    config_ = config;
    stride_ = stride;
    audioSize_ = audioSize;
    gainSize_ = gainSize;
    lookahead_ = lookahead;
    box_ = box;
    inverseBox_ = 1.0 / static_cast<double>(box);
    detectorLatency_ = detectorLatency;
    ceilingGlide_.configure(kSmoothingSeconds, config.sampleRate, static_cast<Frames>(kControlInterval));
    mixGlide_.configure(kSmoothingSeconds, config.sampleRate, static_cast<Frames>(kControlInterval));
    settings_ = clampSettings(settings_);
    settingsChanged_ = true;
    reset();
    return {};
}

void LookaheadLimiter::reset() noexcept KEEL_RT {
    KEEL_EXPECT(prepared());
    if (!prepared()) {
        return;
    }
    for (std::uint32_t channel = 0; channel < config_.channels; ++channel) {
        float* const base = storage_.get() + std::size_t{channel} * stride_;
        for (std::uint32_t slot = 0; slot < audioSize_; ++slot) {
            base[slot] = 0.0f;
        }
        // Before the first frame the limiter has seen silence: every required and held gain is unity.
        for (std::uint32_t slot = audioSize_; slot < stride_; ++slot) {
            base[slot] = 1.0f;
        }
        windows_[channel].reset();
        attenuation_[channel] = 0.0;
        previousNeed_[channel] = 1.0f;
        sum_[channel] = static_cast<double>(box_);
        own_[channel] = 1.0f;
        gainNow_[channel] = 1.0f;
        gainLeast_[channel] = 1.0f;
    }
    if (truePeak_) {
        truePeak_->reset();
    }
    resumCountdown_ = box_;
    position_ = 0;
    applySettings();
    settingsChanged_ = false;
    ceilingGlide_.snap();
    mixGlide_.snap();
    controlTick(true);
}

void LookaheadLimiter::setSettings(const Settings& settings) noexcept KEEL_RT {
    settings_ = clampSettings(settings);
    settingsChanged_ = true;
}

void LookaheadLimiter::applySettings() noexcept KEEL_RT {
    ceilingGlide_.setTarget(settings_.ceilingDb);
    mixGlide_.setTarget(settings_.link == ChannelLink::Off ? 0.0f : 1.0f);
    keep_ = 1.0 - detail::ballisticStep(static_cast<double>(settings_.releaseSeconds), config_.sampleRate);
}

void LookaheadLimiter::controlTick(bool jump) noexcept KEEL_RT {
    if (settingsChanged_) {
        applySettings();
        settingsChanged_ = false;
    }
    const double ceiling = detail::exponential(static_cast<double>(ceilingGlide_.tick()) * kLn10Over20);
    ramp(ceiling_, ceilingEnd_, ceilingStep_, ceiling, jump);
    ramp(mix_, mixEnd_, mixStep_, mixGlide_.tick(), jump);
}

void LookaheadLimiter::process(const float* const* inputs, float* const* outputs,
                               std::uint32_t frames) noexcept KEEL_RT {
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
        gainLeast_[channel] = 1.0f;
    }
    std::uint32_t done = 0;
    while (done < frames) {
        const auto phase = static_cast<std::uint32_t>(position_ % kControlInterval);
        if (phase == 0) {
            controlTick(false);
        }
        const std::uint32_t remaining = frames - done;
        const std::uint32_t run = remaining < kControlInterval - phase ? remaining : kControlInterval - phase;
        render(inputs, outputs, done, run);
        done += run;
    }
}

void LookaheadLimiter::render(const float* const* inputs, float* const* outputs, std::uint32_t offset,
                              std::uint32_t frames) noexcept KEEL_RT {
    constexpr float kLargest = std::numeric_limits<float>::max();
    const std::uint32_t channels = config_.channels;
    const std::uint32_t audioMask = audioSize_ - 1;
    const std::uint32_t gainMask = gainSize_ - 1;
    const std::uint32_t delay = lookahead_ + detectorLatency_;
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        const std::uint32_t at = offset + frame;
        const auto now = static_cast<std::uint32_t>(position_);
        ceiling_ += ceilingStep_;
        mix_ += mixStep_;
        const auto aim = static_cast<float>(ceiling_ * kCeilingMargin);

        // Every input of the frame is read before any output is written, so buffers may alias.
        float least = 1.0f;
        for (std::uint32_t channel = 0; channel < channels; ++channel) {
            float* const audio = storage_.get() + std::size_t{channel} * stride_;
            float* const required = audio + audioSize_;
            float* const held = required + gainSize_;
            const float x = finiteOrZero(inputs[channel][at]);
            audio[now & audioMask] = x;
            const float peak = truePeak_ ? truePeak_->tick(channel, x) : (x < 0.0f ? -x : x);
            // An overflowing reading (infinite or NaN) asks for silence.
            float need = peak <= aim ? 1.0f : (peak <= kLargest ? aim / peak : 0.0f);
            if (truePeak_) {
                // A reading covers the points from its sample to the next; the gains at both ends of that
                // interval obey it, so the gain interpolated between them does too.
                const float own = need;
                need = own < previousNeed_[channel] ? own : previousNeed_[channel];
                previousNeed_[channel] = own;
            }
            required[now & gainMask] = need;

            // Hold, then release in log2 units: the attenuation decays toward zero unless the held
            // requirement asks for more. The requirement itself is kept exactly whenever it binds.
            const float hold = windows_[channel].tick(need);
            const double wanted = hold < 1.0f ? -static_cast<double>(fastLog2(hold)) : 0.0;
            double attenuation = attenuation_[channel] * keep_;
            float gain = hold;
            if (wanted >= attenuation) {
                attenuation = wanted;
            } else if (attenuation < kReleaseSnapLog2) {
                attenuation = 0.0;
            } else {
                const float released = fastPow2(static_cast<float>(-attenuation));
                gain = released < hold ? released : hold;
            }
            attenuation_[channel] = attenuation;

            // Mean over the hold's length: the oldest held gain leaves, this one enters.
            sum_[channel] += static_cast<double>(gain) - static_cast<double>(held[(now - box_) & gainMask]);
            held[now & gainMask] = gain;
            const auto mean = static_cast<float>(sum_[channel] * inverseBox_);
            const float cap = required[(now - lookahead_) & gainMask];
            own_[channel] = mean < cap ? mean : cap;
            least = own_[channel] < least ? own_[channel] : least;
        }
        if (--resumCountdown_ == 0) {
            resumCountdown_ = box_;
            for (std::uint32_t channel = 0; channel < channels; ++channel) {
                const float* const held =
                    storage_.get() + std::size_t{channel} * stride_ + audioSize_ + gainSize_;
                double sum = 0.0;
                for (std::uint32_t age = box_; age > 0; --age) {
                    sum += static_cast<double>(held[(now - (age - 1)) & gainMask]);
                }
                sum_[channel] = sum;
            }
        }

        for (std::uint32_t channel = 0; channel < channels; ++channel) {
            const float own = own_[channel];
            // own + mix (least - own) never exceeds own, so every mix keeps each channel's guarantee.
            const float gain = mix_ == 0.0f ? own : (mix_ == 1.0f ? least : own + mix_ * (least - own));
            const float* const audio = storage_.get() + std::size_t{channel} * stride_;
            outputs[channel][at] = gain * audio[(now - delay) & audioMask];
            gainNow_[channel] = gain;
            gainLeast_[channel] = gain < gainLeast_[channel] ? gain : gainLeast_[channel];
        }
        ++position_;
    }
}

GainReductionReading LookaheadLimiter::reduction() const noexcept KEEL_RT {
    GainReductionReading reading;
    for (std::uint32_t channel = 0; prepared() && channel < config_.channels; ++channel) {
        const GainReductionReading one = reduction(channel);
        reading.currentDb = one.currentDb > reading.currentDb ? one.currentDb : reading.currentDb;
        reading.blockMaxDb = one.blockMaxDb > reading.blockMaxDb ? one.blockMaxDb : reading.blockMaxDb;
    }
    return reading;
}

GainReductionReading LookaheadLimiter::reduction(std::uint32_t channel) const noexcept KEEL_RT {
    if (!prepared() || channel >= config_.channels) {
        return {};
    }
    // gainToDb floors at -180 dB, so a gain of zero reads 180 dB of reduction.
    return {-gainToDb(gainNow_[channel]), -gainToDb(gainLeast_[channel])};
}

} // namespace keel::dsp
