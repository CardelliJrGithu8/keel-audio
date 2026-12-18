#include <keel/spectral/phase_vocoder.hpp>

#include <keel/base/assert.hpp>
#include <keel/dsp/math.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace keel::spectral {
namespace {

/// Wraps a phase in turns into [-0.5, 0.5).
[[nodiscard]] double wrapTurns(double turns) noexcept {
    return turns - std::floor(turns + 0.5);
}

} // namespace

base::Status PhaseVocoder::configure(const base::NonRealtime& nrt, std::uint32_t fftSize, std::uint32_t hop) {
    static_cast<void>(nrt);
    const bool powerOfTwo = fftSize != 0 && (fftSize & (fftSize - 1)) == 0;
    if (fftSize < 4 || !powerOfTwo || hop == 0 || hop > fftSize) {
        return base::baseError(base::BaseError::InvalidArgument, "PhaseVocoder: fft size a power of two >= 4, hop <= size");
    }
    fftSize_ = fftSize;
    hop_ = hop;
    bins_ = fftSize / 2 + 1;
    previousPhase_.assign(bins_, 0.0f);
    lag_.assign(bins_, 0.0);
    expected_.resize(bins_);
    for (std::uint32_t k = 0; k < bins_; ++k) {
        // k hops of 1/fftSize, reduced to a fraction of a turn: exact, since fftSize is a power of two.
        expected_[k] = static_cast<double>((static_cast<std::uint64_t>(k) * hop) & (fftSize - 1u)) /
                       static_cast<double>(fftSize);
    }
    previousDefined_.assign(bins_, 0);
    restart_.assign(bins_, 1);
    silentBefore_.assign(bins_, 1);
    analysisPhase_.assign(bins_, 0.0f);
    analysisMagnitude_.assign(bins_, 0.0f);
    accumulator_.assign(bins_, 0.0);
    synthesisPhase_.assign(bins_, 0.0f);
    framePhase_.assign(bins_, 0.0);
    peakOf_.assign(bins_, 0);
    previousFrom_.assign(bins_, kNoSource);
    rendered_.assign(bins_, 0);
    claim_.assign(bins_, kNoSource);
    seeded_ = false;
    return {};
}

void PhaseVocoder::setLandingShare(float share) noexcept {
    landingShare_ = share > 0.0f ? (share < 1.0f ? share : 1.0f) : 0.0f; // NaN counts every claim
}

void PhaseVocoder::reset() noexcept {
    std::fill(previousPhase_.begin(), previousPhase_.end(), 0.0f);
    std::fill(lag_.begin(), lag_.end(), 0.0);
    std::fill(previousDefined_.begin(), previousDefined_.end(), std::uint8_t{0});
    std::fill(restart_.begin(), restart_.end(), std::uint8_t{1});
    std::fill(silentBefore_.begin(), silentBefore_.end(), std::uint8_t{1});
    std::fill(analysisPhase_.begin(), analysisPhase_.end(), 0.0f);
    std::fill(analysisMagnitude_.begin(), analysisMagnitude_.end(), 0.0f);
    std::fill(accumulator_.begin(), accumulator_.end(), 0.0);
    std::fill(synthesisPhase_.begin(), synthesisPhase_.end(), 0.0f);
    std::fill(previousFrom_.begin(), previousFrom_.end(), kNoSource);
    seeded_ = false;
}

void PhaseVocoder::analyse(std::span<const dsp::Complex> bins, std::span<float> magnitude, std::span<float> frequency) noexcept {
    KEEL_EXPECT(bins.size() >= bins_ && magnitude.size() >= bins_ && frequency.size() >= bins_);
    if (bins.size() < bins_ || magnitude.size() < bins_ || frequency.size() < bins_) {
        return;
    }
    constexpr float kInvTwoPi = 1.0f / (2.0f * std::numbers::pi_v<float>);
    const double hopTurns = static_cast<double>(hop_) / static_cast<double>(fftSize_); // expected advance of bin 1 per hop
    const double binsPerTurn = static_cast<double>(fftSize_) / static_cast<double>(hop_);
    for (std::uint32_t k = 0; k < bins_; ++k) {
        const dsp::Complex c = bins[k];
        // A bin that is not a finite number has no magnitude and no phase (the header): it reads as an
        // empty bin. As anything else its phase was NaN, which the lag below carried into every later
        // frame's frequency and the synthesis into every later frame's accumulator, so one bad input
        // sample - which a transform spreads across every bin - was NaN out until reset().
        const bool finite = std::isfinite(c.re) && std::isfinite(c.im);
        const float m = finite ? std::sqrt(c.re * c.re + c.im * c.im) : 0.0f;
        magnitude[k] = m;
        analysisMagnitude_[k] = m;
        // A bin that is exactly zero has no phase: atan2(0, 0) is a convention, and atan2 of signed zeros
        // gives +-pi, so the negation of silence would otherwise come out half a turn from silence.
        const bool defined = finite && (c.re != 0.0f || c.im != 0.0f);
        const float phase = defined ? std::atan2(c.im, c.re) * kInvTwoPi : 0.0f;
        restart_[k] = defined && previousDefined_[k] != 0 ? 0 : 1;
        if (restart_[k] == 0) {
            // The advance is measured as far as the phase the frequencies returned so far imply, which lags
            // the measured phase by lag_: the rounding of each float frequency is carried into the next
            // rather than repeated every frame (the header). The expected advance is a fraction of a turn
            // (expected_): as a float, k times the hop, it was 85.25 turns at bin 341 of 2048/512, and the
            // deviation subtracted from it lost its low bits the same way every frame.
            const double deviation = wrapTurns(static_cast<double>(phase) - static_cast<double>(previousPhase_[k]) +
                                               lag_[k] - expected_[k]);
            const double exact = static_cast<double>(k) + deviation * binsPerTurn;
            const auto f = static_cast<float>(exact);
            frequency[k] = f;
            lag_[k] = (exact - static_cast<double>(f)) * hopTurns; // at most half a float step of f, times the hop
        } else {
            // No phase advance to measure (the header). Against a previous phase of zero the estimate was
            // the bin's absolute phase in disguise, half a turn apart for x and -x; its centre is not.
            frequency[k] = static_cast<float>(k);
            lag_[k] = 0.0;
        }
        previousDefined_[k] = defined ? 1 : 0;
        previousPhase_[k] = phase;
        analysisPhase_[k] = phase;
    }
}

void PhaseVocoder::assignRegions(std::span<const float> magnitude, std::span<std::uint32_t> peakOf) noexcept {
    const auto bins = static_cast<std::uint32_t>(std::min(magnitude.size(), peakOf.size()));
    // Peaks: local maxima. Regions: from one minimum between peaks to the next.
    std::uint32_t lastPeak = 0;
    std::uint32_t regionStart = 0;
    bool havePeak = false;
    for (std::uint32_t k = 1; k + 1 < bins; ++k) {
        const bool peak = magnitude[k] > magnitude[k - 1] && magnitude[k] >= magnitude[k + 1] && magnitude[k] > 0.0f;
        if (!peak) {
            continue;
        }
        if (havePeak) {
            // The boundary between the previous peak and this one: the minimum between them.
            std::uint32_t boundary = lastPeak;
            float lowest = magnitude[lastPeak];
            for (std::uint32_t j = lastPeak + 1; j < k; ++j) {
                if (magnitude[j] < lowest) {
                    lowest = magnitude[j];
                    boundary = j;
                }
            }
            for (std::uint32_t j = regionStart; j <= boundary; ++j) {
                peakOf[j] = lastPeak;
            }
            regionStart = boundary + 1;
        } else {
            regionStart = 0;
        }
        lastPeak = k;
        havePeak = true;
    }
    for (std::uint32_t j = regionStart; j < bins; ++j) {
        peakOf[j] = havePeak ? lastPeak : j; // no peak at all: every bin runs free
    }
}

void PhaseVocoder::synthesise(std::span<const float> magnitude, std::span<const float> frequency,
                              std::span<dsp::Complex> bins, std::span<const float> relativePhase,
                              std::span<const bool> lock, std::span<const std::uint32_t> from,
                              std::span<const std::uint32_t> to, std::span<const float> sourceMagnitude) noexcept {
    KEEL_EXPECT(bins.size() >= bins_ && magnitude.size() >= bins_ && frequency.size() >= bins_);
    if (bins.size() < bins_ || magnitude.size() < bins_ || frequency.size() < bins_) {
        return;
    }
    const double hopTurns = static_cast<double>(hop_) / static_cast<double>(fftSize_);
    const float* phases = relativePhase.size() >= bins_ ? relativePhase.data() : analysisPhase_.data();
    // The accumulator belongs to the input bin a partial was analysed at; output bin t renders the
    // partial of input bin sourceOf(t) - itself without a map - and an entry out of range means
    // nothing landed on t. With `to` as well, an output bin keeps last frame's source while that
    // source still lands on it, so a merge's output does not jump when its strongest contributor
    // changes.
    const bool mapped = from.size() >= bins_;
    const bool landed = mapped && to.size() >= bins_;
    if (landed) {
        // The claims that count (the header): one under landingShare_ of the source named for the bin it
        // lands on is given up, and its input bin counts as landing nowhere. Velocity Magnet released such
        // claims in their product before synthesis (their EXP-M036); this is that release, to the sample.
        const float* weight = sourceMagnitude.size() >= bins_ ? sourceMagnitude.data() : analysisMagnitude_.data();
        for (std::uint32_t s = 0; s < bins_; ++s) {
            const std::uint32_t t = to[s];
            std::uint32_t claim = t < bins_ ? t : kNoSource;
            if (claim != kNoSource && landingShare_ > 0.0f) {
                const std::uint32_t named = from[t];
                if (named < bins_ && weight[s] < landingShare_ * weight[named]) {
                    claim = kNoSource;
                }
            }
            claim_[s] = claim;
        }
    }
    auto sourceOf = [&](std::uint32_t t) noexcept -> std::uint32_t {
        if (!mapped) {
            return t;
        }
        if (landed) {
            const std::uint32_t previous = previousFrom_[t];
            if (previous < bins_ && claim_[previous] == t) {
                return previous;
            }
        }
        return from[t];
    };
    if (!seeded_) {
        // The first frame: the accumulators take the analysis phases, the output the phases passed,
        // and nothing advances. From here on an unmodified spectrum reproduces its own phases, since
        // a frequency is the wrapped phase advance per hop, and two channels keep whatever
        // relationship they had.
        for (std::uint32_t k = 0; k < bins_; ++k) {
            accumulator_[k] = wrapTurns(static_cast<double>(analysisPhase_[k]));
            framePhase_[k] = wrapTurns(static_cast<double>(phases[k]));
        }
        seeded_ = true;
    } else {
        // A fed output bin advances its source's accumulator by its own frequency; one nothing
        // landed on holds. In double, so an unmodified bin's accumulator follows the phase its
        // frequencies imply (the header). The accumulators are read here as they stood before this
        // frame: nothing writes them until every output phase is known.
        auto advanced = [&](std::uint32_t t) noexcept -> double {
            const std::uint32_t s = sourceOf(t);
            if (silentBefore_[t] != 0 && s < bins_ && restart_[s] != 0) {
                // Silent here in the last synthesis, and its source has no phase history: it starts again
                // from the phase passed, as every bin does on the first frame (the header). A partial that
                // only moved into an empty bin still has its history and carries on below.
                return wrapTurns(static_cast<double>(phases[t]));
            }
            return s < bins_ ? wrapTurns(accumulator_[s] + static_cast<double>(frequency[t]) * hopTurns)
                             : accumulator_[t];
        };
        if (phaseLocking_ && bins_ >= 3) {
            assignRegions(magnitude.first(bins_), std::span<std::uint32_t>(peakOf_.data(), bins_));
            if (lock.size() >= bins_) {
                // A bin whose flag is off is its own peak from here on: it advances by its own frequency.
                for (std::uint32_t k = 0; k < bins_; ++k) {
                    if (!lock[k]) {
                        peakOf_[k] = k;
                    }
                }
            }
            // Peaks advance by their own frequency; the other bins follow their peak.
            for (std::uint32_t k = 0; k < bins_; ++k) {
                if (peakOf_[k] == k) {
                    framePhase_[k] = advanced(k);
                }
            }
            for (std::uint32_t k = 0; k < bins_; ++k) {
                const std::uint32_t p = peakOf_[k];
                if (p != k) {
                    // In float, as before: a bin that follows its peak is placed from the peak afresh every
                    // frame, so its rounding never accumulates; only an accumulator needs the double.
                    const float relative = static_cast<float>(framePhase_[p]) + (phases[k] - phases[p]);
                    framePhase_[k] = static_cast<double>(relative - std::floor(relative + 0.5f));
                }
            }
        } else {
            for (std::uint32_t k = 0; k < bins_; ++k) {
                framePhase_[k] = advanced(k);
            }
        }
        // The accumulators move with the partials. With `to`, every input bin whose claim counts
        // leaves with the phase of the bin it landed on, so the contributors of a merge become one
        // partial; with `from` alone, every named source takes its output's phase. An input bin
        // rendered nowhere takes its analysis phase: when it is rendered again it starts from where
        // it is, not from where it was left.
        if (landed) {
            for (std::uint32_t s = 0; s < bins_; ++s) {
                const std::uint32_t t = claim_[s];
                accumulator_[s] = t < bins_ ? framePhase_[t] : wrapTurns(static_cast<double>(analysisPhase_[s]));
            }
        } else if (mapped) {
            for (std::uint32_t s = 0; s < bins_; ++s) {
                rendered_[s] = 0;
            }
            for (std::uint32_t t = 0; t < bins_; ++t) {
                const std::uint32_t s = sourceOf(t);
                if (s < bins_) {
                    accumulator_[s] = framePhase_[t];
                    rendered_[s] = 1;
                }
            }
            for (std::uint32_t s = 0; s < bins_; ++s) {
                if (rendered_[s] == 0) {
                    accumulator_[s] = wrapTurns(static_cast<double>(analysisPhase_[s]));
                }
            }
        } else {
            for (std::uint32_t k = 0; k < bins_; ++k) {
                accumulator_[k] = framePhase_[k];
            }
        }
    }
    for (std::uint32_t t = 0; t < bins_; ++t) {
        const std::uint32_t s = sourceOf(t);
        previousFrom_[t] = s < bins_ ? s : kNoSource;
    }
    for (std::uint32_t k = 0; k < bins_; ++k) {
        const float m = magnitude[k];
        const auto turns = static_cast<float>(framePhase_[k]);
        bins[k] = dsp::Complex{m * dsp::fastCos(turns), m * dsp::fastSin(turns)};
        silentBefore_[k] = m == 0.0f ? 1 : 0;
        if (!std::isfinite(accumulator_[k])) {
            // A frequency or a phase passed in that is not a finite number costs the frame it came in
            // and no more: an accumulator is every later phase's starting point, and one that is not a
            // number never becomes one again. It starts from where the partial is, as one rendered
            // nowhere does. analyse() never produces such a value; an operator's own arithmetic can.
            accumulator_[k] = wrapTurns(static_cast<double>(analysisPhase_[k]));
        }
        synthesisPhase_[k] = static_cast<float>(accumulator_[k]);
    }
}

} // namespace keel::spectral
