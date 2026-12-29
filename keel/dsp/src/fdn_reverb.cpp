#include <keel/dsp/fdn_reverb.hpp>

#include <keel/dsp/interpolation.hpp>
#include <keel/dsp/math.hpp>
#include <keel/dsp/rng.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <numbers>

namespace keel::dsp {
namespace {

// An amplitude has fallen by 60 dB when its natural logarithm has fallen by ln(1000).
constexpr double kLn1000 = 6.907755278982137;
// The most one pass may attenuate, ln(10^6) nepers (120 dB). Beyond it the line is inaudible
// after a single pass anyway, and the bound keeps every coefficient far above the denormal range.
constexpr double kMaxPassLossNepers = 13.815510557964274;
constexpr double kMaxDampingRatio = 0.45;
// Reads happen before the write of the same frame, so a Hermite read needs its four taps at
// least one frame behind the head: the pre-delay ring is read three frames further back.
constexpr double kPreDelayOffsetSamples = 3.0;
// Below 2^30 + 100 000, beyond the largest sieve prepare() accepts, no gap between consecutive
// primes exceeds 282 (the gap after 436 273 009; a segmented sieve over the whole range,
// 2026-12-05). A line's search may not go below the previous line's prime, so a target just
// above a prime can rely on the upward half alone: this span finds a prime from any target.
constexpr std::uint32_t kPrimeSearchSpan = 288;
// A line's read, a modulated line's read allpassCenter_ frames later and the Hermite taps two
// frames ahead of both must all lie behind the write of the same frame: a line is never shorter
// than allpassCenter_ + kLineMarginFrames. At 8 kHz the shortest line is already 60 frames, so
// this floor only acts at rates far below the audio ones.
constexpr std::uint32_t kLineMarginFrames = 3;
// The largest line or pre-delay prepare() accepts, in frames; it keeps every length in 32 bits
// and the sieve inside the range the gap above was measured over.
constexpr double kMaxRingFrames = 1073741824.0; // 2^30
// A length this close to its integer target lands on it; that last step moves 1/640 of a sample
// per sample, far below any audible glide.
constexpr double kLengthSnapSamples = 0.05;
// Input diffusers: stage j of the left channel is kDiffuserShortestSeconds * kDiffuserRatio^j long,
// the right channel's stages are kDiffuserRightScale times longer, all rounded to distinct primes.
constexpr double kDiffuserShortestSeconds = 0.0008;
constexpr double kDiffuserRatio = 1.7;
constexpr double kDiffuserRightScale = 1.07;
// Output tap offsets walk the golden-ratio sequence from a different start per channel, so the two
// offsets of a line always differ by half the range and neighbouring lines' offsets spread out.
constexpr double kGoldenFraction = 0.6180339887498949;
constexpr double kTapPhaseLeft = 0.1;
constexpr double kTapPhaseRight = 0.6;
// Rng purposes: the modulation rate spread and the modulation start phase of each modulated line.
constexpr std::uint32_t kPurposeRate = 0x46445252u;  // "FDRR"
constexpr std::uint32_t kPurposePhase = 0x46445250u; // "FDRP"
constexpr double kRateSpread = 0.15;

// Rows of the Sylvester Hadamard matrix used as input and output patterns. Distinct rows are
// orthogonal, so the two inputs excite orthogonal combinations of the lines and the two outputs
// read orthogonal combinations; none of the four products of an input row and an output row is
// row 0, so no path from an input to an output starts with every line in phase.
struct WalshRows {
    std::uint32_t inLeft;
    std::uint32_t inRight;
    std::uint32_t outLeft;
    std::uint32_t outRight;
};
constexpr WalshRows kRows8{3, 5, 6, 7};
constexpr WalshRows kRows16{3, 13, 6, 11};

[[nodiscard]] constexpr float walshSign(std::uint32_t row, std::uint32_t line) noexcept {
    return (std::popcount(row & line) & 1) != 0 ? -1.0f : 1.0f;
}

[[nodiscard]] constexpr float clampSetting(float value, float low, float high) noexcept {
    const float lower = value > low ? value : low; // NaN fails the comparison and lands on low
    return lower < high ? lower : high;
}

[[nodiscard]] FdnReverbSettings clampSettings(const FdnReverbSettings& in, const FdnReverbConfig& config) noexcept {
    FdnReverbSettings out = in;
    out.decaySeconds = clampSetting(in.decaySeconds, FdnReverb::kMinDecaySeconds, FdnReverb::kMaxDecaySeconds);
    out.highDecayRatio = clampSetting(in.highDecayRatio, FdnReverb::kMinHighDecayRatio, 1.0f);
    const double dampingLimit =
        std::min(static_cast<double>(FdnReverb::kMaxDampingHz), kMaxDampingRatio * config.sampleRate);
    out.dampingHz = clampSetting(in.dampingHz, FdnReverb::kMinDampingHz, static_cast<float>(dampingLimit));
    out.size = clampSetting(in.size, FdnReverb::kMinSize, static_cast<float>(config.maxSize));
    out.preDelaySeconds = clampSetting(in.preDelaySeconds, 0.0f, static_cast<float>(config.maxPreDelaySeconds));
    out.diffusion = clampSetting(in.diffusion, 0.0f, 1.0f);
    out.modulationDepth = clampSetting(in.modulationDepth, 0.0f, 1.0f);
    out.modulationHz = clampSetting(in.modulationHz, FdnReverb::kMinModulationHz, FdnReverb::kMaxModulationHz);
    out.width = clampSetting(in.width, 0.0f, 1.0f);
    return out;
}

// exp(-x) for x in [0, kMaxPassLossNepers] in double arithmetic alone: a degree-6 Taylor
// polynomial at x / 256 (truncation below 3e-13) squared eight times (relative error below 1e-10).
// A per-pass gain near 1 needs this precision, because the decay time is set by 1 - gain.
[[nodiscard]] double expNegative(double x) noexcept {
    const double t = x / 256.0;
    double result =
        1.0 - t * (1.0 - t * (0.5 - t * (1.0 / 6.0 - t * (1.0 / 24.0 - t * (1.0 / 120.0 - t / 720.0)))));
    for (int square = 0; square < 8; ++square) {
        result *= result;
    }
    return result;
}

// tan(pi * hz / sampleRate) for hz in (0, 0.45 sampleRate], through the half-angle identity over
// Taylor polynomials of sine (degree 17) and cosine (degree 18); the half angle stays below 0.71 rad,
// where both truncations are below 1e-19. No libm, so every toolchain computes the same value.
[[nodiscard]] double prewarp(double hz, double sampleRate) noexcept {
    const double half = 0.5 * kPiD * hz / sampleRate;
    const double squared = half * half;
    double sine = 1.0;
    for (int k = 8; k >= 1; --k) {
        const double twice = 2.0 * static_cast<double>(k);
        sine = 1.0 - squared / (twice * (twice + 1.0)) * sine;
    }
    sine *= half;
    double cosine = 1.0;
    for (int k = 9; k >= 1; --k) {
        const double twice = 2.0 * static_cast<double>(k);
        cosine = 1.0 - squared / ((twice - 1.0) * twice) * cosine;
    }
    const double tangent = sine / cosine;
    return 2.0 * tangent / (1.0 - tangent * tangent);
}

struct Shelf {
    float b0;
    float b1;
    float a1;
};

// The absorption of one line (Jot and Chaigne): a first-order shelf with gain exp(-lossLow * length)
// at DC and exp(-lossHigh * length) at Nyquist, its decibel midpoint at the prewarped transition
// frequency `warp`. With k = sqrt(gain at Nyquist / gain at DC) the bilinear transform gives
// b0 = g0 k (w + k) / (w k + 1), b1 = g0 k (w - k) / (w k + 1), a1 = (w k - 1) / (w k + 1); written
// this way b0 is exactly 1 and b1 equals a1 exactly when both losses are zero (freeze).
[[nodiscard]] Shelf designShelf(double length, double lossLow, double lossHigh, double warp) noexcept {
    const double low = std::min(lossLow * length, kMaxPassLossNepers);
    const double high = std::min(std::max(lossHigh * length, low), kMaxPassLossNepers);
    const double dc = expNegative(low);
    const double k = expNegative(0.5 * (high - low));
    const double denominator = warp * k + 1.0;
    return {static_cast<float>(dc * k * (warp + k) / denominator),
            static_cast<float>(dc * k * (warp - k) / denominator),
            static_cast<float>((warp * k - 1.0) / denominator)};
}

// One control interval of a length's motion toward its integer target: an exponential approach
// limited to maxStep samples per interval, landing exactly on the target once close.
[[nodiscard]] double approach(double current, double target, double coefficient, double maxStep) noexcept {
    const double distance = target - current;
    if (std::fabs(distance) <= kLengthSnapSamples) {
        return target;
    }
    const double step = distance * coefficient;
    return current + (step > maxStep ? maxStep : (step < -maxStep ? -maxStep : step));
}

// Starts a ramp from exactly where the previous interval aimed to `next`, or jumps (reset).
template <class T>
void ramp(T& value, T& end, T& step, T next, bool jump) noexcept {
    value = jump ? next : end;
    end = next;
    step = (next - value) / static_cast<T>(FdnReverb::kControlInterval);
}

[[nodiscard]] float sanitize(float x) noexcept {
    const float magnitude = x < 0.0f ? -x : x;
    if (!(magnitude <= std::numeric_limits<float>::max())) {
        return 0.0f;
    }
    return x > FdnReverb::kInputLimit ? FdnReverb::kInputLimit
                                      : (x < -FdnReverb::kInputLimit ? -FdnReverb::kInputLimit : x);
}

[[nodiscard]] bool primeIn(const std::uint64_t* bits, std::uint32_t limit, std::uint32_t value) noexcept {
    return value < limit && ((bits[value >> 6] >> (value & 63u)) & 1u) != 0;
}

// The prime nearest to `target` that is at least `atLeast` (the lower one on a tie). Falls back to
// the rounded target in a range without primes, which the span above rules out below the limit.
[[nodiscard]] std::uint32_t nearestPrimeIn(const std::uint64_t* bits, std::uint32_t limit, double target,
                                           std::uint32_t atLeast) noexcept {
    const double rounded = target + 0.5;
    std::uint32_t center = rounded < static_cast<double>(limit) ? static_cast<std::uint32_t>(rounded) : limit - 1;
    center = center < atLeast ? atLeast : center;
    for (std::uint32_t distance = 0; distance <= kPrimeSearchSpan; ++distance) {
        if (distance <= center && center - distance >= atLeast && primeIn(bits, limit, center - distance)) {
            return center - distance;
        }
        if (primeIn(bits, limit, center + distance)) {
            return center + distance;
        }
    }
    return center;
}

[[nodiscard]] std::uint64_t ringCapacity(std::uint64_t needed) noexcept {
    std::uint64_t capacity = 16;
    while (capacity < needed) {
        capacity *= 2;
    }
    return capacity;
}

} // namespace

base::Status FdnReverb::prepare(const base::NonRealtime& nrt, const Config& config) noexcept {
    // Any finite rate from kMinSampleRate up: the network is built in seconds and every length
    // is rounded to whole frames at the prepared rate, so no rate a host can deliver is refused
    // here. A rate whose rings would not fit in 32-bit lengths is refused below as Capacity.
    const bool valid = config.sampleRate >= kMinSampleRate &&
                       config.sampleRate < std::numeric_limits<double>::infinity() && config.maxFrames >= 1 &&
                       (config.lineCount == 8 || config.lineCount == 16) &&
                       config.maxSize >= static_cast<double>(kMinSize) &&
                       config.maxSize <= static_cast<double>(kMaxSizeLimit) && config.maxPreDelaySeconds >= 0.0 &&
                       config.maxPreDelaySeconds <= static_cast<double>(kMaxPreDelayLimitSeconds);
    if (!valid) {
        return base::baseError(base::BaseError::InvalidArgument, "invalid FdnReverb configuration");
    }
    const double sampleRate = config.sampleRate;
    const std::uint32_t lineCount = config.lineCount;
    const double longestLine = std::ceil(config.maxSize * kLongestLineSeconds * sampleRate);
    if (longestLine > kMaxRingFrames || std::ceil(config.maxPreDelaySeconds * sampleRate) > kMaxRingFrames) {
        return base::baseError(base::BaseError::Capacity, "FdnReverb lines or pre-delay exceed 2^30 frames");
    }
    const double modulationSamples = kMaxModulationSeconds * sampleRate;
    const std::uint32_t allpassCenter = static_cast<std::uint32_t>(std::ceil(modulationSamples)) + 1;

    // The sieve covers the longest line at the largest size plus a search span for every line,
    // because each line's prime must exceed the previous line's, and the shortest line's floor.
    const std::uint32_t limit = static_cast<std::uint32_t>(longestLine) + allpassCenter + kLineMarginFrames +
                                (lineCount + 1) * (kPrimeSearchSpan + 1) + 64;
    const std::uint32_t words = (limit + 63) / 64;
    auto bits = base::allocateAlignedArray<std::uint64_t>(nrt, words);
    if (!bits) {
        return base::baseError(base::BaseError::OutOfMemory, "FdnReverb prime table allocation failed");
    }
    for (std::uint32_t word = 0; word < words; ++word) {
        bits[word] = ~std::uint64_t{0};
    }
    bits[0] &= ~std::uint64_t{3}; // 0 and 1 are not prime
    for (std::uint32_t p = 2; static_cast<std::uint64_t>(p) * p < limit; ++p) {
        if (primeIn(bits.get(), limit, p)) {
            for (std::uint32_t multiple = p * p; multiple < limit; multiple += p) {
                bits[multiple >> 6] &= ~(std::uint64_t{1} << (multiple & 63u));
            }
        }
    }

    std::array<std::array<std::uint32_t, kDiffuserStages>, 2> diffusers{};
    std::uint32_t atLeast = 2;
    for (std::uint32_t stage = 0; stage < kDiffuserStages; ++stage) {
        const double seconds = kDiffuserShortestSeconds * std::pow(kDiffuserRatio, static_cast<double>(stage));
        for (std::uint32_t channel = 0; channel < 2; ++channel) {
            const double scale = channel == 0 ? 1.0 : kDiffuserRightScale;
            diffusers[channel][stage] = nearestPrimeIn(bits.get(), limit, seconds * scale * sampleRate, atLeast);
            atLeast = diffusers[channel][stage] + 1;
        }
    }

    std::array<std::uint32_t, kMaxLines> tapsLeft{};
    std::array<std::uint32_t, kMaxLines> tapsRight{};
    std::uint32_t maxTap = 0;
    for (std::uint32_t line = 0; line < lineCount; ++line) {
        const double stepped = kGoldenFraction * static_cast<double>(line);
        const auto offset = [sampleRate](double fraction) {
            const double seconds = kMinOutputTapSeconds + (kMaxOutputTapSeconds - kMinOutputTapSeconds) * fraction;
            return static_cast<std::uint32_t>(seconds * sampleRate + 0.5);
        };
        tapsLeft[line] = offset(std::fmod(kTapPhaseLeft + stepped, 1.0));
        tapsRight[line] = offset(std::fmod(kTapPhaseRight + stepped, 1.0));
        maxTap = std::max({maxTap, tapsLeft[line], tapsRight[line]});
    }

    std::uint64_t total = 0;
    const auto place = [&total](std::uint64_t needed) {
        const std::uint64_t capacity = ringCapacity(needed);
        const Ring ring{static_cast<std::uint32_t>(total), static_cast<std::uint32_t>(capacity - 1)};
        total += capacity;
        return ring;
    };
    std::array<Ring, kMaxLines> lineRings{};
    for (std::uint32_t line = 0; line < lineCount; ++line) {
        // The longest read is an output tap beyond the longest possible line, plus its Hermite taps.
        lineRings[line] = place(std::uint64_t{limit} + maxTap + 4);
    }
    std::array<Ring, 2> preDelayRings{};
    const auto preDelayFrames = static_cast<std::uint64_t>(std::ceil(config.maxPreDelaySeconds * sampleRate));
    for (auto& ring : preDelayRings) {
        ring = place(preDelayFrames + static_cast<std::uint64_t>(kPreDelayOffsetSamples) + 4);
    }
    std::array<std::array<Ring, kDiffuserStages>, 2> diffuserRings{};
    for (std::uint32_t channel = 0; channel < 2; ++channel) {
        for (std::uint32_t stage = 0; stage < kDiffuserStages; ++stage) {
            diffuserRings[channel][stage] = place(std::uint64_t{diffusers[channel][stage]} + 1);
        }
    }
    if (total > (std::uint64_t{1} << 31)) {
        return base::baseError(base::BaseError::Capacity, "FdnReverb rings exceed 2^31 samples");
    }
    auto storage = base::allocateAlignedArray<float>(nrt, static_cast<std::size_t>(total));
    if (!storage) {
        return base::baseError(base::BaseError::OutOfMemory, "FdnReverb ring allocation failed");
    }

    // Everything that can fail has succeeded: commit.
    storage_ = std::move(storage);
    primeBits_ = std::move(bits);
    storageSize_ = static_cast<std::uint32_t>(total);
    primeLimit_ = limit;
    memoryBytes_ = static_cast<std::size_t>(total) * sizeof(float) + static_cast<std::size_t>(words) * sizeof(std::uint64_t);
    config_ = config;
    lines_ = lineCount;
    sampleRate_ = sampleRate;
    lineScale_ = static_cast<float>(1.0 / std::sqrt(static_cast<double>(lineCount)));
    modulationSamples_ = modulationSamples;
    // A whole-sample centre keeps the ring read of a modulated line on integer delays, so only the
    // allpass (which has no magnitude loss) carries the fractional, moving part of the delay.
    allpassCenter_ = allpassCenter;
    maxTapOffset_ = maxTap;
    lengthCoefficient_ =
        1.0 - std::pow(0.01, static_cast<double>(kControlInterval) / (kLengthSmoothingSeconds * sampleRate));
    lineRing_ = lineRings;
    preDelayRing_ = preDelayRings;
    diffuserRing_ = diffuserRings;
    diffuserDelay_ = diffusers;
    tapLeft_ = tapsLeft;
    tapRight_ = tapsRight;
    const WalshRows rows = lineCount == 8 ? kRows8 : kRows16;
    for (std::uint32_t line = 0; line < kMaxLines; ++line) {
        const bool used = line < lineCount;
        const double where = static_cast<double>(line) / static_cast<double>(lineCount - 1);
        lineBaseSamples_[line] =
            used ? kShortestLineSeconds * std::pow(kLongestLineSeconds / kShortestLineSeconds, where) * sampleRate
                 : 0.0;
        signInLeft_[line] = used ? walshSign(rows.inLeft, line) : 0.0f;
        signInRight_[line] = used ? walshSign(rows.inRight, line) : 0.0f;
        signOutLeft_[line] = used ? walshSign(rows.outLeft, line) : 0.0f;
        signOutRight_[line] = used ? walshSign(rows.outRight, line) : 0.0f;
    }
    for (std::uint32_t lfo = 0; lfo < kMaxLines / 2; ++lfo) {
        const float spread = Rng::unit(Rng::derive(config.seed, lfo, 0u, kPurposeRate));
        lfoRatio_[lfo] = 1.0 - kRateSpread + 2.0 * kRateSpread * static_cast<double>(spread);
        lfoStart_[lfo] = static_cast<double>(Rng::unit(Rng::derive(config.seed, lfo, 0u, kPurposePhase)));
    }
    for (ExpSmoother* smoother : {&lossLow_, &lossHigh_, &freeze_, &warp_, &diffusion_, &depth_, &rate_, &width_}) {
        smoother->configure(kSmoothingSeconds, sampleRate, static_cast<Frames>(kControlInterval));
    }
    // These three are strictly positive and span decades, so only the relative settle limit applies.
    lossLow_.setSettleThreshold(0.0f);
    lossHigh_.setSettleThreshold(0.0f);
    warp_.setSettleThreshold(0.0f);
    settings_ = clampSettings(settings_, config_);
    appliedSize_ = -1.0f;
    settingsChanged_ = true;
    reset();
    return {};
}

void FdnReverb::reset() noexcept KEEL_RT {
    KEEL_EXPECT(prepared());
    if (!prepared()) {
        return;
    }
    float* data = storage_.get();
    for (std::uint32_t slot = 0; slot < storageSize_; ++slot) {
        data[slot] = 0.0f;
    }
    for (std::uint32_t line = 0; line < kMaxLines; ++line) {
        shelfState_[line] = 0.0f;
        lineOut_[line] = 0.0f;
    }
    for (std::uint32_t lfo = 0; lfo < kMaxLines / 2; ++lfo) {
        allpassIn_[lfo] = 0.0f;
        allpassOut_[lfo] = 0.0f;
        lfoPhase_[lfo] = lfoStart_[lfo];
    }
    position_ = 0;
    applySettings();
    settingsChanged_ = false;
    for (ExpSmoother* smoother : {&lossLow_, &lossHigh_, &freeze_, &warp_, &diffusion_, &depth_, &rate_, &width_}) {
        smoother->snap(smoother->target());
    }
    controlTick(true);
}

void FdnReverb::setSettings(const Settings& settings) noexcept KEEL_RT {
    settings_ = clampSettings(settings, config_);
    settingsChanged_ = true;
}

void FdnReverb::applySettings() noexcept KEEL_RT {
    const double lossLow = kLn1000 / (sampleRate_ * static_cast<double>(settings_.decaySeconds));
    lossLow_.setTarget(static_cast<float>(lossLow));
    lossHigh_.setTarget(static_cast<float>(lossLow / static_cast<double>(settings_.highDecayRatio)));
    freeze_.setTarget(settings_.freeze ? 1.0f : 0.0f);
    warp_.setTarget(static_cast<float>(prewarp(static_cast<double>(settings_.dampingHz), sampleRate_)));
    diffusion_.setTarget(settings_.diffusion * kMaxDiffuserGain);
    depth_.setTarget(settings_.modulationDepth);
    rate_.setTarget(settings_.modulationHz);
    width_.setTarget(settings_.width);
    if (settings_.size != appliedSize_) {
        retargetLines(settings_.size);
    }
    preDelayTarget_ =
        static_cast<std::uint32_t>(static_cast<double>(settings_.preDelaySeconds) * sampleRate_ + 0.5);
}

void FdnReverb::retargetLines(float size) noexcept KEEL_RT {
    std::uint32_t atLeast = allpassCenter_ + kLineMarginFrames;
    for (std::uint32_t line = 0; line < lines_; ++line) {
        lengthTarget_[line] = nearestPrimeIn(primeBits_.get(), primeLimit_,
                                             static_cast<double>(size) * lineBaseSamples_[line], atLeast);
        atLeast = lengthTarget_[line] + 1;
    }
    appliedSize_ = size;
}

void FdnReverb::controlTick(bool jump) noexcept KEEL_RT {
    if (settingsChanged_) {
        applySettings();
        settingsChanged_ = false;
    }
    const double live = 1.0 - static_cast<double>(freeze_.tick());
    const double lossLow = static_cast<double>(lossLow_.tick()) * live;
    const double lossHigh = static_cast<double>(lossHigh_.tick()) * live;
    const double warp = static_cast<double>(warp_.tick());
    const float diffusion = diffusion_.tick();
    const double depth = static_cast<double>(depth_.tick()) * live;
    const double hz = static_cast<double>(rate_.tick());
    const float width = width_.tick();

    const double maxStep = kMaxLengthSlew * static_cast<double>(kControlInterval);
    for (std::uint32_t line = 0; line < lines_; ++line) {
        const double target = static_cast<double>(lengthTarget_[line]);
        const double next = jump ? target : approach(lengthEnd_[line], target, lengthCoefficient_, maxStep);
        ramp(length_[line], lengthEnd_[line], lengthStep_[line], next, jump);
        const Shelf shelf = designShelf(next, lossLow, lossHigh, warp);
        ramp(b0_[line], b0End_[line], b0Step_[line], shelf.b0, jump);
        ramp(b1_[line], b1End_[line], b1Step_[line], shelf.b1, jump);
        ramp(a1_[line], a1End_[line], a1Step_[line], shelf.a1, jump);
    }

    const double advance = hz * static_cast<double>(kControlInterval) / sampleRate_;
    for (std::uint32_t lfo = 0; lfo < lines_ / 2; ++lfo) {
        if (!jump) {
            const double phase = lfoPhase_[lfo] + advance * lfoRatio_[lfo];
            lfoPhase_[lfo] = phase - static_cast<double>(fastFloor(phase));
        }
        const double offset =
            modulationSamples_ * depth * static_cast<double>(fastSin(static_cast<float>(lfoPhase_[lfo])));
        const double delay = static_cast<double>(allpassCenter_) + offset;
        ramp(allpass_[lfo], allpassEnd_[lfo], allpassStep_[lfo], static_cast<float>((1.0 - delay) / (1.0 + delay)),
             jump);
    }

    const double preDelayTarget = static_cast<double>(preDelayTarget_);
    const double preDelay =
        jump ? preDelayTarget : approach(preDelayEnd_, preDelayTarget, lengthCoefficient_, maxStep);
    ramp(preDelay_, preDelayEnd_, preDelayStep_, preDelay, jump);
    ramp(diffuserGain_, diffuserGainEnd_, diffuserGainStep_, diffusion, jump);
    ramp(inputGain_, inputGainEnd_, inputGainStep_, static_cast<float>(live), jump);
    // Width rotates the output pair by (1 - width) * 45 degrees. Both coefficients come from the
    // same cosine routine, so at width 0 they are equal bit for bit and the outputs are identical.
    const float turns = 0.125f * (1.0f - width);
    ramp(mixDirect_, mixDirectEnd_, mixDirectStep_, fastCos(turns), jump);
    ramp(mixCross_, mixCrossEnd_, mixCrossStep_, fastCos(0.25f - turns), jump);
}

float FdnReverb::readSlot(const Ring& ring, std::uint64_t slot, float fraction) const noexcept KEEL_RT {
    // `slot` is the absolute frame at or before the read position and `fraction` how far past it
    // the position lies. An integer position reads its slot exactly and skips the polynomial.
    const float* data = storage_.get() + ring.offset;
    if (fraction == 0.0f) {
        return data[slot & ring.mask];
    }
    return interp::Hermite4::evaluate(data[(slot - 1) & ring.mask], data[slot & ring.mask],
                                      data[(slot + 1) & ring.mask], data[(slot + 2) & ring.mask], fraction);
}

void FdnReverb::render(const float* inLeft, const float* inRight, float* outLeft, float* outRight,
                       std::uint32_t frames) noexcept KEEL_RT {
    float* data = storage_.get();
    const std::uint32_t lineCount = lines_;
    const float scale = lineScale_;
    std::array<float, kMaxLines> mixed{};
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
        // Both inputs are read before either output is written: in-place calls may alias them.
        const float left = sanitize(inLeft[frame]);
        const float right = sanitize(inRight[frame]);
        const std::uint64_t head = position_;

        // A read `delay` frames back splits into the floor of the negated delay (a whole, negative
        // frame offset from the head) and a fraction in [0, 1), so every integer delay is exact.
        const double preDelay = preDelay_ + kPreDelayOffsetSamples;
        const std::int64_t preWhole = fastFloor(-preDelay);
        const auto preFraction = static_cast<float>(-preDelay - static_cast<double>(preWhole));
        const std::uint64_t preSlot = head + static_cast<std::uint64_t>(preWhole);
        float wetLeft = readSlot(preDelayRing_[0], preSlot, preFraction);
        float wetRight = readSlot(preDelayRing_[1], preSlot, preFraction);
        data[preDelayRing_[0].offset + (head & preDelayRing_[0].mask)] = left;
        data[preDelayRing_[1].offset + (head & preDelayRing_[1].mask)] = right;

        // Schroeder allpasses: v[n] = x[n] + g v[n-M], y[n] = v[n-M] - g v[n].
        const float g = diffuserGain_;
        for (std::uint32_t stage = 0; stage < kDiffuserStages; ++stage) {
            const Ring& ringLeft = diffuserRing_[0][stage];
            const float delayedLeft = data[ringLeft.offset + ((head - diffuserDelay_[0][stage]) & ringLeft.mask)];
            const float stateLeft = wetLeft + g * delayedLeft;
            data[ringLeft.offset + (head & ringLeft.mask)] = stateLeft;
            wetLeft = delayedLeft - g * stateLeft;
            const Ring& ringRight = diffuserRing_[1][stage];
            const float delayedRight =
                data[ringRight.offset + ((head - diffuserDelay_[1][stage]) & ringRight.mask)];
            const float stateRight = wetRight + g * delayedRight;
            data[ringRight.offset + (head & ringRight.mask)] = stateRight;
            wetRight = delayedRight - g * stateRight;
        }

        float sumLeft = 0.0f;
        float sumRight = 0.0f;
        for (std::uint32_t line = 0; line < lineCount; ++line) {
            // The line's own read, a modulated line's read (whole samples shorter, the allpass
            // supplies the rest) and both output taps share one fractional position.
            const std::int64_t whole = fastFloor(-length_[line]);
            const auto fraction = static_cast<float>(-length_[line] - static_cast<double>(whole));
            const std::uint64_t slot = head + static_cast<std::uint64_t>(whole);
            const Ring& ring = lineRing_[line];
            const bool modulated = (line & 1u) != 0;
            float sample = readSlot(ring, modulated ? slot + allpassCenter_ : slot, fraction);
            if (modulated) {
                // First-order allpass y[n] = k (u[n] - y[n-1]) + u[n-1]: unit magnitude for every
                // coefficient, delay (1 - k) / (1 + k) samples at low frequencies.
                const std::uint32_t lfo = line >> 1;
                const float out = allpass_[lfo] * (sample - allpassOut_[lfo]) + allpassIn_[lfo];
                allpassIn_[lfo] = sample;
                allpassOut_[lfo] = out;
                sample = out;
            }
            const float absorbed = b0_[line] * sample + shelfState_[line];
            shelfState_[line] = b1_[line] * sample - a1_[line] * absorbed;
            lineOut_[line] = absorbed;
            mixed[line] = absorbed;
            sumLeft += signOutLeft_[line] * readSlot(ring, slot - tapLeft_[line], fraction);
            sumRight += signOutRight_[line] * readSlot(ring, slot - tapRight_[line], fraction);
        }
        sumLeft *= scale;
        sumRight *= scale;

        // The feedback matrix: an in-place fast Walsh-Hadamard transform, normalised by 1/sqrt(N).
        for (std::uint32_t half = 1; half < lineCount; half <<= 1) {
            for (std::uint32_t block = 0; block < lineCount; block += half << 1) {
                for (std::uint32_t i = block; i < block + half; ++i) {
                    const float a = mixed[i];
                    const float b = mixed[i + half];
                    mixed[i] = a + b;
                    mixed[i + half] = a - b;
                }
            }
        }
        const float injectLeft = inputGain_ * wetLeft;
        const float injectRight = inputGain_ * wetRight;
        for (std::uint32_t line = 0; line < lineCount; ++line) {
            const float value =
                (mixed[line] + signInLeft_[line] * injectLeft + signInRight_[line] * injectRight) * scale;
            data[lineRing_[line].offset + (head & lineRing_[line].mask)] = value;
        }

        outLeft[frame] = mixDirect_ * sumLeft + mixCross_ * sumRight;
        outRight[frame] = mixCross_ * sumLeft + mixDirect_ * sumRight;

        for (std::uint32_t line = 0; line < lineCount; ++line) {
            length_[line] += lengthStep_[line];
            b0_[line] += b0Step_[line];
            b1_[line] += b1Step_[line];
            a1_[line] += a1Step_[line];
        }
        for (std::uint32_t lfo = 0; lfo < lineCount / 2; ++lfo) {
            allpass_[lfo] += allpassStep_[lfo];
        }
        preDelay_ += preDelayStep_;
        diffuserGain_ += diffuserGainStep_;
        inputGain_ += inputGainStep_;
        mixDirect_ += mixDirectStep_;
        mixCross_ += mixCrossStep_;
        ++position_;
    }
}

void FdnReverb::process(const float* inLeft, const float* inRight, float* outLeft, float* outRight,
                        std::uint32_t frames) noexcept KEEL_RT {
    if (frames == 0) {
        return;
    }
    KEEL_EXPECT(prepared());
    KEEL_EXPECT(inLeft != nullptr && inRight != nullptr && outLeft != nullptr && outRight != nullptr);
    KEEL_EXPECT(frames <= config_.maxFrames);
    if (!prepared() || inLeft == nullptr || inRight == nullptr || outLeft == nullptr || outRight == nullptr) {
        for (std::uint32_t frame = 0; frame < frames; ++frame) {
            if (outLeft != nullptr) {
                outLeft[frame] = 0.0f;
            }
            if (outRight != nullptr) {
                outRight[frame] = 0.0f;
            }
        }
        return;
    }
    std::uint32_t done = 0;
    while (done < frames) {
        const auto phase = static_cast<std::uint32_t>(position_ % kControlInterval);
        if (phase == 0) {
            controlTick(false);
        }
        const std::uint32_t run = std::min(frames - done, kControlInterval - phase);
        render(inLeft + done, inRight + done, outLeft + done, outRight + done, run);
        done += run;
    }
}

double FdnReverb::tailSeconds() const noexcept KEEL_RT {
    if (!prepared()) {
        return 0.0;
    }
    if (settings_.freeze) {
        return std::numeric_limits<double>::infinity();
    }
    const std::uint32_t last = lines_ - 1;
    const double longest = std::max(static_cast<double>(lengthTarget_[last]),
                                    static_cast<double>(settings_.size) * lineBaseSamples_[last] +
                                        static_cast<double>(kPrimeSearchSpan));
    double pathFrames = kPreDelayOffsetSamples + longest + static_cast<double>(maxTapOffset_);
    double ringFrames = 0.0;
    const float gain = settings_.diffusion * kMaxDiffuserGain;
    for (std::uint32_t stage = 0; stage < kDiffuserStages; ++stage) {
        const auto frames = static_cast<double>(std::max(diffuserDelay_[0][stage], diffuserDelay_[1][stage]));
        pathFrames += frames;
        if (gain > 0.0f) {
            // A stage rings down 60 dB in ln(1000) / -ln(g) of its periods.
            const double nepersPerPeriod = -static_cast<double>(fastLog2(gain)) * std::numbers::ln2;
            ringFrames += frames * kLn1000 / nepersPerPeriod;
        }
    }
    return static_cast<double>(settings_.preDelaySeconds) + pathFrames / sampleRate_ +
           1.5 * (static_cast<double>(settings_.decaySeconds) + ringFrames / sampleRate_);
}

std::uint32_t FdnReverb::lineLengthTarget(std::uint32_t line) const noexcept {
    return line < lines_ ? lengthTarget_[line] : 0;
}

std::uint32_t FdnReverb::diffuserLength(std::uint32_t channel, std::uint32_t stage) const noexcept {
    return channel < 2 && stage < kDiffuserStages ? diffuserDelay_[channel][stage] : 0;
}

std::uint32_t FdnReverb::outputTapOffset(std::uint32_t channel, std::uint32_t line) const noexcept {
    if (channel >= 2 || line >= lines_) {
        return 0;
    }
    return channel == 0 ? tapLeft_[line] : tapRight_[line];
}

double FdnReverb::storedEnergy() const noexcept KEEL_RT {
    if (!prepared()) {
        return 0.0;
    }
    double energy = 0.0;
    for (std::uint32_t line = 0; line < lines_; ++line) {
        const auto held = static_cast<std::uint64_t>(length_[line] + 0.5);
        const Ring& ring = lineRing_[line];
        const float* data = storage_.get() + ring.offset;
        for (std::uint64_t back = 1; back <= held; ++back) {
            const auto sample = static_cast<double>(data[(position_ - back) & ring.mask]);
            energy += sample * sample;
        }
        const auto state = static_cast<double>(shelfState_[line]);
        energy += state * state;
    }
    return energy;
}

} // namespace keel::dsp
