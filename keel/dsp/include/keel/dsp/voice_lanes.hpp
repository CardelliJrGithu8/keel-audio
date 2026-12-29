#pragma once

#include <keel/dsp/filters.hpp>
#include <keel/dsp/oscillator.hpp>

#include <cmath>
#include <cstdint>

// Voice lanes (docs/DSP_DESIGN.md §9): structure-of-arrays state for N voices of the polyBLEP
// oscillator and the state-variable filter. A product sets a lane per voice at its control ticks
// in scalar code (the same clamps and designers as PolyBlepOscillator::set and Svf::set) and
// advances every lane at once from a kernel compiled per instruction-set target
// (detail/voice_lane_kernels.hpp). Lanes are voices: a lane follows PolyBlepOscillator::tick and
// svfTick operation for operation, so the batching changes who computes a voice, never its
// samples, and a render stays independent of the block plan and of the worker count.
// Every member is realtime-safe; the structs are trivially copyable and own no memory.

namespace keel::dsp {

template <int N>
struct OscillatorLanes {
    static constexpr int kLanes = N;
    double phase[static_cast<std::size_t>(N)] = {};     ///< turns in [0, 1)
    double increment[static_cast<std::size_t>(N)] = {}; ///< turns per sample
    float width = 0.5f;       ///< pulse width, one per batch (clamped to [0.01, 0.99])
    Waveform waveform = Waveform::Saw;

    /// Sets a lane's frequency: `hz` clamped to [0, sampleRate / 2), and NaN read as 0, as
    /// PolyBlepOscillator::set. Lanes take non-negative increments only: the scalar oscillator's
    /// signed setIncrement() has no lane form, and a negative increment written into `increment[]`
    /// directly is not wrapped. The NaN rule matters more here than in the scalar oscillator: a
    /// lane goes on being computed after its voice has stopped, so one NaN phase made the sum of
    /// the whole batch NaN, the other voices included (the scalar edition got the rule on
    /// 2026-11-11 and the lanes on 2026-11-12).
    void set(int lane, double hz, double sampleRate) noexcept {
        const double nyquist = sampleRate * 0.5;
        const double finite = hz == hz ? hz : 0.0; // NaN
        const double clamped = finite < 0.0 ? 0.0 : (finite >= nyquist ? std::nextafter(nyquist, 0.0) : finite);
        increment[lane] = clamped / sampleRate;
    }
    /// Restarts a lane at `turns` (wrapped into [0, 1)). A phase that is not a finite number reads
    /// as 0; every finite phase gives the bits it always gave.
    void reset(int lane, double turns = 0.0) noexcept {
        const double wrapped = turns - std::floor(turns);
        phase[lane] = wrapped == wrapped ? wrapped : 0.0; // NaN, which an infinite phase wraps to as well
    }
    void setPulseWidth(float w) noexcept { width = w < 0.01f ? 0.01f : (w > 0.99f ? 0.99f : w); }
};

template <int N>
struct SvfLanes {
    static constexpr int kLanes = N;
    float a1[static_cast<std::size_t>(N)] = {};
    float a2[static_cast<std::size_t>(N)] = {};
    float a3[static_cast<std::size_t>(N)] = {};
    float k[static_cast<std::size_t>(N)] = {};
    float ic1[static_cast<std::size_t>(N)] = {}; ///< the integrator states (SvfState per lane)
    float ic2[static_cast<std::size_t>(N)] = {};

    /// Designs a lane's coefficients: SvfCoefficients::make, one tan().
    void set(int lane, double hz, double q, double sampleRate) noexcept {
        const SvfCoefficients c = SvfCoefficients::make(hz, q, sampleRate);
        a1[lane] = c.a1;
        a2[lane] = c.a2;
        a3[lane] = c.a3;
        k[lane] = c.k;
    }
    void setCoefficients(int lane, const SvfCoefficients& c) noexcept {
        a1[lane] = c.a1;
        a2[lane] = c.a2;
        a3[lane] = c.a3;
        k[lane] = c.k;
    }
    /// Clears a lane's integrator states; the coefficients are kept.
    void reset(int lane) noexcept {
        ic1[lane] = 0.0f;
        ic2[lane] = 0.0f;
    }
};

} // namespace keel::dsp
