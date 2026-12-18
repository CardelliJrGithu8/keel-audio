#include <keel/dsp/detail/loudness_histogram.hpp>
#include <keel/dsp/loudness.hpp>

#include <algorithm>
#include <cmath>
#include <new>
#include <numbers>

namespace keel::dsp {
namespace {

constexpr double kInfinity = std::numeric_limits<double>::infinity();
constexpr double kLargest = std::numeric_limits<double>::max();
constexpr std::uint32_t kRingSlices = LoudnessMeter::kShortTermSlices;

// Filter states smaller than this (a signal near -2000 dBFS) are zeroed at every hop. A second-order
// recursion fed with silence can otherwise settle into a limit cycle among the smallest subnormal
// values when the caller has no flush-to-zero; with rt::DenormalGuard (every Keel realtime entry
// point) the states reach zero on their own and this changes nothing.
constexpr double kNegligibleState = 1e-100;

// The bilinear transform of H(s) = (high s^2 + mid s / Q + low) / (s^2 + s / Q + 1), s normalised to
// the corner, with k = tan(pi f / fs) prewarping the corner.
KWeighting::Section section(double sampleRate, double frequency, double q, double high, double mid,
                            double low) noexcept {
    const double k = std::tan(std::numbers::pi * frequency / sampleRate);
    const double kk = k * k;
    const double kq = k / q;
    const double d = 1.0 + kq + kk;
    KWeighting::Section s;
    s.b0 = (high + mid * kq + low * kk) / d;
    s.b1 = 2.0 * (low * kk - high) / d;
    s.b2 = (high - mid * kq + low * kk) / d;
    s.a1 = 2.0 * (kk - 1.0) / d;
    s.a2 = (1.0 - kq + kk) / d;
    return s;
}

[[nodiscard]] bool finiteValue(double value) noexcept KEEL_RT {
    return value >= -kLargest && value <= kLargest;
}

} // namespace

KWeighting KWeighting::design(double sampleRate) noexcept {
    KWeighting weighting;
    weighting.shelf =
        section(sampleRate, kShelfFrequency, kShelfQ, kShelfHighGain, kShelfMidGain, kShelfLowGain);
    weighting.highPass = section(sampleRate, kHighPassFrequency, kHighPassQ, kHighPassGain, 0.0, 0.0);
    return weighting;
}

LoudnessMeter::LoudnessMeter() noexcept = default;
LoudnessMeter::~LoudnessMeter() = default;

base::Status LoudnessMeter::prepare(const base::NonRealtime&, const Config& config) noexcept {
    if (!(config.sampleRate >= kMinSampleRate && config.sampleRate <= kMaxSampleRate)) {
        return base::baseError(base::BaseError::InvalidArgument, "loudness sample rate out of range");
    }
    if (config.channels == 0 || config.channels > kMaxChannels) {
        return base::baseError(base::BaseError::InvalidArgument, "loudness channel count out of range");
    }
    std::unique_ptr<Channel[]> channels(new (std::nothrow) Channel[config.channels]);
    std::unique_ptr<double[]> ring(new (std::nothrow) double[kRingSlices]);
    std::unique_ptr<detail::LoudnessHistogram> blocks(new (std::nothrow) detail::LoudnessHistogram);
    std::unique_ptr<detail::LoudnessHistogram> shortTerms(new (std::nothrow) detail::LoudnessHistogram);
    if (!channels || !ring || !blocks || !shortTerms) {
        return base::baseError(base::BaseError::OutOfMemory, "loudness meter allocation failed");
    }
    const auto hop = static_cast<std::uint32_t>(std::floor(config.sampleRate / 10.0 + 0.5));
    for (std::uint32_t slice = 0; slice < kSlicesPerHop; ++slice) {
        // Boundaries at floor((k hop + 5) / 10): every window of 10 m slices is exactly m hops long.
        const std::uint64_t end = (std::uint64_t{slice + 1} * hop + 5) / 10;
        const std::uint64_t start = (std::uint64_t{slice} * hop + 5) / 10;
        sliceFrames_[slice] = static_cast<std::uint32_t>(end - start);
    }
    channels_ = std::move(channels);
    ring_ = std::move(ring);
    blocks_ = std::move(blocks);
    shortTerms_ = std::move(shortTerms);
    channelCount_ = config.channels;
    sampleRate_ = config.sampleRate;
    hopFrames_ = hop;
    weighting_ = KWeighting::design(config.sampleRate);
    momentaryScale_ =
        1.0 / (static_cast<double>(kMomentarySlices / kSlicesPerHop) * static_cast<double>(hop));
    shortTermScale_ =
        1.0 / (static_cast<double>(kShortTermSlices / kSlicesPerHop) * static_cast<double>(hop));
    absoluteGate_ = std::pow(10.0, (kAbsoluteGateLufs - detail::kLoudnessOffsetLu) / 10.0);
    relativeGate_ = std::pow(10.0, kRelativeGateLu / 10.0);
    rangeGate_ = std::pow(10.0, kRangeRelativeGateLu / 10.0);
    memoryBytes_ = sizeof(Channel) * config.channels + sizeof(double) * kRingSlices +
                   2 * sizeof(detail::LoudnessHistogram);
    reset();
    return {};
}

void LoudnessMeter::setChannelWeight(std::uint32_t channel, double weight) noexcept KEEL_RT {
    const bool valid = channel < channelCount_ && weight >= 0.0 && weight <= kMaxChannelWeight;
    KEEL_EXPECT(valid);
    if (valid) {
        channels_[channel].weight = weight;
    }
}

double LoudnessMeter::channelWeight(std::uint32_t channel) const noexcept KEEL_RT {
    return channel < channelCount_ ? channels_[channel].weight : 0.0;
}

void LoudnessMeter::reset() noexcept KEEL_RT {
    if (!prepared()) {
        return;
    }
    for (std::uint32_t channel = 0; channel < channelCount_; ++channel) {
        Channel& state = channels_[channel];
        state.shelf1 = state.shelf2 = state.highPass1 = state.highPass2 = state.energy = 0.0;
    }
    for (std::uint32_t slice = 0; slice < kRingSlices; ++slice) {
        ring_[slice] = 0.0;
    }
    frames_ = 0;
    slices_ = 0;
    sliceRemaining_ = sliceFrames_[0];
    momentaryEnergy_ = 0.0;
    shortTermEnergy_ = 0.0;
    running_ = true;
    resetIntegration();
}

void LoudnessMeter::resetIntegration() noexcept KEEL_RT {
    if (!prepared()) {
        return;
    }
    blocks_->clear();
    shortTerms_->clear();
    maxMomentaryEnergy_ = 0.0;
    maxShortTermEnergy_ = 0.0;
    integrationFrames_ = 0;
    runningSince_ = nextSliceBoundary();
}

void LoudnessMeter::setIntegrationEnabled(bool enabled) noexcept KEEL_RT {
    if (enabled && !running_) {
        runningSince_ = nextSliceBoundary();
    }
    running_ = enabled;
}

std::uint64_t LoudnessMeter::nextSliceBoundary() const noexcept KEEL_RT {
    // The slice in progress started at the current frame when none of it has been processed yet.
    const bool atBoundary =
        sliceRemaining_ == sliceFrames_[static_cast<std::size_t>(slices_ % kSlicesPerHop)];
    return atBoundary ? slices_ : slices_ + 1;
}

void LoudnessMeter::process(const float* const* channels, std::uint32_t frames) noexcept KEEL_RT {
    run(channels, frames);
}

void LoudnessMeter::process(const double* const* channels, std::uint32_t frames) noexcept KEEL_RT {
    run(channels, frames);
}

template <class Sample>
void LoudnessMeter::run(const Sample* const* input, std::uint32_t frames) noexcept KEEL_RT {
    if (frames == 0) {
        return;
    }
    KEEL_EXPECT(prepared() && input != nullptr);
    if (!prepared() || input == nullptr) {
        return;
    }
    for (std::uint32_t channel = 0; channel < channelCount_; ++channel) {
        KEEL_EXPECT(input[channel] != nullptr);
        if (input[channel] == nullptr) {
            return;
        }
    }
    // Local copies: the states live in memory the compiler cannot prove disjoint from members.
    const KWeighting::Section shelf = weighting_.shelf;
    const KWeighting::Section high = weighting_.highPass;
    std::uint32_t offset = 0;
    while (offset < frames) {
        const std::uint32_t count = std::min(frames - offset, sliceRemaining_);
        for (std::uint32_t channel = 0; channel < channelCount_; ++channel) {
            Channel& state = channels_[channel];
            const Sample* x = input[channel] + offset;
            double shelf1 = state.shelf1;
            double shelf2 = state.shelf2;
            double high1 = state.highPass1;
            double high2 = state.highPass2;
            double energy = state.energy;
            for (std::uint32_t i = 0; i < count; ++i) {
                // Two sections in transposed direct form II, then the square.
                const double in = static_cast<double>(x[i]);
                const double shelved = shelf.b0 * in + shelf1;
                shelf1 = shelf.b1 * in - shelf.a1 * shelved + shelf2;
                shelf2 = shelf.b2 * in - shelf.a2 * shelved;
                const double weighted = high.b0 * shelved + high1;
                high1 = high.b1 * shelved - high.a1 * weighted + high2;
                high2 = high.b2 * shelved - high.a2 * weighted;
                energy += weighted * weighted;
            }
            state.shelf1 = shelf1;
            state.shelf2 = shelf2;
            state.highPass1 = high1;
            state.highPass2 = high2;
            state.energy = energy;
        }
        offset += count;
        sliceRemaining_ -= count;
        frames_ += count;
        if (running_) {
            integrationFrames_ += count;
        }
        if (sliceRemaining_ == 0) {
            completeSlice();
        }
    }
}

double LoudnessMeter::windowEnergy(std::uint32_t slices) const noexcept KEEL_RT {
    // Oldest to newest: the rounding of the sum depends on the slice index alone.
    auto index = static_cast<std::uint32_t>((slices_ - slices) % kRingSlices);
    double sum = 0.0;
    for (std::uint32_t i = 0; i < slices; ++i) {
        sum += ring_[index];
        index = index + 1 == kRingSlices ? 0 : index + 1;
    }
    return sum;
}

void LoudnessMeter::completeSlice() noexcept KEEL_RT {
    double sum = 0.0;
    for (std::uint32_t channel = 0; channel < channelCount_; ++channel) {
        sum += channels_[channel].weight * channels_[channel].energy;
        channels_[channel].energy = 0.0;
    }
    ring_[static_cast<std::size_t>(slices_ % kRingSlices)] = sum;
    ++slices_;
    const auto inHop = static_cast<std::uint32_t>(slices_ % kSlicesPerHop);
    sliceRemaining_ = sliceFrames_[inHop];
    if (slices_ >= kMomentarySlices) {
        momentaryEnergy_ = windowEnergy(kMomentarySlices) * momentaryScale_;
        if (running_ && slices_ - kMomentarySlices >= runningSince_ && finiteValue(momentaryEnergy_) &&
            momentaryEnergy_ > maxMomentaryEnergy_) {
            maxMomentaryEnergy_ = momentaryEnergy_;
        }
    }
    if (slices_ >= kShortTermSlices) {
        shortTermEnergy_ = windowEnergy(kShortTermSlices) * shortTermScale_;
        if (running_ && slices_ - kShortTermSlices >= runningSince_ && finiteValue(shortTermEnergy_) &&
            shortTermEnergy_ > maxShortTermEnergy_) {
            maxShortTermEnergy_ = shortTermEnergy_;
        }
    }
    if (inHop == 0) {
        completeHop();
    }
}

void LoudnessMeter::completeHop() noexcept KEEL_RT {
    for (std::uint32_t channel = 0; channel < channelCount_; ++channel) {
        Channel& state = channels_[channel];
        if (!(finiteValue(state.shelf1) && finiteValue(state.shelf2) && finiteValue(state.highPass1) &&
              finiteValue(state.highPass2))) {
            state.shelf1 = state.shelf2 = state.highPass1 = state.highPass2 = 0.0;
            continue;
        }
        for (double* value : {&state.shelf1, &state.shelf2, &state.highPass1, &state.highPass2}) {
            if (*value > -kNegligibleState && *value < kNegligibleState) {
                *value = 0.0;
            }
        }
    }
    if (!running_) {
        return;
    }
    // BS.1770-5 gates a block strictly above -70 LUFS; Tech 3342 keeps short-term values at or above.
    if (slices_ >= kMomentarySlices && slices_ - kMomentarySlices >= runningSince_ &&
        momentaryEnergy_ > absoluteGate_ && momentaryEnergy_ <= kLargest) {
        blocks_->add(momentaryEnergy_);
    }
    if (slices_ >= kShortTermSlices && slices_ - kShortTermSlices >= runningSince_ &&
        shortTermEnergy_ >= absoluteGate_ && shortTermEnergy_ <= kLargest) {
        shortTerms_->add(shortTermEnergy_);
    }
}

double LoudnessMeter::momentary() const noexcept KEEL_RT {
    return slices_ >= kMomentarySlices ? detail::loudnessOf(momentaryEnergy_) : -kInfinity;
}

double LoudnessMeter::shortTerm() const noexcept KEEL_RT {
    return slices_ >= kShortTermSlices ? detail::loudnessOf(shortTermEnergy_) : -kInfinity;
}

double LoudnessMeter::integrated() const noexcept KEEL_RT {
    if (!prepared() || blocks_->count() == 0) {
        return -kInfinity;
    }
    const auto gated = blocks_->gate(blocks_->meanEnergy() * relativeGate_, false);
    return gated.count == 0 ? -kInfinity
                            : detail::loudnessOf(gated.energy / static_cast<double>(gated.count));
}

double LoudnessMeter::loudnessRange() const noexcept KEEL_RT {
    if (!prepared() || shortTerms_->count() == 0) {
        return -kInfinity;
    }
    const auto gated = shortTerms_->gate(shortTerms_->meanEnergy() * rangeGate_, true);
    if (gated.count == 0) {
        return -kInfinity;
    }
    // Tech 3342's percentile ranks, round((n - 1) p / 100 + 1), in integer arithmetic.
    const std::uint64_t low = (gated.count - 1 + 15) / 10;
    const std::uint64_t high = ((gated.count - 1) * 95 + 150) / 100;
    return detail::loudnessOf(shortTerms_->rankEnergy(gated, high)) -
           detail::loudnessOf(shortTerms_->rankEnergy(gated, low));
}

double LoudnessMeter::maxMomentary() const noexcept KEEL_RT {
    return detail::loudnessOf(maxMomentaryEnergy_);
}

double LoudnessMeter::maxShortTerm() const noexcept KEEL_RT {
    return detail::loudnessOf(maxShortTermEnergy_);
}

LoudnessReadings LoudnessMeter::readings() const noexcept KEEL_RT {
    LoudnessReadings result;
    result.momentary = momentary();
    result.shortTerm = shortTerm();
    result.integrated = integrated();
    result.loudnessRange = loudnessRange();
    result.maxMomentary = maxMomentary();
    result.maxShortTerm = maxShortTerm();
    result.integrationSeconds = prepared() ? static_cast<double>(integrationFrames_) / sampleRate_ : 0.0;
    return result;
}

} // namespace keel::dsp
