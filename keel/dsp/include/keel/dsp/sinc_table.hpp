#pragma once

// Windowed-sinc interpolation kernels, tabulated per fractional phase, for the Sinc8/Sinc16
// interpolation policies (keel/dsp/interpolation.hpp).
//
// Ownership: whoever prepares the audio path (an engine's prepare(), later the framework's
// initialize() registry) owns one SincTable per tap count and constructs the policy from it.
// The table is a plain value type: built entirely by its constructor (non-real-time, allocates)
// and immutable afterwards, so any number of audio-thread readers may share it once the owner
// has established the usual prepare()->process() happens-before (document 04).
//
// Measured interpolation error (double evaluation, unit-amplitude sine, 64 fractional offsets,
// max |y - true|) at 0.05 / 0.10 / 0.25 / 0.50 / 0.70 of Nyquist:
//
//     Linear             3.1e-3  1.2e-2  7.0e-2  2.1e-1  5.4e-1
//     Hermite4           6.2e-5  5.1e-4  8.9e-3  9.3e-2  3.6e-1
//     Sinc8  (beta 5.5)  6.5e-4  1.1e-3  8.0e-4  2.0e-3  9.2e-2
//     Sinc16 (beta 8.5)  3.1e-5  2.4e-5  2.0e-5  5.7e-5  2.9e-3
//
// Table interpolation (oversample 512 with linear row blending, compared with 8192) contributes
// <= 1.7e-6; float evaluation adds ~1e-7 x taps. Note that Sinc8 is *worse* than Hermite4 below
// ~0.1 Nyquist (Kaiser passband ripple) and only wins above it; Sinc16 wins everywhere. The v1
// kernels have a fixed cutoff at the source Nyquist, so they reduce imaging (interpolation
// error) but do not reduce aliasing when reading faster than 1x; the `cutoff` parameter exists
// so an engine can later build reduced-cutoff tables for large upward pitch ratios.
//
// What the table bounds: reading a unit sine at one of these frequencies, each read is the sine's
// true value at that position plus at most the tabulated E (to the resolution of the 64 offsets),
// so nothing the policy adds to it, an image included, can be a sinusoid larger than 2E. What it
// does not: no policy band-limits for an increment above 1, Linear and Hermite4 no more than the
// sinc kernels. Read faster than 1x, the true value a policy reconstructs is already the folded
// signal, so the more accurate the policy the more of the fold it passes. Substrate's grain design
// said the same (legacy/substrate/docs/architecture/09-granular-engine-design.md, the renderer's
// rules); docs/GRAINS.md §5 says what it means for grains.

#include <keel/base/platform.hpp>
#include <keel/base/roles.hpp>

#include <cstddef>
#include <vector>

namespace keel::dsp {

/// Phase-major table of windowed-sinc kernels: row p (p in [0, oversample + 1]) holds the
/// `taps` weights for fractional phase p / oversample. Rows `oversample` (phase 1.0 == row 0
/// shifted one tap) and `oversample + 1` (phase 1 + 1/oversample) are computed by the same
/// formula and exist so that a reader may always address row p + 1 and may land on row
/// `oversample` when a float fraction rounds to exactly 1.0f.
///
/// Every row is normalised to unit sum in double (DC gain 1 for every phase) and row 0 is the
/// exact delta (the sinc is evaluated with an identity that yields exact zeros at integer
/// offsets), so interpolation at an integer position reproduces the sample bit-exactly.
///
/// Thread role: constructor non-real-time (allocates one std::vector<float>); all other
/// members are real-time safe, noexcept and allocation-free.
class SincTable {
public:
    /// Default Kaiser beta for a tap count: 5.5 for 8 taps, 8.5 for 16 (and for anything else).
    [[nodiscard]] static constexpr double defaultKaiserBeta(int taps) noexcept
    {
        return taps == 8 ? 5.5 : 8.5;
    }

    /// Builds the table with the default Kaiser beta for `taps` and cutoff 1.0.
    /// Preconditions: taps even and in [2, 64] (8 or 16 for the shipped policies), oversample
    /// in [1, 65536]. Non-real-time: it allocates, so it takes the token (docs/REALTIME_SAFETY.md L1).
    SincTable(const base::NonRealtime& nrt, int taps, int oversample = 512);

    /// Builds the table with an explicit Kaiser beta (> 0) and cutoff (fraction of Nyquist in
    /// (0, 1]). Non-real-time.
    SincTable(const base::NonRealtime& nrt, int taps, int oversample, double kaiserBeta, double cutoff);

    /// The constructors without the token, as they were before 2026-09-16; kept for one release
    /// (docs/SDK.md §5).
    KEEL_DEPRECATED("pass a keel::base::NonRealtime token: SincTable(nrt, taps, oversample)")
    explicit SincTable(int taps, int oversample = 512);
    KEEL_DEPRECATED("pass a keel::base::NonRealtime token: SincTable(nrt, taps, oversample, kaiserBeta, cutoff)")
    SincTable(int taps, int oversample, double kaiserBeta, double cutoff);

    /// Copies allocate (non-real-time); moves do not.
    SincTable(const SincTable& other);
    SincTable(SincTable&& other) noexcept;
    SincTable& operator=(const SincTable& other);
    SincTable& operator=(SincTable&& other) noexcept;
    ~SincTable() = default;

    /// Pointer to the `taps()` weights of row `phaseIndex`. Precondition: 0 <= phaseIndex <=
    /// oversample() + 1. Rows are contiguous, so row(p) + taps() == row(p + 1). Real-time safe.
    [[nodiscard]] const float* row(int phaseIndex) const noexcept KEEL_RT;

    [[nodiscard]] int taps() const noexcept { return taps_; }
    [[nodiscard]] int oversample() const noexcept { return oversample_; }
    [[nodiscard]] double kaiserBeta() const noexcept { return beta_; }
    [[nodiscard]] double cutoff() const noexcept { return cutoff_; }

    /// Number of rows stored: oversample() + 2.
    [[nodiscard]] int rows() const noexcept { return oversample_ + 2; }

    /// Bytes allocated by the constructor ((oversample + 2) * taps * 4 plus alignment padding).
    [[nodiscard]] std::size_t footprintBytes() const noexcept KEEL_RT;

private:
    struct Build {};
    SincTable(Build, int taps, int oversample, double kaiserBeta, double cutoff);

    /// Float offset from `base` to the first 64-byte boundary at or after it.
    [[nodiscard]] static std::size_t alignedOffset(const float* base) noexcept KEEL_RT;
    void build();

    std::vector<float> storage_;
    const float* rows_ = nullptr;  ///< 64-byte aligned start of row 0 inside storage_
    int taps_ = 0;
    int oversample_ = 0;
    double beta_ = 0.0;
    double cutoff_ = 1.0;
};

}  // namespace keel::dsp
