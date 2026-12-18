#include <keel/spectral/resynth.hpp>

#include <keel/base/assert.hpp>
#include <keel/dsp/math.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace keel::spectral {
namespace {

[[nodiscard]] float magnitudeOf(dsp::Complex c) noexcept {
    return std::sqrt(c.re * c.re + c.im * c.im);
}

} // namespace

std::uint32_t pickPeaks(std::span<const dsp::Complex> bins, float threshold, std::span<Peak> out) noexcept {
    const std::size_t n = bins.size();
    const std::uint32_t capacity = static_cast<std::uint32_t>(out.size());
    if (n < 3 || capacity == 0) {
        return 0;
    }
    constexpr float kInvTwoPi = 1.0f / (2.0f * std::numbers::pi_v<float>);
    constexpr float kTiny = 1e-20f;
    std::uint32_t count = 0;
    float previous = magnitudeOf(bins[0]);
    float current = magnitudeOf(bins[1]);
    for (std::size_t k = 1; k + 1 < n; ++k) {
        const float next = magnitudeOf(bins[k + 1]);
        if (current > threshold && current > previous && current >= next) {
            const float a = std::log(std::max(previous, kTiny));
            const float b = std::log(current);
            const float c = std::log(std::max(next, kTiny));
            const float denominator = a - 2.0f * b + c;
            float p = denominator != 0.0f ? 0.5f * (a - c) / denominator : 0.0f;
            p = std::clamp(p, -0.5f, 0.5f);
            Peak peak;
            peak.frequency = static_cast<float>(k) + p;
            peak.magnitude = std::exp(b - 0.25f * (a - c) * p);
            peak.phase = std::atan2(bins[k].im, bins[k].re) * kInvTwoPi;
            // Insert in descending magnitude order.
            if (count < capacity || peak.magnitude > out[count - 1].magnitude) {
                std::uint32_t at = count < capacity ? count : capacity - 1;
                while (at > 0 && out[at - 1].magnitude < peak.magnitude) {
                    out[at] = out[at - 1];
                    --at;
                }
                out[at] = peak;
                if (count < capacity) {
                    ++count;
                }
            }
        }
        previous = current;
        current = next;
    }
    return count;
}

base::Status OscillatorBank::configure(const base::NonRealtime& nrt, std::uint32_t maxPartials, std::uint32_t fftSize,
                                       std::uint32_t hop) {
    static_cast<void>(nrt);
    if (maxPartials == 0 || fftSize < 4 || hop == 0) {
        return base::baseError(base::BaseError::InvalidArgument, "OscillatorBank: partials, fft size and hop must be > 0");
    }
    partials_.assign(maxPartials, Partial{});
    fftSize_ = fftSize;
    hop_ = hop;
    return {};
}

void OscillatorBank::reset() noexcept {
    for (Partial& p : partials_) {
        p = Partial{};
    }
}

std::uint32_t OscillatorBank::activePartials() const noexcept {
    std::uint32_t n = 0;
    for (const Partial& p : partials_) {
        n += p.active ? 1 : 0;
    }
    return n;
}

void OscillatorBank::setTargets(std::span<const Peak> peaks, float amplitudeScale) noexcept {
    KEEL_EXPECT(!partials_.empty());
    if (partials_.empty()) {
        return;
    }
    const float binTurns = 1.0f / static_cast<float>(fftSize_);
    const float hopInverse = 1.0f / static_cast<float>(hop_);
    for (Partial& p : partials_) {
        p.matched = false;
    }
    for (const Peak& peak : peaks) {
        const float frequency = peak.frequency * binTurns;
        const float amplitude = peak.magnitude * amplitudeScale;
        Partial* best = nullptr;
        float bestDistance = binTurns; // within one bin
        Partial* free = nullptr;
        for (Partial& p : partials_) {
            if (!p.active) {
                if (free == nullptr) {
                    free = &p;
                }
                continue;
            }
            if (p.matched) {
                continue;
            }
            const float distance = std::fabs(p.frequency - frequency);
            if (distance < bestDistance) {
                bestDistance = distance;
                best = &p;
            }
        }
        if (best != nullptr) {
            best->frequencyStep = (frequency - best->frequency) * hopInverse;
            best->amplitudeStep = (amplitude - best->amplitude) * hopInverse;
            best->remaining = hop_;
            best->matched = true;
        } else if (free != nullptr) {
            free->active = true;
            free->matched = true;
            free->frequency = frequency;
            free->amplitude = 0.0f;
            free->phase = peak.phase - std::floor(peak.phase);
            free->frequencyStep = 0.0f;
            free->amplitudeStep = amplitude * hopInverse;
            free->remaining = hop_;
        }
    }
    for (Partial& p : partials_) {
        if (p.active && !p.matched) {
            p.frequencyStep = 0.0f;
            p.amplitudeStep = -p.amplitude * hopInverse;
            p.remaining = hop_;
        }
    }
}

void OscillatorBank::render(float* out, std::uint32_t frames) noexcept {
    for (Partial& p : partials_) {
        if (!p.active) {
            continue;
        }
        for (std::uint32_t i = 0; i < frames; ++i) {
            if (p.remaining != 0) {
                p.amplitude += p.amplitudeStep;
                p.frequency += p.frequencyStep;
                --p.remaining;
            }
            p.phase += p.frequency;
            if (p.phase >= 1.0f) {
                p.phase -= 1.0f;
            }
            out[i] += p.amplitude * dsp::fastSin(p.phase);
        }
        if (!p.matched && p.remaining == 0) {
            p.active = false; // faded out
            p.amplitude = 0.0f;
        }
    }
}

} // namespace keel::spectral
