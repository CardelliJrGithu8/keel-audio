#pragma once

// Audio unit conversions: decibels, MIDI notes, semitone ratios, seconds to frames.
//
// The float functions are real-time safe (any role, no allocation, no libm transcendental;
// they compose the util fast approximations and inherit their bounds: fastPow2 5e-7 relative,
// fastLog2 5e-7 absolute). The exact* double versions call std::exp2/std::log2 and are for
// non-real-time code (coefficient design, state serialisation) and for tests.

#include <keel/dsp/types.hpp>
#include <keel/dsp/math.hpp>

#include <cmath>
#include <cstdint>

namespace keel::dsp {

/// log2(10) / 20: dB -> binary exponent.
inline constexpr float kDbToPow2 = 0.16609640474f;
/// 20 * log10(2): binary exponent -> dB.
inline constexpr float kPow2ToDb = 6.02059991f;
/// Gains below this are reported as the -180 dB floor by gainToDb.
inline constexpr float kGainFloor = 1.0e-9f;
/// Value returned by gainToDb for gains at or below kGainFloor.
inline constexpr float kDbFloor = -180.0f;
/// Reference pitch: MIDI note 69 (A4) in Hz.
inline constexpr float kA4Hz = 440.0f;
inline constexpr float kA4Note = 69.0f;
inline constexpr float kInvTwelve = 1.0f / 12.0f;

/// 10^(dB/20). dbToGain(0) == 1 exactly; inputs are effectively clamped to about
/// [-758, +764] dB by fastPow2. Relative error <= 5e-7 plus the rounding of dB * kDbToPow2.
[[nodiscard]] constexpr float dbToGain(float decibels) noexcept
{
    return fastPow2(decibels * kDbToPow2);
}

/// 20 * log10(gain) with a hard floor: any gain <= 1e-9 (including 0 and negatives) returns
/// exactly -180. Absolute error <= 1e-4 dB elsewhere.
[[nodiscard]] constexpr float gainToDb(float gain) noexcept
{
    return (gain <= kGainFloor) ? kDbFloor : kPow2ToDb * fastLog2(gain);
}

/// 440 * 2^((note - 69)/12). Exactly 440 at note 69 and exact at every octave of it (the
/// exponent is an exact integer there); relative error <= 1e-6 elsewhere (fastPow2's 5e-7 plus
/// the rounding of (note - 69) * kInvTwelve, measured 5.8e-7 near note 0.44). Fractional notes
/// are allowed (pitch bend).
[[nodiscard]] constexpr float midiToHz(float note) noexcept
{
    return kA4Hz * fastPow2((note - kA4Note) * kInvTwelve);
}

/// 69 + 12 * log2(hz / 440). Non-positive hz clamp inside fastLog2 to a finite value
/// (exactly -1443 = 69 + 12 * -126). Absolute error <= 1e-4 semitones for positive hz.
[[nodiscard]] constexpr float hzToMidi(float hz) noexcept
{
    return kA4Note + 12.0f * fastLog2(hz * (1.0f / kA4Hz));
}

/// 2^(semitones/12): the playback-rate ratio of a pitch shift. Exact at multiples of 12
/// (integer exponent), relative error <= 5e-7 elsewhere.
[[nodiscard]] constexpr float semitonesToRatio(float semitones) noexcept
{
    return fastPow2(semitones * kInvTwelve);
}

/// seconds * sampleRate rounded to the nearest frame (ties toward +infinity), saturated to the
/// Frames range. Non-finite products yield 0 for NaN and the saturation bound for
/// infinities. Any role, no allocation, no libm.
[[nodiscard]] constexpr Frames secondsToFrames(double seconds, double sampleRate) noexcept
{
    constexpr double kLow = -2147483648.0;
    constexpr double kHigh = 2147483647.0;
    const double frames = seconds * sampleRate;
    if (!(frames == frames)) {  // NaN
        return 0;
    }
    const double limited = clamp(frames, kLow, kHigh);
    const std::int64_t rounded = fastFloor(limited + 0.5);
    return static_cast<Frames>(
        clamp<std::int64_t>(rounded, static_cast<std::int64_t>(kLow), static_cast<std::int64_t>(kHigh)));
}

// ---------------------------------------------------------------------------------------------
// Exact double references. Non-real-time only (libm).
// ---------------------------------------------------------------------------------------------

/// 10^(dB/20) in double via std::exp2.
[[nodiscard]] inline double exactDbToGain(double decibels) noexcept
{
    return std::exp2(decibels * (0.05 * 3.3219280948873623));  // log2(10) / 20
}

/// 20 * log10(gain) in double via std::log2. Precondition: gain > 0.
[[nodiscard]] inline double exactGainToDb(double gain) noexcept
{
    return 6.020599913279624 * std::log2(gain);  // 20 * log10(2)
}

/// 440 * 2^((note - 69)/12) in double.
[[nodiscard]] inline double exactMidiToHz(double note) noexcept
{
    return 440.0 * std::exp2((note - 69.0) / 12.0);
}

/// 69 + 12 * log2(hz / 440) in double. Precondition: hz > 0.
[[nodiscard]] inline double exactHzToMidi(double hz) noexcept
{
    return 69.0 + 12.0 * std::log2(hz / 440.0);
}

}  // namespace keel::dsp
