#pragma once

// keel:fragment keel_add_simd_kernels
// The lane-parallel steps of the voice lanes (voice_lanes.hpp) over simd vectors: eight float
// lanes, the phases in two double vectors. Include from a translation unit compiled by
// keel_add_simd_kernels only: the vector types and everything here resolve to that unit's
// instruction-set target (the namespace carries the target's name), and every function follows
// the scalar PolyBlepOscillator::tick, fastSin and svfTick expression for expression, in the same
// order, so a lane's samples are the scalar objects' samples bit for bit on every target (no
// fused multiply-adds: the framework compiles without contraction, and none is used here).

#include <keel/dsp/math.hpp>
#include <keel/dsp/oscillator.hpp>
#include <keel/dsp/voice_lanes.hpp>
#include <keel/simd/vec.hpp>

#include <cstdint>

#if !defined(KEEL_SIMD_MULTI_TARGET)
#error "voice_lane_kernels.hpp is for sources compiled by keel_add_simd_kernels"
#endif

namespace keel::dsp::lanes::KEEL_SIMD_TARGET_NAME {

using F8 = simd::Vec<float, 8>;
using F4 = simd::Vec<float, 4>;
using D4 = simd::Vec<double, 4>;
using M8 = simd::Mask<float, 8>;

/// t < 0 ? t + 1 : (t >= 1 ? t - 1 : t)
KEEL_SIMD_INLINE F8 wrapTurns(F8 t) noexcept {
    const F8 one = F8::broadcast(1.0f);
    const F8 zero = F8::zero();
    return simd::select(simd::lessThan(t, zero), t + one, simd::select(simd::greaterEqual(t, one), t - one, t));
}

// The four residual polynomials of the oscillator, both branches computed and one selected.
KEEL_SIMD_INLINE F8 residualAfter(F8 x) noexcept {
    const F8 x2 = x * x;
    const F8 inner = F8::broadcast(-0.5f) + F8::broadcast(2.0f / 3.0f) * x - x2 * x / F8::broadcast(3.0f) + x2 * x2 / F8::broadcast(8.0f);
    const F8 y = F8::broadcast(2.0f) - x;
    const F8 y2 = y * y;
    const F8 outer = -(y2 * y2) / F8::broadcast(24.0f);
    return simd::select(simd::lessThan(x, F8::broadcast(1.0f)), inner, outer);
}

KEEL_SIMD_INLINE F8 residualBefore(F8 x) noexcept {
    const F8 x2 = x * x;
    const F8 inner = F8::broadcast(0.5f) + F8::broadcast(2.0f / 3.0f) * x - x2 * x / F8::broadcast(3.0f) - x2 * x2 / F8::broadcast(8.0f);
    const F8 y = x + F8::broadcast(2.0f);
    const F8 y2 = y * y;
    const F8 outer = (y2 * y2) / F8::broadcast(24.0f);
    return simd::select(simd::greaterEqual(x, F8::broadcast(-1.0f)), inner, outer);
}

KEEL_SIMD_INLINE F8 integralAfter(F8 x) noexcept {
    const F8 x2 = x * x;
    const F8 x4 = x2 * x2;
    const F8 inner = F8::broadcast(7.0f / 30.0f) - F8::broadcast(0.5f) * x + x2 / F8::broadcast(3.0f) - x4 / F8::broadcast(12.0f) + x4 * x / F8::broadcast(40.0f);
    const F8 y = F8::broadcast(2.0f) - x;
    const F8 y2 = y * y;
    const F8 outer = (y2 * y2 * y) / F8::broadcast(120.0f);
    return simd::select(simd::lessThan(x, F8::broadcast(1.0f)), inner, outer);
}

KEEL_SIMD_INLINE F8 integralBefore(F8 x) noexcept {
    const F8 x2 = x * x;
    const F8 x4 = x2 * x2;
    const F8 inner = F8::broadcast(7.0f / 30.0f) + F8::broadcast(0.5f) * x + x2 / F8::broadcast(3.0f) - x4 / F8::broadcast(12.0f) - x4 * x / F8::broadcast(40.0f);
    const F8 y = x + F8::broadcast(2.0f);
    const F8 y2 = y * y;
    const F8 outer = (y2 * y2 * y) / F8::broadcast(120.0f);
    return simd::select(simd::greaterEqual(x, F8::broadcast(-1.0f)), inner, outer);
}

/// PolyBlepOscillator::stepResidual per lane: within two samples of the edge at phase 0 the
/// residual of a unit step, else 0 (and 0 for a lane with no increment).
KEEL_SIMD_INLINE F8 stepResidual(F8 t, F8 dt) noexcept {
    const F8 zero = F8::zero();
    const F8 one = F8::broadcast(1.0f);
    const F8 reach = F8::broadcast(2.0f) * dt;
    const F8 after = residualAfter(t / dt);
    const F8 before = residualBefore((t - one) / dt);
    const F8 inReach = simd::select(simd::lessThan(t, reach), after, simd::select(simd::greaterThan(t, one - reach), before, zero));
    return simd::select(simd::lessEqual(dt, zero), zero, inReach);
}

/// PolyBlepOscillator::slopeResidual per lane.
KEEL_SIMD_INLINE F8 slopeResidual(F8 t, F8 dt) noexcept {
    const F8 zero = F8::zero();
    const F8 one = F8::broadcast(1.0f);
    const F8 reach = F8::broadcast(2.0f) * dt;
    const F8 after = integralAfter(t / dt);
    const F8 before = integralBefore((t - one) / dt);
    const F8 inReach = simd::select(simd::lessThan(t, reach), after, simd::select(simd::greaterThan(t, one - reach), before, zero));
    return simd::select(simd::lessEqual(dt, zero), zero, inReach);
}

/// dsp::fastSin per lane: the residual to the nearest integer turn, folded onto a quarter turn
/// either side of zero (sin(2 pi t) = sin(2 pi (0.5 - t))), then the odd polynomial.
KEEL_SIMD_INLINE F8 sinTurns(F8 turns) noexcept {
    const F8 residual = turns - simd::floor(turns + F8::broadcast(0.5f));
    const F8 quarter = F8::broadcast(0.25f);
    const F8 half = F8::broadcast(0.5f);
    const F8 r = simd::select(simd::greaterThan(residual, quarter), half - residual,
                              simd::select(simd::lessThan(residual, -quarter), -half - residual, residual));
    const F8 s = r * r;
    return r * (F8::broadcast(detail::kSinC1) + s * (F8::broadcast(detail::kSinC3) + s * (F8::broadcast(detail::kSinC5) + s * (F8::broadcast(detail::kSinC7) + s * F8::broadcast(detail::kSinC9)))));
}

/// One sample of eight oscillator lanes of waveform W (PolyBlepOscillator::tick per lane):
/// returns the samples and advances the phases (wrapped at one turn).
template <Waveform W>
KEEL_SIMD_INLINE F8 oscillatorTick(D4& phaseLo, D4& phaseHi, D4 incrementLo, D4 incrementHi, F8 width) noexcept {
    const F8 t = F8::join(simd::toFloat(phaseLo), simd::toFloat(phaseHi));
    const F8 dt = F8::join(simd::toFloat(incrementLo), simd::toFloat(incrementHi));
    const F8 one = F8::broadcast(1.0f);
    const F8 two = F8::broadcast(2.0f);
    F8 value;
    if constexpr (W == Waveform::Sine) {
        value = sinTurns(t);
    } else if constexpr (W == Waveform::Saw) {
        value = two * t - one - two * stepResidual(t, dt);
    } else if constexpr (W == Waveform::Pulse) {
        const F8 naive = simd::select(simd::lessThan(t, width), one, -one);
        value = naive + two * (stepResidual(t, dt) - stepResidual(wrapTurns(t - width), dt));
    } else {
        const F8 half = F8::broadcast(0.5f);
        const F8 four = F8::broadcast(4.0f);
        const F8 naive = simd::select(simd::lessThan(t, half), four * t - one, F8::broadcast(3.0f) - four * t);
        const F8 slopeStep = F8::broadcast(8.0f) * dt;
        value = naive + slopeStep * (slopeResidual(t, dt) - slopeResidual(wrapTurns(t - half), dt));
    }
    const D4 oneD = D4::broadcast(1.0);
    phaseLo = phaseLo + incrementLo;
    phaseLo = simd::select(simd::greaterEqual(phaseLo, oneD), phaseLo - oneD, phaseLo);
    phaseHi = phaseHi + incrementHi;
    phaseHi = simd::select(simd::greaterEqual(phaseHi, oneD), phaseHi - oneD, phaseHi);
    return value;
}

/// One sample of eight SVF lanes (svfTick per lane), returning the low-pass output and advancing
/// the integrator states.
KEEL_SIMD_INLINE F8 svfLowpass(F8 a1, F8 a2, F8 a3, F8& ic1, F8& ic2, F8 v0) noexcept {
    const F8 in = v0 + F8::broadcast(kAntiDenormal);
    const F8 v3 = in - ic2;
    const F8 v1 = a1 * ic1 + a2 * v3;
    const F8 v2 = ic2 + a2 * ic1 + a3 * v3;
    const F8 two = F8::broadcast(2.0f);
    ic1 = two * v1 - ic1;
    ic2 = two * v2 - ic2;
    return v2;
}

} // namespace keel::dsp::lanes::KEEL_SIMD_TARGET_NAME
