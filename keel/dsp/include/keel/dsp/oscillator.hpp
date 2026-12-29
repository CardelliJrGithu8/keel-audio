#pragma once

#include <keel/base/platform.hpp>
#include <keel/dsp/math.hpp>

#include <cmath>
#include <cstdint>

// Band-limited oscillator using polynomial band-limited steps (docs/DSP_DESIGN.md §2).
//
// The phase runs in double precision in [0, 1) so that long renders keep their pitch exact; the
// output is float. Each discontinuity of the saw and pulse waves is corrected with the four-point
// residual of a cubic B-spline step (two samples on either side of the edge), each slope corner
// of the triangle with the integral of that residual. The sine uses dsp::fastSin (|error| <=
// 1e-5). Alias rejection is measured, not assumed: the oscillator tests report the worst alias
// relative to the fundamental and DSP_DESIGN.md quotes the numbers.
//
// Derivation. Let b be the cubic B-spline (support [-2, 2], unit area) and H its integral, a
// smooth step rising from 0 to 1. The residual r(x) = H(x) - u(x), x in samples from the edge,
// is what a naive step lacks; with (x + 2)^4 / 24 on [-2, -1], 1/2 + 2x/3 - x^3/3 - x^4/8 on
// [-1, 0], -1/2 + 2x/3 - x^3/3 + x^4/8 on [0, 1] and -(2 - x)^4 / 24 on [1, 2] it is continuous,
// odd, and integrates to zero. Its integral R (with R(-2) = 0) corrects a slope discontinuity of
// one unit per sample. The corrections are complete for frequencies below sampleRate / 4; above
// that the two-sample windows of an edge overlap the ones of the next and the wave degrades
// gracefully (the branch order keeps every sample corrected once).
//
// The increment is signed. set() takes a frequency and never goes below zero; setIncrement() takes
// the phase advance per sample directly and accepts a negative one, which runs the phase backwards
// and is what through-zero FM and hard phase modulation produce. The residual uses the increment's
// magnitude in every waveform, and that is exact rather than approximate: reversing time flips
// both the sign of a step and the side of the edge a sample is on, and the step residual is odd,
// so the two flips cancel; the triangle's corners are a valley and a peak whichever way they are
// crossed, and the slope residual is even. A backward saw therefore has the spectrum of a forward
// one, measured in the tests.
//
// Every member is realtime-safe: no allocation, no locks, no libm inside tick(). set() computes
// one division. State advances one sample per tick(), so a render is bit-identical for every
// block plan as long as the oscillator is stepped for every frame (RS-12b).

namespace keel::dsp {

enum class Waveform : std::uint8_t { Sine, Saw, Pulse, Triangle };

class PolyBlepOscillator {
public:
    /// Sets the frequency. `hz` is clamped to [0, sampleRate / 2), and NaN reads as 0, as it does in
    /// setIncrement(): a frequency that is not a number - a modulation that divided by zero - would
    /// otherwise make the phase NaN, and a NaN phase stays NaN through every later valid frequency,
    /// until reset(). Precondition: sampleRate > 0.
    void set(double hz, double sampleRate) noexcept {
        const double nyquist = sampleRate * 0.5;
        const double finite = hz == hz ? hz : 0.0; // NaN
        const double clamped = finite < 0.0 ? 0.0 : (finite >= nyquist ? std::nextafter(nyquist, 0.0) : finite);
        increment_ = clamped / sampleRate;
    }

    /// Sets the phase advance per sample directly, in turns, signed. Clamped to +/-kMaxIncrement,
    /// the same half-turn limit set() applies at the Nyquist frequency: a step beyond half a turn
    /// per sample is a discontinuity no residual can band-limit, so the residual for it is the one
    /// at that limit and the phase, if the caller lets it run, moves at that limit. NaN reads as 0.
    ///
    /// For phase modulation the caller computes the effective increment - the carrier's plus the
    /// modulator's difference between this sample and the next, wrapped to the nearest turn - and
    /// hands it here before tick(); the residual is then computed from the rate the phase is really
    /// moving at instead of the carrier's, which is what keeps the alias rejection under
    /// modulation (the difference is measured in the tests). A caller that also calls reset(phase)
    /// every sample keeps its phase exactly its own, and the increment then informs the residual
    /// alone.
    void setIncrement(double turnsPerSample) noexcept {
        const double value = turnsPerSample == turnsPerSample ? turnsPerSample : 0.0; // NaN
        increment_ = value > kMaxIncrement ? kMaxIncrement : (value < -kMaxIncrement ? -kMaxIncrement : value);
    }

    /// The largest magnitude of increment, just under half a turn per sample (the Nyquist limit).
    static constexpr double kMaxIncrement = 0.5 - 0x1p-54;

    void setWaveform(Waveform waveform) noexcept { waveform_ = waveform; }

    /// Pulse width in (0, 1); 0.5 is a square wave. Clamped to [0.01, 0.99].
    void setPulseWidth(float width) noexcept { width_ = width < 0.01f ? 0.01f : (width > 0.99f ? 0.99f : width); }

    /// Restarts at `phase` turns (wrapped into [0, 1)). A phase that is not a finite number reads as
    /// 0; every finite phase gives the bits it always gave.
    void reset(double phase = 0.0) noexcept {
        const double wrapped = phase - std::floor(phase);
        phase_ = wrapped == wrapped ? wrapped : 0.0; // NaN, which an infinite phase wraps to as well
    }

    [[nodiscard]] Waveform waveform() const noexcept { return waveform_; }
    [[nodiscard]] float pulseWidth() const noexcept { return width_; }
    [[nodiscard]] double phase() const noexcept { return phase_; }
    /// Turns per sample, signed: negative after setIncrement() with a negative value.
    [[nodiscard]] double increment() const noexcept { return increment_; }

    /// One sample; advances the phase.
    [[nodiscard]] float tick() noexcept {
        const auto t = static_cast<float>(phase_);
        // The residual's width is how fast the phase moves, whichever way (see the note at the top).
        const auto dt = static_cast<float>(increment_ < 0.0 ? -increment_ : increment_);
        float value = 0.0f;
        switch (waveform_) {
        case Waveform::Sine:
            value = fastSin(t);
            break;
        case Waveform::Saw:
            // Rising ramp with a drop of 2 at the wrap.
            value = 2.0f * t - 1.0f - 2.0f * stepResidual(t, dt);
            break;
        case Waveform::Pulse:
            // +2 at phase 0, -2 at the width.
            value = (t < width_ ? 1.0f : -1.0f) + 2.0f * (stepResidual(t, dt) - stepResidual(wrap(t - width_), dt));
            break;
        case Waveform::Triangle: {
            // The slope changes by +8 per turn at phase 0 and by -8 at phase 0.5; per sample that
            // is 8 dt, the unit the integrated residual is expressed in.
            const float naive = t < 0.5f ? (4.0f * t - 1.0f) : (3.0f - 4.0f * t);
            const float slopeStep = 8.0f * dt;
            value = naive + slopeStep * (slopeResidual(t, dt) - slopeResidual(wrap(t - 0.5f), dt));
            break;
        }
        }
        phase_ += increment_;
        if (phase_ >= 1.0) {
            phase_ -= 1.0;
        } else if (phase_ < 0.0) { // never with a non-negative increment: the forward path is unchanged
            phase_ += 1.0;
        }
        return value;
    }

    void process(float* out, std::uint32_t frames) noexcept {
        for (std::uint32_t i = 0; i < frames; ++i) {
            out[i] = tick();
        }
    }

    /// The four-point residual of a unit step at phase 0 for a sample at phase `t` (turns), with
    /// `dt` turns per sample. Non-zero within two samples of the edge on either side.
    [[nodiscard]] static float stepResidual(float t, float dt) noexcept {
        if (dt <= 0.0f) {
            return 0.0f;
        }
        const float reach = 2.0f * dt;
        if (t < reach) {
            return residualAfter(t / dt);
        }
        if (t > 1.0f - reach) {
            return residualBefore((t - 1.0f) / dt);
        }
        return 0.0f;
    }

    /// The integrated residual for a slope change of one unit per sample at phase 0.
    [[nodiscard]] static float slopeResidual(float t, float dt) noexcept {
        if (dt <= 0.0f) {
            return 0.0f;
        }
        const float reach = 2.0f * dt;
        if (t < reach) {
            return integralAfter(t / dt);
        }
        if (t > 1.0f - reach) {
            return integralBefore((t - 1.0f) / dt);
        }
        return 0.0f;
    }

private:
    [[nodiscard]] static float wrap(float t) noexcept { return t < 0.0f ? t + 1.0f : (t >= 1.0f ? t - 1.0f : t); }

    // r(x) for x in [0, 2): the samples after the edge.
    [[nodiscard]] static float residualAfter(float x) noexcept {
        if (x < 1.0f) {
            const float x2 = x * x;
            return -0.5f + (2.0f / 3.0f) * x - x2 * x / 3.0f + x2 * x2 / 8.0f;
        }
        const float y = 2.0f - x;
        const float y2 = y * y;
        return -(y2 * y2) / 24.0f;
    }

    // r(x) for x in [-2, 0): the samples before the edge.
    [[nodiscard]] static float residualBefore(float x) noexcept {
        if (x >= -1.0f) {
            const float x2 = x * x;
            return 0.5f + (2.0f / 3.0f) * x - x2 * x / 3.0f - x2 * x2 / 8.0f;
        }
        const float y = x + 2.0f;
        const float y2 = y * y;
        return (y2 * y2) / 24.0f;
    }

    // R(x) = integral of r from -2 to x, for x in [0, 2).
    [[nodiscard]] static float integralAfter(float x) noexcept {
        if (x < 1.0f) {
            const float x2 = x * x;
            const float x4 = x2 * x2;
            return 7.0f / 30.0f - 0.5f * x + x2 / 3.0f - x4 / 12.0f + x4 * x / 40.0f;
        }
        const float y = 2.0f - x;
        const float y2 = y * y;
        return (y2 * y2 * y) / 120.0f;
    }

    // R(x) for x in [-2, 0).
    [[nodiscard]] static float integralBefore(float x) noexcept {
        if (x >= -1.0f) {
            const float x2 = x * x;
            const float x4 = x2 * x2;
            return 7.0f / 30.0f + 0.5f * x + x2 / 3.0f - x4 / 12.0f - x4 * x / 40.0f;
        }
        const float y = x + 2.0f;
        const float y2 = y * y;
        return (y2 * y2 * y) / 120.0f;
    }

    double phase_ = 0.0;
    double increment_ = 0.0;
    float width_ = 0.5f;
    Waveform waveform_ = Waveform::Saw;
};

} // namespace keel::dsp
