#pragma once

#include <keel/dsp/fft.hpp>

#include <cstdint>
#include <span>

// Spectral operators (docs/SPECTRAL.md §4): pure functions over bins or over the phase vocoder's
// magnitude and frequency arrays (frequencies in bins). All realtime-safe; sizes must agree.

namespace keel::spectral {

/// Multiplies every bin by its gain.
void applyMask(std::span<dsp::Complex> bins, std::span<const float> gain) noexcept;

/// A pitch shift in the vocoder domain: every spectral peak's region (from the minimum after
/// the previous peak to the minimum before the next) moves as a whole by the integer offset that
/// puts the peak at peak * ratio, so a sinusoid's lobe keeps its shape and its relative phases;
/// frequencies scale by `ratio`. Magnitudes that meet on one bin add, the strongest contributor
/// sets the frequency and the phase; bins beyond the range are dropped; ratio > 0. The phases
/// are the analysis phases that travel with the bins for the vocoder's phase locking
/// (PhaseVocoder::synthesise's relativePhase); the overload without them is for unlocked use.
/// `fromOut`, when given (one entry per output bin), receives the map the vocoder's `from` takes:
/// for every output bin, the input bin that set it (PhaseVocoder::kNoSource where nothing landed),
/// so a moved partial continues its own synthesis phase; `toOut` (one entry per input bin) the map
/// its `to` takes: where every input bin landed, winner or not, so the contributors of a merge
/// leave with one phase (phase_vocoder.hpp).
void scaleSpectrum(std::span<const float> magnitudeIn, std::span<const float> frequencyIn, std::span<const float> phaseIn,
                   float ratio, std::span<float> magnitudeOut, std::span<float> frequencyOut,
                   std::span<float> phaseOut, std::span<std::uint32_t> fromOut = {},
                   std::span<std::uint32_t> toOut = {}) noexcept;
void scaleSpectrum(std::span<const float> magnitudeIn, std::span<const float> frequencyIn, float ratio,
                   std::span<float> magnitudeOut, std::span<float> frequencyOut) noexcept;

/// A frequency shift: bin k lands on round(k + offsetBins) with its frequency moved by
/// `offsetBins`; magnitudes that meet add, the strongest sets the frequency, the phase and the
/// `fromOut` entry, and every moved bin its `toOut` entry (as scaleSpectrum).
void shiftSpectrum(std::span<const float> magnitudeIn, std::span<const float> frequencyIn, std::span<const float> phaseIn,
                   float offsetBins, std::span<float> magnitudeOut, std::span<float> frequencyOut,
                   std::span<float> phaseOut, std::span<std::uint32_t> fromOut = {},
                   std::span<std::uint32_t> toOut = {}) noexcept;
void shiftSpectrum(std::span<const float> magnitudeIn, std::span<const float> frequencyIn, float offsetBins,
                   std::span<float> magnitudeOut, std::span<float> frequencyOut) noexcept;

/// Interpolates two analyses: magnitudes linearly by `mix` (0 = a, 1 = b), frequencies weighted
/// by the magnitudes so that a bin silent in one frame keeps the other's frequency.
void morphSpectra(std::span<const float> magnitudeA, std::span<const float> frequencyA, std::span<const float> magnitudeB,
                  std::span<const float> frequencyB, float mix, std::span<float> magnitudeOut,
                  std::span<float> frequencyOut) noexcept;

/// The magnitude at which a full-scale sine's peak bin arrives, for an analysis window with the
/// given sum (dsp::RealFft's unscaled forward transform): amplitude * sum / 2.
[[nodiscard]] constexpr float sineBinMagnitude(float amplitude, float windowSum) noexcept {
    return 0.5f * amplitude * windowSum;
}

} // namespace keel::spectral
