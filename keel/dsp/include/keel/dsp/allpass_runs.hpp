#pragma once

#include <keel/base/platform.hpp>
#include <keel/base/roles.hpp>
#include <keel/simd/dispatch.hpp>

#include <cstddef>
#include <span>
#include <vector>

// One cascade of second-order allpass sections, run on several independent inputs at once, each
// section's coefficients stored once (docs/DSP_DESIGN.md §10). Promoted on 2026-10-02 from
// the DSP library's experiment (docs/dsplib-research.md DL-002 and DL-003 on work/dsp-library), which ran
// it inside UnReal Reverb's engine with that engine's output unchanged bit for bit.
//
// A section is H(z) = (a2 + a1 z^-1 + z^-2) / (1 + a1 z^-1 + a2 z^-2): poles r e^(+-i theta), with
// a1 = -2 r cos theta and a2 = r^2, and a numerator that is the denominator reversed, so |H| = 1. Every
// run evaluates it in transposed direct form II with the reversed numerator written out:
//     y = a2 x + s1        s1 = (a1 x - a1 y) + s2        s2 = x - a2 y
// which is, operation for operation, the general TDF-II section {b0, b1, b2, a1, a2} = {a2, a1, 1, a1, a2}:
// b2 x is x itself, and every other operation is the same in the same order. A cascade built so gives the
// same bits through these classes as through a general biquad cascade, while it stores two coefficients
// a section instead of five, once for every run, and advances the runs together section by section. A
// section's time is a dependency chain waiting on itself; independent runs in flight together overlap it.
//
// AllpassRuns<N> is the scalar edition. AllpassLanes holds up to four runs as the lanes of a vector,
// compiled per instruction-set target (two SSE4.1 vectors on the baseline, one AVX2 vector), with the same
// arithmetic in each lane and so the same bits.
//
// "The same bits" covers every output that is not a NaN, in IEEE mode or with flush-to-zero and
// denormals-are-zero together, which is what rt::DenormalGuard sets on every Keel audio thread. With
// flush-to-zero alone, x and 1 * x differ for a subnormal x, so a general section's b2 * x and this one's x
// can part there. A NaN output is a NaN in every edition, but where two NaNs meet, which payload and sign
// survive can differ between the lanes and a scalar section (seen on clang-cl).
//
// Threads: configure() allocates and takes the token (Control); reset() and tick() are realtime.

namespace keel::dsp {

/// One allpass section's denominator, 1 + a1 z^-1 + a2 z^-2; its numerator is the same reversed.
struct AllpassSection {
    double a1 = 0.0;
    double a2 = 0.0;
};

/// The section with its poles at radius * e^(+-i angle): a1 = -2 r cos(angle) and a2 = r^2, the formula
/// UnReal Reverb designs with, so the same poles give that engine's coefficient bits. The digest
/// allpass_runs_test.cpp pins holds it there: another cosine moves every coefficient.
[[nodiscard]] AllpassSection allpassSection(double radius, double angle) noexcept;

/// `N` runs of one allpass cascade, scalar. The state of section k, run r, is (s1, s2)[k * N + r].
template <std::size_t N>
class AllpassRuns {
public:
    static_assert(N >= 1, "AllpassRuns needs at least one run");
    static constexpr std::size_t kRuns = N;

    /// Takes the sections in cascade order and clears the state. Allocates.
    void configure(const base::NonRealtime& nrt, std::span<const AllpassSection> sections) {
        static_cast<void>(nrt);
        sections_.assign(sections.begin(), sections.end());
        s1_.assign(sections_.size() * N, 0.0);
        s2_.assign(sections_.size() * N, 0.0);
    }

    /// Silences every run; the sections are kept.
    void reset() noexcept KEEL_RT {
        for (double& s : s1_) {
            s = 0.0;
        }
        for (double& s : s2_) {
            s = 0.0;
        }
    }

    [[nodiscard]] std::size_t size() const noexcept { return sections_.size(); }

    /// The bytes this object holds on the heap, by its buffers' capacities: what a product counts toward
    /// its memory footprint (UnReal Reverb asked for it, 2026-10-02). The allocator's own bookkeeping is
    /// not counted, nor sizeof(*this), which is whatever holds the object's.
    [[nodiscard]] std::size_t footprintBytes() const noexcept {
        return sections_.capacity() * sizeof(AllpassSection) + (s1_.capacity() + s2_.capacity()) * sizeof(double);
    }

    /// One sample through every run, the runs interleaved section by section: io[r] in, io[r] out. An
    /// empty cascade passes its inputs through at no cost.
    KEEL_FORCE_INLINE void tick(double* io) noexcept KEEL_RT {
        KEEL_NO_CONTRACT
        const std::size_t count = sections_.size();
        if (count == 0) {
            return;
        }
        double v[N];
        for (std::size_t r = 0; r < N; ++r) {
            v[r] = io[r];
        }
        const AllpassSection* section = sections_.data();
        double* s1 = s1_.data();
        double* s2 = s2_.data();
        for (std::size_t k = 0; k < count; ++k, s1 += N, s2 += N) {
            const double a1 = section[k].a1;
            const double a2 = section[k].a2;
            for (std::size_t r = 0; r < N; ++r) {
                const double x = v[r];
                const double y = a2 * x + s1[r];
                s1[r] = (a1 * x - a1 * y) + s2[r];
                s2[r] = x - a2 * y;
                v[r] = y;
            }
        }
        for (std::size_t r = 0; r < N; ++r) {
            io[r] = v[r];
        }
    }

private:
    std::vector<AllpassSection> sections_;
    std::vector<double> s1_;
    std::vector<double> s2_;
};

/// Up to four runs of one allpass cascade as the lanes of a vector, the state of section k, lane l, at
/// (s1, s2)[k * 4 + l]. Lanes no run uses carry zeros.
class AllpassLanes {
public:
    static constexpr std::size_t kMaxRuns = 4;

    /// The signature of the per-target kernels (src/kernels/allpass_kernels.cpp).
    using Kernel = void (*)(const AllpassSection* sections, std::size_t count, double* s1, double* s2,
                            double* lanes) noexcept KEEL_RT;

    AllpassLanes() = default;
    /// A copy lays the state out again from its own buffer's 64-byte boundary, which need not lie where
    /// the original's does, and so carries on with the original's bits. Allocates.
    AllpassLanes(const AllpassLanes& other);
    AllpassLanes& operator=(const AllpassLanes& other);
    /// A move takes the buffer itself, and its boundary with it.
    AllpassLanes(AllpassLanes&& other) noexcept = default;
    AllpassLanes& operator=(AllpassLanes&& other) noexcept = default;
    ~AllpassLanes() = default;

    /// Takes the sections in cascade order, clears the state and picks the kernel for the active target.
    /// Allocates.
    void configure(const base::NonRealtime& nrt, std::span<const AllpassSection> sections);
    /// The same for `target`; one this build did not compile, or this machine cannot run, falls back to
    /// the baseline. For tests and tools.
    void configure(const base::NonRealtime& nrt, std::span<const AllpassSection> sections, simd::Target target);
    /// Silences every lane; the sections are kept.
    void reset() noexcept KEEL_RT;

    [[nodiscard]] std::size_t size() const noexcept { return sections_.size(); }
    /// The bytes this object holds on the heap, by its buffers' capacities: the sections, and the lanes'
    /// state with its cache line of slack. The allocator's own bookkeeping is not counted, nor
    /// sizeof(*this), which is whatever holds the object's (UnReal Reverb asked for it, 2026-10-02).
    [[nodiscard]] std::size_t footprintBytes() const noexcept {
        return sections_.capacity() * sizeof(AllpassSection) + state_.capacity() * sizeof(double);
    }
    /// The target whose kernel configure() picked.
    [[nodiscard]] simd::Target target() const noexcept { return target_; }

    /// One sample through `runs` (1 to 4) runs: io[r] in, io[r] out. The kernel was chosen by configure(),
    /// so a tick costs one indirect call; an empty cascade passes its inputs through at no cost.
    void tick(double* io, std::size_t runs) noexcept KEEL_RT;

private:
    /// The state's first double at a 64-byte boundary inside `state_`: s1 there and s2 a whole number of
    /// cache lines after it, so no 32-byte lane load or store splits a cache line wherever the heap put the
    /// buffer. Found from the buffer on every tick; where it lies depends on the buffer's address, which is
    /// why a copy must lay the state out again (the copy constructor) and a move need not.
    [[nodiscard]] double* alignedState() noexcept;
    [[nodiscard]] const double* alignedState() const noexcept;

    std::vector<AllpassSection> sections_;
    std::vector<double> state_; ///< s1 then s2, four lanes a section each, and a cache line of slack
    std::size_t stride_ = 0;    ///< doubles from s1's start to s2's, a multiple of 8
    Kernel kernel_ = nullptr;
    simd::Target target_ = simd::Target::Baseline;
};

} // namespace keel::dsp
