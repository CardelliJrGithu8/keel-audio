#pragma once

#include <keel/base/assert.hpp>
#include <keel/base/platform.hpp>
#include <keel/base/roles.hpp>

#include <cmath>
#include <concepts>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>
#include <vector>

// Half-band FIR resampling by two, and cascades of it (docs/DSP_DESIGN.md section 7).
//
// A half-band low-pass has N = 4k - 1 taps, a centre tap of exactly 1/2 and zeros at every other
// even offset from the centre, so a 2x interpolator or decimator costs only the k non-zero
// side taps per output pair: the "straight" polyphase branch is a pure delay. The prototype here
// is a Kaiser-windowed sinc; the side taps are scaled so that both sides sum to exactly 1/2,
// which makes the DC gain 1 and leaves the passband droop a property of the window alone.
//
// Sample types: float and double. Every class is a template on the sample (BasicOversampler<double>
// and so on); the plain names (Oversampler, HalfBandUpsampler, HalfBandDownsampler) are the float
// instantiations, and they compute exactly what they computed before the template existed (bit for
// bit, checked against the previous header on MSVC and clang-cl, 2026-12-10). The double path keeps
// its taps, its histories and its arithmetic in double: asked for by the Electrical Abstractions
// work (KR-02, 2026-12-10), whose circuit solvers run in double and compare against a double
// reference.
//
// Latency (group delay of the symmetric FIR): (N - 1) / 2 samples at the higher of the two
// rates in either direction, so an up/down round trip delays by (N - 1) / 2 frames at the lower
// rate, an integer. Oversampler pads a cascade so its outer-rate latency is an integer too.
//
// Histories are mirrored rings: every sample is written twice, at w and at w + span, so the
// window of the last `span` samples is always contiguous and the tap loops carry no modulo.
// Filters allocate in prepare() (NonRealtime); process() allocates nothing. Every output frame
// is a function of the absolute input stream only, so a render is bit-identical for every block
// plan.

namespace keel::dsp {

/// The sample types the half-band filters run in.
template <class Sample>
concept HalfBandSample = std::same_as<Sample, float> || std::same_as<Sample, double>;

/// The side taps of a half-band prototype (the centre tap is 1/2 and implicit).
struct HalfBandDesign {
    static constexpr std::uint32_t kMaxSideTaps = 32;

    std::uint32_t taps = 0;             ///< N, 4k - 1
    std::uint32_t sideTaps = 0;         ///< k: non-zero taps on each side of the centre
    float side[kMaxSideTaps]{};         ///< h[c + (2i + 1)] for i in [0, k), symmetric around the centre (float path)
    double sideExact[kMaxSideTaps]{};   ///< the same taps for the double path: computed and scaled in double

    /// Kaiser-windowed sinc with `taps` rounded to 4k - 1 inside [7, 127] and window parameter `beta`.
    [[nodiscard]] static HalfBandDesign make(std::uint32_t taps, double beta);

    [[nodiscard]] constexpr std::uint32_t centre() const noexcept { return (taps - 1) / 2; }

    /// The side taps the `Sample` path multiplies by.
    template <HalfBandSample Sample>
    [[nodiscard]] const Sample* sides() const noexcept {
        if constexpr (std::same_as<Sample, float>) {
            return side;
        } else {
            return sideExact;
        }
    }

    /// The zero-phase gain at `cycles` cycles per sample of the filter's own (higher) rate, from the
    /// taps the `Sample` path uses, evaluated in double: 1/2 + 2 sum h_i cos(2 pi cycles (2i + 1)).
    /// It is 1 at DC and 1/2 at a quarter of the rate. Message thread (libm).
    template <HalfBandSample Sample>
    [[nodiscard]] double gain(double cycles) const noexcept {
        const Sample* h = sides<Sample>();
        double sum = 0.5;
        for (std::uint32_t i = 0; i < sideTaps; ++i) {
            sum += 2.0 * static_cast<double>(h[i]) * std::cos(2.0 * std::numbers::pi * cycles * (2.0 * i + 1.0));
        }
        return sum;
    }
};

/// The power series of the modified Bessel function I0, for window design.
[[nodiscard]] inline double besselI0(double x) noexcept {
    double sum = 1.0;
    double term = 1.0;
    const double quarter = 0.25 * x * x;
    for (int k = 1; k < 80; ++k) {
        term *= quarter / (static_cast<double>(k) * k);
        sum += term;
        if (term < 1e-17 * sum) {
            break;
        }
    }
    return sum;
}

inline HalfBandDesign HalfBandDesign::make(std::uint32_t taps, double beta) {
    HalfBandDesign d;
    std::uint32_t k = (taps + 1) / 4;
    if (k < 2) {
        k = 2;
    }
    if (k > kMaxSideTaps) {
        k = kMaxSideTaps;
    }
    d.taps = 4 * k - 1;
    d.sideTaps = k;
    const double c = d.centre();
    const double i0 = besselI0(beta);
    double raw[kMaxSideTaps]{};
    double sum = 0.0;
    for (std::uint32_t i = 0; i < k; ++i) {
        const double n = 2.0 * i + 1.0; // offset from the centre, always odd
        const double x = 0.5 * std::numbers::pi * n;
        const double sinc = 0.5 * std::sin(x) / x;
        const double r = n / c;
        const double window = besselI0(beta * std::sqrt(1.0 - r * r)) / i0;
        raw[i] = sinc * window;
        d.side[i] = static_cast<float>(raw[i]);
        sum += raw[i];
    }
    // One side sums to 1/4 so that both sides together contribute 1/2 (DC gain 1 with the centre tap).
    // The float taps are rounded before and after the scaling, as they always were (their values are
    // part of every product's sound); the double taps are scaled once, in double.
    const double scale = 0.25 / sum;
    for (std::uint32_t i = 0; i < k; ++i) {
        d.side[i] = static_cast<float>(static_cast<double>(d.side[i]) * scale);
        d.sideExact[i] = raw[i] * scale;
    }
    return d;
}

namespace detail {

/// A mirrored ring per channel: `span` distinct samples, stored twice so that the last `span`
/// samples read contiguously from `window(channel)` (oldest first, newest last).
template <HalfBandSample Sample>
class MirrorHistory {
public:
    void prepare(std::uint32_t channels, std::uint32_t span) {
        span_ = span;
        data_.assign(static_cast<std::size_t>(channels) * 2 * span, Sample(0));
        write_.assign(channels, 0);
    }

    void reset() noexcept {
        for (Sample& v : data_) {
            v = Sample(0);
        }
        for (std::uint32_t& w : write_) {
            w = 0;
        }
    }

    void swap(MirrorHistory& other) noexcept KEEL_RT {
        data_.swap(other.data_);
        write_.swap(other.write_);
    }

    [[nodiscard]] Sample* base(std::uint32_t channel) noexcept { return data_.data() + static_cast<std::size_t>(channel) * 2 * span_; }
    [[nodiscard]] std::uint32_t& write(std::uint32_t channel) noexcept { return write_[channel]; }
    [[nodiscard]] std::uint32_t span() const noexcept { return span_; }

    /// Pushes one sample; returns the contiguous window of the last `span` samples, newest last.
    [[nodiscard]] static const Sample* push(Sample* base, std::uint32_t& write, std::uint32_t span, Sample x) noexcept {
        base[write] = x;
        base[write + span] = x;
        const Sample* window = base + write + 1;
        write = (write + 1 == span) ? 0 : write + 1;
        return window;
    }

private:
    std::uint32_t span_ = 0;
    std::vector<Sample> data_;
    std::vector<std::uint32_t> write_;
};

} // namespace detail

/// 2x interpolator: frames in, 2 * frames out per channel. Output 2m + 1 is the input delayed
/// by k - 1 frames; output 2m is the side-tap sum over the 2k inputs around it.
template <HalfBandSample Sample>
class BasicHalfBandUpsampler {
public:
    void prepare(const base::NonRealtime& nrt, std::uint32_t channels, const HalfBandDesign& design) {
        static_cast<void>(nrt);
        design_ = design;
        channels_ = channels;
        history_.prepare(channels, 2 * design.sideTaps);
    }

    void reset() noexcept { history_.reset(); }

    /// Latency at the output rate: (N - 1) / 2 samples.
    [[nodiscard]] std::uint32_t latency() const noexcept { return design_.centre(); }
    [[nodiscard]] std::uint32_t channels() const noexcept { return channels_; }

    void swapState(BasicHalfBandUpsampler& other) noexcept KEEL_RT { history_.swap(other.history_); }

    /// `in` holds `frames` samples of `channel`, `out` receives 2 * frames.
    void process(std::uint32_t channel, const Sample* in, std::uint32_t frames, Sample* out) noexcept {
        const std::uint32_t k = design_.sideTaps;
        const Sample* side = design_.template sides<Sample>();
        const std::uint32_t span = history_.span();
        Sample* base = history_.base(channel);
        std::uint32_t write = history_.write(channel);
        for (std::uint32_t f = 0; f < frames; ++f) {
            // window[j] is the sample of age span - 1 - j: ages k - 1 - i and k + i sit at
            // window[k + i] and window[k - 1 - i], the mirror pair around the centre.
            const Sample* window = detail::MirrorHistory<Sample>::push(base, write, span, in[f]);
            Sample acc = Sample(0);
            for (std::uint32_t i = 0; i < k; ++i) {
                acc += side[i] * (window[k + i] + window[k - 1 - i]);
            }
            out[2 * f] = Sample(2) * acc;
            out[2 * f + 1] = window[k]; // age k - 1: the centre tap 1/2, times 2
        }
        history_.write(channel) = write;
    }

private:
    HalfBandDesign design_{};
    std::uint32_t channels_ = 0;
    detail::MirrorHistory<Sample> history_;
};

/// 2x decimator: 2 * frames in, frames out per channel.
template <HalfBandSample Sample>
class BasicHalfBandDownsampler {
public:
    void prepare(const base::NonRealtime& nrt, std::uint32_t channels, const HalfBandDesign& design) {
        static_cast<void>(nrt);
        design_ = design;
        channels_ = channels;
        even_.prepare(channels, 2 * design.sideTaps);
        odd_.prepare(channels, design.sideTaps + 1);
    }

    void reset() noexcept {
        even_.reset();
        odd_.reset();
    }

    /// Latency at the input (higher) rate: (N - 1) / 2 samples, i.e. k - 1/2 output frames.
    [[nodiscard]] std::uint32_t latency() const noexcept { return design_.centre(); }
    [[nodiscard]] std::uint32_t channels() const noexcept { return channels_; }

    void swapState(BasicHalfBandDownsampler& other) noexcept KEEL_RT {
        even_.swap(other.even_);
        odd_.swap(other.odd_);
    }

    /// `in` holds 2 * frames samples of `channel`, `out` receives frames.
    void process(std::uint32_t channel, const Sample* in, std::uint32_t frames, Sample* out) noexcept {
        const std::uint32_t k = design_.sideTaps;
        const Sample* side = design_.template sides<Sample>();
        const std::uint32_t span = even_.span();
        const std::uint32_t oddSpan = odd_.span();
        Sample* evenBase = even_.base(channel);
        Sample* oddBase = odd_.base(channel);
        std::uint32_t write = even_.write(channel);
        std::uint32_t oddWrite = odd_.write(channel);
        for (std::uint32_t f = 0; f < frames; ++f) {
            const Sample* window = detail::MirrorHistory<Sample>::push(evenBase, write, span, in[2 * f]);
            const Sample* oddWindow = detail::MirrorHistory<Sample>::push(oddBase, oddWrite, oddSpan, in[2 * f + 1]);
            Sample acc = Sample(0);
            for (std::uint32_t i = 0; i < k; ++i) {
                acc += side[i] * (window[k + i] + window[k - 1 - i]);
            }
            // The odd sample of age k (2m - c = 2(m - k) + 1) through the centre tap: oddWindow[0].
            out[f] = acc + Sample(0.5) * oddWindow[0];
        }
        even_.write(channel) = write;
        odd_.write(channel) = oddWrite;
    }

private:
    HalfBandDesign design_{};
    std::uint32_t channels_ = 0;
    detail::MirrorHistory<Sample> even_;
    detail::MirrorHistory<Sample> odd_;
};

using HalfBandUpsampler = BasicHalfBandUpsampler<float>;
using HalfBandDownsampler = BasicHalfBandDownsampler<float>;

/// A 1x, 2x, 4x or 8x oversampler: a cascade of half-band stages with a padding delay so that the
/// round-trip latency is an integer number of outer-rate frames. Stage 0 is the outermost (outer
/// rate to twice it); every stage uses the same design.
template <HalfBandSample Sample>
class BasicOversampler {
public:
    static constexpr std::uint32_t kDefaultTaps = 63;
    static constexpr double kDefaultBeta = 9.0;
    static constexpr std::uint32_t kMaxStages = 3;
    /// The band report() describes by default, as a fraction of the outer rate: 0.4 fs, 19.2 kHz at 48 kHz.
    static constexpr double kDefaultPassbandEdge = 0.4;
    /// Points per band at which report() evaluates the response.
    static constexpr std::uint32_t kReportPoints = 2049;

    /// What the prepared cascade does to a band [0, passbandEdge * fs] that passes up() and down().
    struct DesignReport {
        double passbandEdge = 0.0;          ///< the band reported on, as a fraction of the outer rate
        /// Largest deviation from 0 dB, in either direction, of the round trip (up() then down(): every
        /// stage's gain, squared) over [0, passbandEdge * fs]. 0 at 1x.
        double passbandRippleDb = 0.0;
        /// Smallest rejection, over every stage, of the band whose images up() makes and down() folds
        /// back onto [0, passbandEdge * fs]: [(2^s - edge) / 2^(s+1), 1/2] of stage s's rate. Images
        /// and aliases leave the cascade at least this far below the signal that made them. +infinity
        /// at 1x, where nothing is resampled.
        double stopbandAttenuationDb = 0.0;
        std::uint32_t latencyOuterFrames = 0; ///< latency(): the round trip, in outer frames, padding included
    };

    [[nodiscard]] static constexpr bool validFactor(std::uint32_t factor) noexcept {
        return factor == 1 || factor == 2 || factor == 4 || factor == 8;
    }

    /// `innerDelay` is a delay (in inner-rate samples) that the caller's own processing adds between
    /// up() and down(); the padding makes the total, including it, an integer number of outer frames.
    void prepare(const base::NonRealtime& nrt, std::uint32_t channels, std::uint32_t factor, std::uint32_t maxFrames,
                 std::uint32_t taps = kDefaultTaps, double beta = kDefaultBeta, std::uint32_t innerDelay = 0) {
        channels_ = channels;
        factor_ = validFactor(factor) ? factor : 1;
        maxFrames_ = maxFrames;
        design_ = HalfBandDesign::make(taps, beta);
        stages_ = factor_ == 8 ? 3u : (factor_ == 4 ? 2u : (factor_ == 2 ? 1u : 0u));
        for (std::uint32_t s = 0; s < stages_; ++s) {
            up_[s].prepare(nrt, channels, design_);
            down_[s].prepare(nrt, channels, design_);
        }
        mid_.assign(static_cast<std::size_t>(channels) * maxFrames * 2, Sample(0));
        mid4_.assign(stages_ == 3 ? static_cast<std::size_t>(channels) * maxFrames * 4 : 0, Sample(0));
        // Round-trip delay in innermost-rate samples: each stage adds (N - 1) at its own output
        // rate; an outer stage's samples count 2^(stages - 1 - s) times at the inner rate.
        std::uint32_t total = innerDelay;
        for (std::uint32_t s = 0; s < stages_; ++s) {
            total += (design_.taps - 1) * (1u << (stages_ - 1 - s));
        }
        pad_ = stages_ == 0 ? 0u : (factor_ - total % factor_) % factor_;
        latency_ = stages_ == 0 ? innerDelay : (total + pad_) / factor_;
        padSpan_ = pad_ + 1;
        padLine_.assign(static_cast<std::size_t>(channels) * padSpan_, Sample(0));
        padWrite_.assign(channels, 0);
    }

    void reset() noexcept {
        for (std::uint32_t s = 0; s < stages_; ++s) {
            up_[s].reset();
            down_[s].reset();
        }
        for (Sample& v : padLine_) {
            v = Sample(0);
        }
        for (std::uint32_t& w : padWrite_) {
            w = 0;
        }
    }

    /// Exchanges the signal memory with `other`, which must have been prepared identically
    /// (compare layoutKey()). Pointer swaps only: realtime-safe.
    void swapState(BasicOversampler& other) noexcept KEEL_RT {
        for (std::uint32_t s = 0; s < stages_; ++s) {
            up_[s].swapState(other.up_[s]);
            down_[s].swapState(other.down_[s]);
        }
        padLine_.swap(other.padLine_);
        padWrite_.swap(other.padWrite_);
    }

    /// Identifies the memory layout: channels, factor, taps, padding and block size.
    [[nodiscard]] std::uint64_t layoutKey() const noexcept KEEL_RT {
        return (static_cast<std::uint64_t>(channels_) << 48) | (static_cast<std::uint64_t>(factor_) << 40) |
               (static_cast<std::uint64_t>(design_.taps) << 32) | (static_cast<std::uint64_t>(pad_) << 24) | maxFrames_;
    }

    [[nodiscard]] std::uint32_t factor() const noexcept { return factor_; }
    [[nodiscard]] std::uint32_t channels() const noexcept { return channels_; }
    /// Round-trip latency in outer-rate frames (an integer by construction).
    [[nodiscard]] std::uint32_t latency() const noexcept { return latency_; }
    [[nodiscard]] std::uint32_t padFrames() const noexcept { return pad_; }
    [[nodiscard]] const HalfBandDesign& design() const noexcept { return design_; }

    /// The prepared cascade's passband ripple, image and alias rejection and latency, from the taps this
    /// sample type multiplies by, evaluated in double on kReportPoints points per band (both ends
    /// included). `passbandEdge` is clamped into [0.01, 0.49]. Message thread: libm, no allocation.
    [[nodiscard]] DesignReport report(double passbandEdge = kDefaultPassbandEdge) const noexcept {
        DesignReport out;
        const double edge = passbandEdge > 0.01 ? (passbandEdge < 0.49 ? passbandEdge : 0.49) : 0.01;
        out.passbandEdge = edge;
        out.latencyOuterFrames = latency_;
        if (stages_ == 0) {
            out.stopbandAttenuationDb = std::numeric_limits<double>::infinity();
            return out;
        }
        constexpr double tiny = 1e-300;
        double ripple = 0.0;
        for (std::uint32_t p = 0; p < kReportPoints; ++p) {
            const double f = edge * static_cast<double>(p) / static_cast<double>(kReportPoints - 1);
            double db = 0.0;
            for (std::uint32_t s = 0; s < stages_; ++s) {
                const double g = std::fabs(design_.template gain<Sample>(f / static_cast<double>(2u << s)));
                db += 40.0 * std::log10(g > tiny ? g : tiny); // up and down: the gain twice
            }
            ripple = std::fabs(db) > ripple ? std::fabs(db) : ripple;
        }
        double attenuation = std::numeric_limits<double>::infinity();
        for (std::uint32_t s = 0; s < stages_; ++s) {
            const double low = (static_cast<double>(1u << s) - edge) / static_cast<double>(2u << s);
            for (std::uint32_t p = 0; p < kReportPoints; ++p) {
                const double f = low + (0.5 - low) * static_cast<double>(p) / static_cast<double>(kReportPoints - 1);
                const double g = std::fabs(design_.template gain<Sample>(f));
                const double rejection = -20.0 * std::log10(g > tiny ? g : tiny);
                attenuation = rejection < attenuation ? rejection : attenuation;
            }
        }
        out.passbandRippleDb = ripple;
        out.stopbandAttenuationDb = attenuation;
        return out;
    }

    /// `in`: frames samples of `channel`; `out`: frames * factor() samples. A call outside the
    /// configuration - a channel past channels(), more frames than prepare() was given - fails the
    /// precondition and touches nothing: it would have run past the stage buffers (found by the DSP
    /// library's review, 2026-10-03; no caller reached it).
    void up(std::uint32_t channel, const Sample* in, std::uint32_t frames, Sample* out) noexcept {
        if (!inConfiguration(channel, frames)) {
            return;
        }
        if (stages_ == 0) {
            for (std::uint32_t f = 0; f < frames; ++f) {
                out[f] = in[f];
            }
            return;
        }
        if (stages_ == 1) {
            up_[0].process(channel, in, frames, out);
            return;
        }
        Sample* mid = mid_.data() + static_cast<std::size_t>(channel) * maxFrames_ * 2;
        up_[0].process(channel, in, frames, mid);
        if (stages_ == 2) {
            up_[1].process(channel, mid, 2 * frames, out);
            return;
        }
        Sample* mid4 = mid4_.data() + static_cast<std::size_t>(channel) * maxFrames_ * 4;
        up_[1].process(channel, mid, 2 * frames, mid4);
        up_[2].process(channel, mid4, 4 * frames, out);
    }

    /// `in`: frames * factor() samples at the inner rate (modified in place by the pad delay);
    /// `out`: frames samples. Outside the configuration it does nothing, as up() does.
    void down(std::uint32_t channel, Sample* in, std::uint32_t frames, Sample* out) noexcept {
        if (!inConfiguration(channel, frames)) {
            return;
        }
        if (stages_ == 0) {
            for (std::uint32_t f = 0; f < frames; ++f) {
                out[f] = in[f];
            }
            return;
        }
        if (pad_ > 0) {
            Sample* line = padLine_.data() + static_cast<std::size_t>(channel) * padSpan_;
            std::uint32_t w = padWrite_[channel];
            const std::uint32_t inner = frames * factor_;
            for (std::uint32_t i = 0; i < inner; ++i) {
                const std::uint32_t next = (w + 1 == padSpan_) ? 0 : w + 1;
                const Sample delayed = line[next];
                line[w] = in[i];
                in[i] = delayed;
                w = next;
            }
            padWrite_[channel] = w;
        }
        if (stages_ == 1) {
            down_[0].process(channel, in, frames, out);
            return;
        }
        Sample* mid = mid_.data() + static_cast<std::size_t>(channel) * maxFrames_ * 2;
        if (stages_ == 2) {
            down_[1].process(channel, in, 2 * frames, mid);
            down_[0].process(channel, mid, frames, out);
            return;
        }
        Sample* mid4 = mid4_.data() + static_cast<std::size_t>(channel) * maxFrames_ * 4;
        down_[2].process(channel, in, 4 * frames, mid4);
        down_[1].process(channel, mid4, 2 * frames, mid);
        down_[0].process(channel, mid, frames, out);
    }

private:
    /// Whether `channel` and `frames` are inside what prepare() sized for; a precondition failure when not.
    [[nodiscard]] bool inConfiguration(std::uint32_t channel, std::uint32_t frames) const noexcept {
        const bool inside = channel < channels_ && frames <= maxFrames_;
        KEEL_EXPECT(inside);
        return inside;
    }

    std::uint32_t channels_ = 0;
    std::uint32_t factor_ = 1;
    std::uint32_t maxFrames_ = 0;
    std::uint32_t stages_ = 0;
    std::uint32_t pad_ = 0;
    std::uint32_t padSpan_ = 1;
    std::uint32_t latency_ = 0;
    HalfBandDesign design_{};
    BasicHalfBandUpsampler<Sample> up_[kMaxStages];
    BasicHalfBandDownsampler<Sample> down_[kMaxStages];
    std::vector<Sample> mid_;   ///< stage 0's inner side: 2 * maxFrames per channel
    std::vector<Sample> mid4_;  ///< stage 1's inner side at 8x: 4 * maxFrames per channel, empty otherwise
    std::vector<Sample> padLine_;
    std::vector<std::uint32_t> padWrite_;
};

using Oversampler = BasicOversampler<float>;
using OversamplerDouble = BasicOversampler<double>;

} // namespace keel::dsp
