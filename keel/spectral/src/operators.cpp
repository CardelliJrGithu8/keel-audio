#include <keel/spectral/operators.hpp>

#include <keel/base/assert.hpp>
#include <keel/spectral/phase_vocoder.hpp>

#include <algorithm>
#include <cmath>

namespace keel::spectral {
namespace {

struct Relocation {
    std::span<const float> magnitudeIn;
    std::span<const float> frequencyIn;
    std::span<const float> phaseIn;
    std::span<float> magnitudeOut;
    std::span<float> frequencyOut;
    std::span<float> phaseOut;
    std::span<std::uint32_t> fromOut;
    std::span<std::uint32_t> toOut;
    std::size_t n = 0;
    bool phases = false;
    bool maps = false;
    bool targets = false;

    Relocation(std::span<const float> mIn, std::span<const float> fIn, std::span<const float> pIn, std::span<float> mOut,
               std::span<float> fOut, std::span<float> pOut, std::span<std::uint32_t> from,
               std::span<std::uint32_t> to) noexcept
        : magnitudeIn(mIn), frequencyIn(fIn), phaseIn(pIn), magnitudeOut(mOut), frequencyOut(fOut), phaseOut(pOut),
          fromOut(from), toOut(to) {
        n = std::min({mIn.size(), fIn.size(), mOut.size(), fOut.size()});
        phases = !pIn.empty() && !pOut.empty();
        if (phases) {
            n = std::min({n, pIn.size(), pOut.size()});
        }
        maps = !from.empty();
        if (maps) {
            n = std::min(n, from.size());
        }
        targets = !to.empty();
        if (targets) {
            n = std::min(n, to.size());
            for (std::size_t k = 0; k < n; ++k) {
                toOut[k] = PhaseVocoder::kNoSource; // until the bin moves somewhere
            }
        }
        std::fill(magnitudeOut.begin(), magnitudeOut.begin() + static_cast<std::ptrdiff_t>(n), 0.0f);
        for (std::size_t k = 0; k < n; ++k) {
            frequencyOut[k] = static_cast<float>(k);
        }
        if (phases) {
            std::fill(phaseOut.begin(), phaseOut.begin() + static_cast<std::ptrdiff_t>(n), 0.0f);
        }
        if (maps) {
            for (std::size_t k = 0; k < n; ++k) {
                fromOut[k] = PhaseVocoder::kNoSource; // until something lands there
            }
        }
    }

    /// Adds bin k at `target`; every contributor records where it landed, and a contributor stronger
    /// than everything gathered there so far sets the frequency, the phase and the bin the target
    /// continues its synthesis phase from.
    void move(std::size_t k, std::ptrdiff_t target, float frequency) noexcept {
        if (target < 0 || target >= static_cast<std::ptrdiff_t>(n)) {
            return;
        }
        const std::size_t t = static_cast<std::size_t>(target);
        if (targets) {
            toOut[k] = static_cast<std::uint32_t>(t);
        }
        if (magnitudeIn[k] > magnitudeOut[t]) {
            frequencyOut[t] = frequency;
            if (phases) {
                phaseOut[t] = phaseIn[k];
            }
            if (maps) {
                fromOut[t] = static_cast<std::uint32_t>(k);
            }
        }
        magnitudeOut[t] += magnitudeIn[k];
    }
};

} // namespace

void applyMask(std::span<dsp::Complex> bins, std::span<const float> gain) noexcept {
    const std::size_t n = std::min(bins.size(), gain.size());
    for (std::size_t k = 0; k < n; ++k) {
        bins[k].re *= gain[k];
        bins[k].im *= gain[k];
    }
}

void scaleSpectrum(std::span<const float> magnitudeIn, std::span<const float> frequencyIn, std::span<const float> phaseIn,
                   float ratio, std::span<float> magnitudeOut, std::span<float> frequencyOut,
                   std::span<float> phaseOut, std::span<std::uint32_t> fromOut, std::span<std::uint32_t> toOut) noexcept {
    KEEL_EXPECT(ratio > 0.0f);
    Relocation r(magnitudeIn, frequencyIn, phaseIn, magnitudeOut, frequencyOut, phaseOut, fromOut, toOut);
    const std::size_t n = r.n;
    // Peak regions move as a whole: every bin of a region takes the integer offset that puts its
    // peak at peak * ratio, so the lobe of a sinusoid keeps its shape and its relative phases.
    // Regions run from the minimum after the previous peak to the minimum before the next.
    std::size_t regionStart = 0;
    std::size_t previousPeak = 0;
    bool havePeak = false;
    auto moveRegion = [&](std::size_t start, std::size_t end, std::size_t peak) noexcept {
        const std::ptrdiff_t offset = static_cast<std::ptrdiff_t>(std::lround(static_cast<float>(peak) * ratio)) -
                                      static_cast<std::ptrdiff_t>(peak);
        for (std::size_t k = start; k <= end; ++k) {
            r.move(k, static_cast<std::ptrdiff_t>(k) + offset, frequencyIn[k] * ratio);
        }
    };
    for (std::size_t k = 1; k + 1 < n; ++k) {
        const bool peak = magnitudeIn[k] > magnitudeIn[k - 1] && magnitudeIn[k] >= magnitudeIn[k + 1] && magnitudeIn[k] > 0.0f;
        if (!peak) {
            continue;
        }
        if (havePeak) {
            std::size_t boundary = previousPeak;
            float lowest = magnitudeIn[previousPeak];
            for (std::size_t j = previousPeak + 1; j < k; ++j) {
                if (magnitudeIn[j] < lowest) {
                    lowest = magnitudeIn[j];
                    boundary = j;
                }
            }
            moveRegion(regionStart, boundary, previousPeak);
            regionStart = boundary + 1;
        }
        previousPeak = k;
        havePeak = true;
    }
    if (havePeak) {
        moveRegion(regionStart, n - 1, previousPeak);
    } else {
        for (std::size_t k = 0; k < n; ++k) { // no peak at all: bins go where their index says
            r.move(k, static_cast<std::ptrdiff_t>(std::lround(static_cast<float>(k) * ratio)), frequencyIn[k] * ratio);
        }
    }
}

void scaleSpectrum(std::span<const float> magnitudeIn, std::span<const float> frequencyIn, float ratio,
                   std::span<float> magnitudeOut, std::span<float> frequencyOut) noexcept {
    scaleSpectrum(magnitudeIn, frequencyIn, {}, ratio, magnitudeOut, frequencyOut, {}, {}, {});
}

void shiftSpectrum(std::span<const float> magnitudeIn, std::span<const float> frequencyIn, std::span<const float> phaseIn,
                   float offsetBins, std::span<float> magnitudeOut, std::span<float> frequencyOut,
                   std::span<float> phaseOut, std::span<std::uint32_t> fromOut, std::span<std::uint32_t> toOut) noexcept {
    Relocation r(magnitudeIn, frequencyIn, phaseIn, magnitudeOut, frequencyOut, phaseOut, fromOut, toOut);
    const std::ptrdiff_t offset = static_cast<std::ptrdiff_t>(std::lround(offsetBins));
    for (std::size_t k = 0; k < r.n; ++k) {
        r.move(k, static_cast<std::ptrdiff_t>(k) + offset, frequencyIn[k] + offsetBins);
    }
}

void shiftSpectrum(std::span<const float> magnitudeIn, std::span<const float> frequencyIn, float offsetBins,
                   std::span<float> magnitudeOut, std::span<float> frequencyOut) noexcept {
    shiftSpectrum(magnitudeIn, frequencyIn, {}, offsetBins, magnitudeOut, frequencyOut, {}, {}, {});
}

void morphSpectra(std::span<const float> magnitudeA, std::span<const float> frequencyA, std::span<const float> magnitudeB,
                  std::span<const float> frequencyB, float mix, std::span<float> magnitudeOut,
                  std::span<float> frequencyOut) noexcept {
    const std::size_t n = std::min({magnitudeA.size(), frequencyA.size(), magnitudeB.size(), frequencyB.size(),
                                    magnitudeOut.size(), frequencyOut.size()});
    const float t = std::clamp(mix, 0.0f, 1.0f);
    for (std::size_t k = 0; k < n; ++k) {
        const float wa = (1.0f - t) * magnitudeA[k];
        const float wb = t * magnitudeB[k];
        magnitudeOut[k] = wa + wb;
        const float weight = wa + wb;
        frequencyOut[k] = weight > 0.0f ? (wa * frequencyA[k] + wb * frequencyB[k]) / weight
                                        : (1.0f - t) * frequencyA[k] + t * frequencyB[k];
    }
}

} // namespace keel::spectral
