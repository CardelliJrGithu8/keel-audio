// AllpassRuns<N>::tick is inlined into the including file and compiled with that file's flags, which a
// product outside Keel chooses. Under clang this file is compiled with contraction ON (keel/dsp/module.cmake),
// and the cascade runs inside a function where FMA is allowed: the header's own KEEL_NO_CONTRACT must still
// give the bits of a general biquad cascade, whose digest over the DL-002 workload allpass_runs_test.cpp
// pins. The workload's own arithmetic is held to no contraction too, so that it is the cascade under test.

#include <keel/base/platform.hpp>
#include <keel/base/roles.hpp>
#include <keel/dsp/allpass_runs.hpp>
#include <keel/rt/denormals.hpp>
#include <keel/simd/dispatch.hpp>
#include <keel/testing/test.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

#if defined(__clang__) && (defined(__x86_64__) || defined(_M_X64))

using namespace keel;

namespace {

struct Random {
    std::uint64_t state;
    std::uint64_t next() noexcept {
        std::uint64_t z = (state += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }
    double unit() noexcept { return static_cast<double>(next() >> 11) * 0x1.0p-53; }
};

std::vector<dsp::AllpassSection> lineSections(std::uint64_t seed) {
    KEEL_NO_CONTRACT
    Random random{seed};
    std::vector<dsp::AllpassSection> sections;
    for (std::size_t k = 0; k < 75; ++k) {
        const double radius = 0.5 + (0.5 - 1e-5) * random.unit();
        const double angle = 3.141592653589793 * (0.001 + 0.998 * random.unit());
        sections.push_back(dsp::allpassSection(radius, angle));
    }
    return sections;
}

/// The DL-002 workload through AllpassRuns<3>, in a function where the compiler may fuse multiply-adds.
__attribute__((target("avx2,fma"))) std::uint64_t digestWhereFmaIsAllowed() {
    const base::NonRealtime nrt;
    std::vector<dsp::AllpassRuns<3>> runs(8);
    for (std::size_t line = 0; line < 8; ++line) {
        runs[line].configure(nrt, lineSections(1000 + line));
    }
    Random random{77};
    std::uint64_t hash = 0xcbf29ce484222325ull;
    for (std::size_t n = 0; n < 48000 * 10; ++n) {
        std::array<double, 24> io{};
        for (double& v : io) {
            KEEL_NO_CONTRACT
            v = 2.0 * random.unit() - 1.0;
        }
        for (std::size_t line = 0; line < 8; ++line) {
            runs[line].tick(io.data() + line * 3);
        }
        for (const double value : io) {
            std::uint64_t b = std::bit_cast<std::uint64_t>(value);
            for (int i = 0; i < 8; ++i) {
                hash ^= b & 0xffu;
                hash *= 0x100000001b3ull;
                b >>= 8;
            }
        }
    }
    return hash;
}

} // namespace

KEEL_TEST(dsp_allpass_runs_resist_the_including_file_s_contraction) {
    if (!simd::isTargetSupported(simd::Target::Avx2)) {
        KEEL_SKIP("needs a processor with AVX2 and FMA");
    }
    const rt::DenormalGuard denormals;
    KEEL_CHECK_EQ(digestWhereFmaIsAllowed(), 0x8083ab4d0a8399c4ull);
}

#endif
