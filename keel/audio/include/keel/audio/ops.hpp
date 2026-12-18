#pragma once

#include <keel/audio/interleaved.hpp>
#include <keel/audio/view.hpp>
#include <keel/base/platform.hpp>

#include <cmath>
#include <cstdint>

// Realtime block operations on float views, dispatched to the active SIMD target. Channel and
// frame counts are taken as the minimum of the operands where two views are involved.

namespace keel::audio {

void clear(View<float> view) noexcept KEEL_RT;
void fill(View<float> view, float value) noexcept KEEL_RT;
void copy(View<float> dst, View<const float> src) noexcept KEEL_RT;
/// dst += src * gain
void add(View<float> dst, View<const float> src, float gain = 1.0f) noexcept KEEL_RT;
void scale(View<float> view, float gain) noexcept KEEL_RT;
/// Linear gain ramp: frame i is scaled by from + (to - from) * i / numFrames.
void applyRamp(View<float> view, float from, float to) noexcept KEEL_RT;
/// Largest absolute sample over all channels (0 for an empty view).
float peak(View<const float> view) noexcept KEEL_RT;
/// Root mean square over all channels and frames (0 for an empty view).
float rms(View<const float> view) noexcept KEEL_RT;
bool isFinite(View<const float> view) noexcept KEEL_RT;

/// Planar → interleaved; channel and frame counts are the minimum of both operands.
void interleave(View<const float> src, Interleaved<float> dst) noexcept KEEL_RT;
void deinterleave(Interleaved<const float> src, View<float> dst) noexcept KEEL_RT;

/// The integer code nearest `x` in a coding of N bits, where `full` is 2^(N-1) steps: a tie goes to
/// the even code, the result is held to [-full, full - 1], `dither` (in steps) is added before the
/// rounding, and a sample that is not finite is code 0.
///
/// This is the one float-to-integer rule in Keel: the conversions below use it at the device edge and
/// `audiofile`'s WAVE writer uses it for a file (docs/AUDIO_FILES.md section 8). It inverts the
/// k / 2^(N-1) that every reader scales an integer sample by, so an integer sample read as float and
/// written back is the code it started as - which scaling by 2^(N-1) - 1 is not, since it moves every
/// code above half scale down a step. A tie goes to the even code because ties are not a corner case
/// at 24 bits: every float from 0.5 up is either a code or exactly halfway between two, and rounding
/// those away from zero biases the signal outwards. The arithmetic is exact and ignores the thread's
/// rounding mode, which `std::nearbyint` would follow.
[[nodiscard]] inline std::int32_t integerCode(float x, double full, double dither = 0.0) noexcept KEEL_RT {
    if (!std::isfinite(x)) {
        return 0;
    }
    double scaled = static_cast<double>(x) * full + dither;
    // Holding the value to the codes that exist before it is rounded gives the same code as after,
    // because both limits are whole numbers.
    scaled = scaled < -full ? -full : (scaled > full - 1.0 ? full - 1.0 : scaled);
    const bool tie = std::fabs(scaled - std::trunc(scaled)) == 0.5;
    return static_cast<std::int32_t>(tie ? 2.0 * std::round(scaled * 0.5) : std::round(scaled));
}

/// Integer conversions at device and file edges (full-scale = 1.0; inputs beyond [-1, 1] clamp).
/// A float-to-integer conversion follows `integerCode` above at its depth; an integer-to-float one
/// divides by 2^(N-1), so -1.0 is the lowest code and +1.0 is one step past the highest.
void convertInt16ToFloat(const int16_t* src, float* dst, uint32_t count) noexcept KEEL_RT;
void convertFloatToInt16(const float* src, int16_t* dst, uint32_t count) noexcept KEEL_RT;
void convertInt32ToFloat(const int32_t* src, float* dst, uint32_t count) noexcept KEEL_RT;
void convertFloatToInt32(const float* src, int32_t* dst, uint32_t count) noexcept KEEL_RT;
/// Packed little-endian 24-bit samples (three bytes each).
void convertInt24ToFloat(const unsigned char* src, float* dst, uint32_t count) noexcept KEEL_RT;
void convertFloatToInt24(const float* src, unsigned char* dst, uint32_t count) noexcept KEEL_RT;
void convertFloatToDouble(const float* src, double* dst, uint32_t count) noexcept KEEL_RT;
void convertDoubleToFloat(const double* src, float* dst, uint32_t count) noexcept KEEL_RT;

/// Name of the kernel table in use ("baseline", "avx2", "neon").
const char* activeKernelName() noexcept KEEL_RT;

} // namespace keel::audio
