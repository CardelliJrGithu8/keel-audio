#pragma once

#include <keel/base/platform.hpp>
#include <keel/simd/dispatch.hpp>

#include <cstdint>

// Per-target FFT kernels (docs/DSP_DESIGN.md §5, docs/adr/0004). Bodies live in
// src/kernels/fft_kernels.cpp, compiled once per instruction-set target; fftKernels(target)
// returns the table for a target and fftKernels() the one for simd::activeTarget().
//
// Data is interleaved complex: float pairs (re, im); `n` counts complex values. Twiddle tables
// are laid out by dsp::Fft (see fft.cpp): a fused pass of length L holds 4 * L floats
// [W1c | W1d | W2c | W2d], each twiddle duplicated into a lane pair, the imaginary parts stored
// with the sign pattern (+s, -s) that the interleaved multiply needs; a radix-2 pass of length n
// holds 2 * n floats [Wc | Wd]. `direction` is +1 for the forward transform and -1 for the
// inverse (conjugate twiddles, rotation by +i instead of -i).
// Every pointer type carries the realtime attribute so that annotated callers may call through it.

namespace keel::dsp::detail {

/// The first pass: the radix-2 stages of length 2 and 4 with their trivial twiddles; n >= 4.
using FftFirstPassFn = void (*)(float* data, std::uint32_t n, float direction) noexcept KEEL_RT;
/// The radix-2 stages of length `length` and 2 * length in one pass; length >= 8, 2 * length <= n.
using FftFusedPassFn = void (*)(float* data, std::uint32_t n, std::uint32_t length, const float* twiddles,
                                float direction) noexcept KEEL_RT;
/// One radix-2 stage of length n (the last stage when log2 n is odd); n >= 8.
using FftRadix2PassFn = void (*)(float* data, std::uint32_t n, const float* twiddles, float direction) noexcept KEEL_RT;
/// Multiplies the n complex values by `scale`.
using FftScaleFn = void (*)(float* data, std::uint32_t n, float scale) noexcept KEEL_RT;
/// The real-input split: forward turns the n / 2-point transform of (even, odd) sample pairs into
/// the n / 2 + 1 bins of the n-point real transform; inverse turns the bins back into the n / 2
/// complex values whose inverse transform is the (even, odd) sample pairs. `twiddles` holds
/// (cos, sin)(2 pi k / n) for k <= n / 2.
using FftRealSplitFn = void (*)(const float* in, float* out, std::uint32_t n, const float* twiddles) noexcept KEEL_RT;
/// acc += a * b over `floats` interleaved complex floats, with b supplied in the duplicated
/// layout the interleaved multiply wants: `bc` holds (re, re) and `bd` holds (-im, im) per bin
/// (dsp::Fft's twiddle layout; conv::ImpulseResponse stores its spectra so). `floats` is even.
using FftMacDupFn = void (*)(float* acc, const float* a, const float* bc, const float* bd, std::uint32_t floats) noexcept KEEL_RT;

struct FftKernels {
    FftFirstPassFn firstPass;
    FftFusedPassFn fusedPass;
    FftRadix2PassFn radix2Pass;
    FftScaleFn scale;
    FftRealSplitFn realSplitForward;
    FftRealSplitFn realSplitInverse;
    FftMacDupFn mulAccumulateDup;
    const char* name;
};

const FftKernels& fftKernels(simd::Target target) noexcept KEEL_RT;
const FftKernels& fftKernels() noexcept KEEL_RT;

} // namespace keel::dsp::detail
