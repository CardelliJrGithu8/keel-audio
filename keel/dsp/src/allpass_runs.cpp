#include <keel/dsp/allpass_runs.hpp>

#include <keel/base/assert.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace keel::dsp {

// The per-target kernels (kernels/allpass_kernels.cpp, compiled once per target by keel_add_simd_kernels).
namespace detail {
namespace baseline {
void allpassTick(const AllpassSection* sections, std::size_t count, double* s1, double* s2,
                 double* lanes) noexcept KEEL_RT;
}
#if KEEL_ARCH_X64 && !defined(KEEL_SIMD_BASELINE_AVX2)
namespace avx2 {
void allpassTick(const AllpassSection* sections, std::size_t count, double* s1, double* s2,
                 double* lanes) noexcept KEEL_RT;
}
#endif
} // namespace detail

AllpassSection allpassSection(double radius, double angle) noexcept {
    return {-2.0 * radius * std::cos(angle), radius * radius};
}

void AllpassLanes::configure(const base::NonRealtime& nrt, std::span<const AllpassSection> sections) {
    configure(nrt, sections, simd::activeTarget());
}

void AllpassLanes::configure(const base::NonRealtime& nrt, std::span<const AllpassSection> sections, simd::Target target) {
    static_cast<void>(nrt);
    sections_.assign(sections.begin(), sections.end());
    stride_ = (sections_.size() * kMaxRuns + 7) / 8 * 8;
    state_.assign(2 * stride_ + 8, 0.0);
    kernel_ = &detail::baseline::allpassTick;
    target_ = simd::Target::Baseline;
#if KEEL_ARCH_X64 && !defined(KEEL_SIMD_BASELINE_AVX2)
    if (target == simd::Target::Avx2 && simd::isTargetSupported(simd::Target::Avx2)) {
        kernel_ = &detail::avx2::allpassTick;
        target_ = simd::Target::Avx2;
    }
#else
    static_cast<void>(target);
#endif
}

void AllpassLanes::reset() noexcept KEEL_RT {
    for (double& s : state_) {
        s = 0.0;
    }
}

AllpassLanes::AllpassLanes(const AllpassLanes& other)
    : sections_(other.sections_), state_(other.state_.size(), 0.0), stride_(other.stride_), kernel_(other.kernel_),
      target_(other.target_) {
    if (!state_.empty()) {
        const double* from = other.alignedState();
        std::copy(from, from + 2 * stride_, alignedState());
    }
}

AllpassLanes& AllpassLanes::operator=(const AllpassLanes& other) {
    if (this != &other) {
        AllpassLanes copy(other);
        *this = std::move(copy);
    }
    return *this;
}

double* AllpassLanes::alignedState() noexcept {
    const auto address = reinterpret_cast<std::uintptr_t>(state_.data());
    return state_.data() + ((64 - address % 64) % 64) / sizeof(double);
}

const double* AllpassLanes::alignedState() const noexcept {
    const auto address = reinterpret_cast<std::uintptr_t>(state_.data());
    return state_.data() + ((64 - address % 64) % 64) / sizeof(double);
}

void AllpassLanes::tick(double* io, std::size_t runs) noexcept KEEL_RT {
    KEEL_EXPECT(runs >= 1 && runs <= kMaxRuns);
    if (sections_.empty()) {
        return;
    }
    alignas(32) double lanes[kMaxRuns] = {0.0, 0.0, 0.0, 0.0};
    for (std::size_t r = 0; r < runs; ++r) {
        lanes[r] = io[r];
    }
    double* s1 = alignedState();
    kernel_(sections_.data(), sections_.size(), s1, s1 + stride_, lanes);
    for (std::size_t r = 0; r < runs; ++r) {
        io[r] = lanes[r];
    }
}

} // namespace keel::dsp
