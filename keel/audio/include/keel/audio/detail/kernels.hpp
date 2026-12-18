#pragma once

#include <keel/base/platform.hpp>
#include <keel/simd/dispatch.hpp>

#include <cstdint>

// Per-target kernel table for the audio module (docs/adr/0004). Kernel bodies live in
// src/kernels/audio_kernels.cpp, compiled once per instruction-set target; kernels(target)
// returns the table for a target and kernels() the one for simd::activeTarget().
// Every pointer type carries the realtime attribute so that annotated callers may call through it.

namespace keel::audio::detail {

using FillFn = void (*)(float* dst, uint32_t n, float value) noexcept KEEL_RT;
using CopyFn = void (*)(float* dst, const float* src, uint32_t n) noexcept KEEL_RT;
using AddScaledFn = void (*)(float* dst, const float* src, uint32_t n, float gain) noexcept KEEL_RT;
using ScaleFn = void (*)(float* dst, uint32_t n, float gain) noexcept KEEL_RT;
using RampFn = void (*)(float* dst, uint32_t n, float from, float to) noexcept KEEL_RT;
using ReduceFn = float (*)(const float* src, uint32_t n) noexcept KEEL_RT;
using PredicateFn = bool (*)(const float* src, uint32_t n) noexcept KEEL_RT;
using Interleave2Fn = void (*)(const float* left, const float* right, float* out, uint32_t n) noexcept KEEL_RT;
using Deinterleave2Fn = void (*)(const float* in, float* left, float* right, uint32_t n) noexcept KEEL_RT;
using Int16ToFloatFn = void (*)(const int16_t* src, float* dst, uint32_t n) noexcept KEEL_RT;
using FloatToInt16Fn = void (*)(const float* src, int16_t* dst, uint32_t n) noexcept KEEL_RT;
using Int32ToFloatFn = void (*)(const int32_t* src, float* dst, uint32_t n) noexcept KEEL_RT;
using FloatToInt32Fn = void (*)(const float* src, int32_t* dst, uint32_t n) noexcept KEEL_RT;

struct Kernels {
    FillFn fill;
    CopyFn copy;
    AddScaledFn addScaled;
    ScaleFn scale;
    RampFn ramp;
    ReduceFn peak;
    ReduceFn sumSquares;
    PredicateFn isFinite;
    Interleave2Fn interleave2;
    Deinterleave2Fn deinterleave2;
    Int16ToFloatFn int16ToFloat;
    FloatToInt16Fn floatToInt16;
    Int32ToFloatFn int32ToFloat;
    FloatToInt32Fn floatToInt32;
    const char* name;
};

const Kernels& kernels(simd::Target target) noexcept KEEL_RT;
const Kernels& kernels() noexcept KEEL_RT;

} // namespace keel::audio::detail
