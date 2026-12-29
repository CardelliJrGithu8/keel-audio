// Allpass runs (docs/DSP_DESIGN.md §10), promoted from the DSP library's DL-002 and DL-003 on the
// conditions UnReal Reverb set for taking them from keel/dsp:
// - every non-NaN output carries the bits of a general TDF-II biquad cascade built as {a2, a1, 1, a1, a2},
//   in the scalar edition and in the lanes on every target, with no contraction (four legs);
// - the AVX2 and the baseline lanes give each other's bits;
// - tick() and reset() neither allocate nor lock.
// Also: the identity check rejects the two faults it exists to catch, an empty cascade passes its inputs
// through, and a copied or a moved AllpassLanes keeps its bits.

#include <keel/base/roles.hpp>
#include <keel/dsp/allpass_runs.hpp>
#include <keel/rt/denormals.hpp>
#include <keel/simd/dispatch.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <utility>
#include <vector>

using namespace keel;
using dsp::AllpassLanes;
using dsp::AllpassSection;

namespace {

// The DSP library's DL-002 workload, value for value, so that the reference digest pinned below is the
// one its lab pinned (0x8083ab4d0a8399c4): eight cascades of 75 sections, three runs of each.
constexpr std::size_t kLines = 8;
constexpr std::size_t kSections = 75;
constexpr std::size_t kRunsPerLine = 3;
constexpr std::size_t kRunsTotal = kLines * kRunsPerLine;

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

/// A cascade's sections: radius in [0.5, 1 - 1e-5], UnReal Reverb's clamp, and angle in (0, pi), seeded.
std::vector<AllpassSection> lineSections(std::uint64_t seed, std::size_t count = kSections) {
    Random random{seed};
    std::vector<AllpassSection> sections;
    for (std::size_t k = 0; k < count; ++k) {
        const double radius = 0.5 + (0.5 - 1e-5) * random.unit();
        const double angle = 3.141592653589793 * (0.001 + 0.998 * random.unit());
        sections.push_back(dsp::allpassSection(radius, angle));
    }
    return sections;
}

std::vector<std::vector<AllpassSection>> workload() {
    std::vector<std::vector<AllpassSection>> lines;
    for (std::size_t line = 0; line < kLines; ++line) {
        lines.push_back(lineSections(1000 + line));
    }
    return lines;
}

/// The reference: a general TDF-II section, five coefficients and two states, as a biquad cascade is
/// usually written.
struct GeneralSection {
    double b0, b1, b2, a1, a2, s1, s2;
    double tick(double x) noexcept {
        const double y = b0 * x + s1;
        s1 = b1 * x - a1 * y + s2;
        s2 = b2 * x - a2 * y;
        return y;
    }
};

/// Every run its own copy of its cascade as general sections, one run after another.
struct Reference {
    std::vector<std::vector<GeneralSection>> runs; // [line * 3 + run]
    explicit Reference(std::span<const std::vector<AllpassSection>> lines) {
        for (const auto& line : lines) {
            for (std::size_t r = 0; r < kRunsPerLine; ++r) {
                std::vector<GeneralSection> cascade;
                for (const AllpassSection& s : line) {
                    cascade.push_back({s.a2, s.a1, 1.0, s.a1, s.a2, 0.0, 0.0});
                }
                runs.push_back(std::move(cascade));
            }
        }
    }
    void tick(double* io) noexcept {
        for (std::size_t i = 0; i < runs.size(); ++i) {
            double x = io[i];
            for (GeneralSection& section : runs[i]) {
                x = section.tick(x);
            }
            io[i] = x;
        }
    }
};

std::uint64_t bits(double v) noexcept { return std::bit_cast<std::uint64_t>(v); }

/// FNV-1a over the bytes of every value, in order (the lab's digest).
std::uint64_t digest(std::span<const double> values, std::uint64_t hash) noexcept {
    for (const double value : values) {
        std::uint64_t b = bits(value);
        for (int i = 0; i < 8; ++i) {
            hash ^= b & 0xffu;
            hash *= 0x100000001b3ull;
            b >>= 8;
        }
    }
    return hash;
}

bool avx2Runs() {
    return simd::isTargetCompiled(simd::Target::Avx2) && simd::isTargetSupported(simd::Target::Avx2);
}

} // namespace

KEEL_TEST(dsp_allpass_runs_give_a_general_biquad_cascade_s_bits) {
    const rt::DenormalGuard denormals;
    const base::NonRealtime nrt;
    const auto lines = workload();
    Reference reference(lines);
    std::vector<dsp::AllpassRuns<3>> runs(kLines);
    std::vector<AllpassLanes> baseline(kLines);
    std::vector<AllpassLanes> avx2(kLines);
    for (std::size_t line = 0; line < kLines; ++line) {
        runs[line].configure(nrt, lines[line]);
        baseline[line].configure(nrt, lines[line], simd::Target::Baseline);
        avx2[line].configure(nrt, lines[line], simd::Target::Avx2);
    }
    const bool wide = avx2Runs();
    KEEL_CHECK(baseline[0].target() == simd::Target::Baseline);
    KEEL_CHECK(avx2[0].target() == (wide ? simd::Target::Avx2 : simd::Target::Baseline));
    Random random{77};
    constexpr std::size_t kSamples = 48000 * 10;
    std::array<std::size_t, 3> mismatches{};
    std::size_t lanesApart = 0; // the AVX2 lanes against the baseline lanes directly
    std::uint64_t hash = 0xcbf29ce484222325ull;
    for (std::size_t n = 0; n < kSamples; ++n) {
        std::array<double, kRunsTotal> in{};
        for (double& v : in) {
            v = 2.0 * random.unit() - 1.0;
        }
        std::array<double, kRunsTotal> r0 = in, r1 = in, r2 = in, r3 = in;
        reference.tick(r0.data());
        for (std::size_t line = 0; line < kLines; ++line) {
            runs[line].tick(r1.data() + line * 3);
            baseline[line].tick(r2.data() + line * 3, 3);
            if (wide) {
                avx2[line].tick(r3.data() + line * 3, 3);
            }
        }
        for (std::size_t i = 0; i < kRunsTotal; ++i) {
            mismatches[0] += bits(r1[i]) != bits(r0[i]) ? 1u : 0u;
            mismatches[1] += bits(r2[i]) != bits(r0[i]) ? 1u : 0u;
            mismatches[2] += wide && bits(r3[i]) != bits(r0[i]) ? 1u : 0u;
            lanesApart += wide && bits(r3[i]) != bits(r2[i]) ? 1u : 0u;
        }
        hash = digest(r0, hash);
    }
    std::printf("    allpass runs over %zu samples x %zu runs: %zu, %zu and %zu outputs apart from the general cascade "
                "(scalar, baseline lanes, AVX2 lanes%s), the two lane editions %zu apart; reference digest %016llx\n",
                kSamples, kRunsTotal, mismatches[0], mismatches[1], mismatches[2], wide ? "" : ", not run here", lanesApart,
                static_cast<unsigned long long>(hash));
    for (const std::size_t count : mismatches) {
        KEEL_CHECK_EQ(count, std::size_t{0});
    }
    KEEL_CHECK_EQ(lanesApart, std::size_t{0});
    // The DSP library's lab pinned the same reference digest over the same workload (DL-002), on MSVC and
    // clang-cl, Guarded and Release; every leg here must reproduce it.
    KEEL_CHECK_EQ(hash, 0x8083ab4d0a8399c4ull);
}

KEEL_TEST(dsp_allpass_runs_hold_for_every_run_count_and_an_empty_cascade) {
    // One to four runs through the lanes, and one, two and four scalar runs, each against the general
    // cascade; the unused lanes carry zeros and never reach a run. An empty cascade passes through.
    const rt::DenormalGuard denormals;
    const base::NonRealtime nrt;
    const std::vector<AllpassSection> line = lineSections(4242, 42);
    std::size_t apart = 0;
    for (std::size_t count = 1; count <= AllpassLanes::kMaxRuns; ++count) {
        for (const simd::Target target : {simd::Target::Baseline, simd::Target::Avx2}) {
            AllpassLanes lanes;
            lanes.configure(nrt, line, target);
            std::vector<std::vector<GeneralSection>> reference(count);
            for (auto& cascade : reference) {
                for (const AllpassSection& s : line) {
                    cascade.push_back({s.a2, s.a1, 1.0, s.a1, s.a2, 0.0, 0.0});
                }
            }
            Random random{900 + count};
            for (std::size_t n = 0; n < 4800; ++n) {
                std::array<double, AllpassLanes::kMaxRuns> io{};
                for (std::size_t r = 0; r < count; ++r) {
                    io[r] = 2.0 * random.unit() - 1.0;
                }
                std::array<double, AllpassLanes::kMaxRuns> want = io;
                lanes.tick(io.data(), count);
                for (std::size_t r = 0; r < count; ++r) {
                    for (GeneralSection& section : reference[r]) {
                        want[r] = section.tick(want[r]);
                    }
                    apart += bits(io[r]) != bits(want[r]) ? 1u : 0u;
                }
            }
        }
    }
    const auto scalar = [&](auto runs) {
        constexpr std::size_t kN = decltype(runs)::kRuns;
        runs.configure(nrt, line);
        std::vector<std::vector<GeneralSection>> reference(kN);
        for (auto& cascade : reference) {
            for (const AllpassSection& s : line) {
                cascade.push_back({s.a2, s.a1, 1.0, s.a1, s.a2, 0.0, 0.0});
            }
        }
        Random random{700 + kN};
        std::size_t off = 0;
        for (std::size_t n = 0; n < 4800; ++n) {
            std::array<double, kN> io{};
            for (double& v : io) {
                v = 2.0 * random.unit() - 1.0;
            }
            std::array<double, kN> want = io;
            runs.tick(io.data());
            for (std::size_t r = 0; r < kN; ++r) {
                for (GeneralSection& section : reference[r]) {
                    want[r] = section.tick(want[r]);
                }
                off += bits(io[r]) != bits(want[r]) ? 1u : 0u;
            }
        }
        return off;
    };
    apart += scalar(dsp::AllpassRuns<1>{});
    apart += scalar(dsp::AllpassRuns<2>{});
    apart += scalar(dsp::AllpassRuns<4>{});
    KEEL_CHECK_EQ(apart, std::size_t{0});

    AllpassLanes empty;
    empty.configure(nrt, std::span<const AllpassSection>{});
    dsp::AllpassRuns<3> emptyRuns;
    emptyRuns.configure(nrt, std::span<const AllpassSection>{});
    std::array<double, 4> io{0.25, -0.5, 0.75, -1.0};
    empty.tick(io.data(), 4);
    emptyRuns.tick(io.data());
    KEEL_CHECK(io[0] == 0.25 && io[1] == -0.5 && io[2] == 0.75 && io[3] == -1.0);
    KEEL_CHECK_EQ(empty.size(), std::size_t{0});
}

KEEL_TEST(dsp_allpass_identity_check_rejects_its_faults) {
    // The comparison above is not vacuous. Two faults it exists to catch, each in the arithmetic or the
    // bookkeeping of a schedule that is right in exact arithmetic, give outputs apart from the reference:
    // s1 factored as a1 (x - y) + s2, and two runs' outputs exchanged.
    const rt::DenormalGuard denormals;
    const base::NonRealtime nrt;
    const auto lines = workload();
    Reference reference(lines);
    std::vector<std::vector<double>> s1(kRunsTotal, std::vector<double>(kSections, 0.0));
    std::vector<std::vector<double>> s2(kRunsTotal, std::vector<double>(kSections, 0.0));
    std::vector<AllpassLanes> lanes(kLines);
    for (std::size_t line = 0; line < kLines; ++line) {
        lanes[line].configure(nrt, lines[line]);
    }
    Random random{78};
    std::size_t factored = 0;
    std::size_t swapped = 0;
    for (std::size_t n = 0; n < 4800; ++n) {
        std::array<double, kRunsTotal> in{};
        for (double& v : in) {
            v = 2.0 * random.unit() - 1.0;
        }
        std::array<double, kRunsTotal> r0 = in, f = in, s = in;
        reference.tick(r0.data());
        for (std::size_t i = 0; i < kRunsTotal; ++i) {
            const std::vector<AllpassSection>& c = lines[i / kRunsPerLine];
            double x = f[i];
            for (std::size_t k = 0; k < c.size(); ++k) {
                const double y = c[k].a2 * x + s1[i][k];
                s1[i][k] = c[k].a1 * (x - y) + s2[i][k];
                s2[i][k] = x - c[k].a2 * y;
                x = y;
            }
            f[i] = x;
        }
        for (std::size_t line = 0; line < kLines; ++line) {
            lanes[line].tick(s.data() + line * 3, 3);
            std::swap(s[line * 3], s[line * 3 + 1]);
        }
        for (std::size_t i = 0; i < kRunsTotal; ++i) {
            factored += bits(f[i]) != bits(r0[i]) ? 1u : 0u;
            swapped += bits(s[i]) != bits(r0[i]) ? 1u : 0u;
        }
    }
    std::printf("    faults the identity check sees: factored s1 %zu outputs apart, two runs exchanged %zu\n", factored, swapped);
    KEEL_CHECK(factored > 0);
    KEEL_CHECK(swapped > 0);
}

KEEL_TEST(dsp_allpass_reset_returns_a_cascade_to_silence) {
    // After reset() a cascade answers as a freshly configured one does, bit for bit: every state
    // cleared, the sections kept.
    const rt::DenormalGuard denormals;
    const base::NonRealtime nrt;
    const std::vector<AllpassSection> line = lineSections(808);
    dsp::AllpassRuns<3> runs;
    dsp::AllpassRuns<3> freshRuns;
    AllpassLanes lanes;
    AllpassLanes freshLanes;
    runs.configure(nrt, line);
    freshRuns.configure(nrt, line);
    lanes.configure(nrt, line);
    freshLanes.configure(nrt, line);
    Random random{809};
    for (int n = 0; n < 500; ++n) {
        std::array<double, 4> io{2.0 * random.unit() - 1.0, 2.0 * random.unit() - 1.0, 2.0 * random.unit() - 1.0, 0.0};
        runs.tick(io.data());
        lanes.tick(io.data(), 3);
    }
    runs.reset();
    lanes.reset();
    std::size_t apart = 0;
    for (int n = 0; n < 500; ++n) {
        std::array<double, 4> in{2.0 * random.unit() - 1.0, 2.0 * random.unit() - 1.0, 2.0 * random.unit() - 1.0, 0.0};
        std::array<double, 4> a = in, b = in, c = in, d = in;
        runs.tick(a.data());
        freshRuns.tick(b.data());
        lanes.tick(c.data(), 3);
        freshLanes.tick(d.data(), 3);
        for (std::size_t r = 0; r < 3; ++r) {
            apart += (bits(a[r]) != bits(b[r]) ? 1u : 0u) + (bits(c[r]) != bits(d[r]) ? 1u : 0u);
        }
    }
    KEEL_CHECK_EQ(apart, std::size_t{0});
    KEEL_CHECK_EQ(runs.size(), line.size());
}

KEEL_TEST(dsp_allpass_footprint_counts_what_the_buffers_hold) {
    // footprintBytes() is what a product counts toward its memory (UnReal Reverb's Network asked for it):
    // every buffer by its capacity. The layouts are written out here, so a change to either one has to
    // be made here too, knowingly, rather than drifting under a product that counted them by hand.
    const base::NonRealtime nrt;
    const std::vector<AllpassSection> line = lineSections(5, 75);
    AllpassLanes lanes;
    dsp::AllpassRuns<3> runs;
    KEEL_CHECK_EQ(lanes.footprintBytes(), std::size_t{0});
    KEEL_CHECK_EQ(runs.footprintBytes(), std::size_t{0});
    lanes.configure(nrt, line);
    runs.configure(nrt, line);
    // The lanes: the sections, then s1 and s2, four lanes a section, each a whole number of cache lines,
    // and a cache line of slack to find the 64-byte boundary in. The scalar runs: the sections, then s1
    // and s2, three runs a section.
    const std::size_t stride = (75 * 4 + 7) / 8 * 8;
    const std::size_t lanesLayout = 75 * sizeof(AllpassSection) + (2 * stride + 8) * sizeof(double);
    const std::size_t runsLayout = 75 * sizeof(AllpassSection) + 2 * 75 * 3 * sizeof(double);
    std::printf("    75 sections: the lanes hold %zu bytes (their layout %zu), three scalar runs %zu (%zu)\n",
                lanes.footprintBytes(), lanesLayout, runs.footprintBytes(), runsLayout);
    // Configured from empty, a buffer holds exactly what it was asked for in the standard library Keel
    // builds with (MSVC's, under clang-cl too), as does a copy's.
    KEEL_CHECK_EQ(lanes.footprintBytes(), lanesLayout);
    KEEL_CHECK_EQ(runs.footprintBytes(), runsLayout);
    const AllpassLanes copy = lanes;
    KEEL_CHECK_EQ(copy.footprintBytes(), lanesLayout);
    const AllpassLanes moved = std::move(lanes);
    KEEL_CHECK_EQ(moved.footprintBytes(), lanesLayout);
}

KEEL_TEST(dsp_allpass_ticks_neither_allocate_nor_lock) {
    const rt::DenormalGuard denormals;
    const base::NonRealtime nrt;
    const std::vector<AllpassSection> line = lineSections(31);
    dsp::AllpassRuns<3> runs;
    runs.configure(nrt, line);
    AllpassLanes lanes;
    lanes.configure(nrt, line);
    std::array<double, 4> io{0.1, -0.2, 0.3, 0.0};
    KEEL_CHECK_REALTIME_SAFE("AllpassRuns and AllpassLanes tick and reset", [&]() noexcept {
        for (int n = 0; n < 256; ++n) {
            runs.tick(io.data());
            lanes.tick(io.data(), 3);
        }
        runs.reset();
        lanes.reset();
    });
}

KEEL_TEST(dsp_allpass_lanes_keep_their_bits_when_copied_or_moved) {
    // The state's 64-byte boundary is found from the buffer on every tick, so a copy, whose buffer lies
    // wherever the heap put it, and a moved object both carry on with the original's bits.
    const rt::DenormalGuard denormals;
    const base::NonRealtime nrt;
    AllpassLanes original;
    original.configure(nrt, lineSections(55));
    Random random{56};
    std::array<double, 4> io{};
    for (int n = 0; n < 100; ++n) {
        for (double& v : io) {
            v = 2.0 * random.unit() - 1.0;
        }
        original.tick(io.data(), 4);
    }
    // Sixteen copies and an assignment: the heap places each buffer 16-byte aligned, at one of four offsets
    // from a 64-byte boundary, so all of them landing at the original's offset, which would hide a copy
    // that kept the original's layout, is a chance of about one in four billion.
    std::vector<AllpassLanes> copies;
    copies.reserve(16);
    for (int i = 0; i < 16; ++i) {
        copies.push_back(original);
    }
    AllpassLanes assigned;
    assigned = original;
    AllpassLanes source = original;
    AllpassLanes moved = std::move(source);
    std::size_t copiedApart = 0;
    std::size_t movedApart = 0;
    for (int n = 0; n < 1000; ++n) {
        std::array<double, 4> in{};
        for (double& v : in) {
            v = 2.0 * random.unit() - 1.0;
        }
        std::array<double, 4> a = in;
        original.tick(a.data(), 4);
        for (AllpassLanes& copy : copies) {
            std::array<double, 4> b = in;
            copy.tick(b.data(), 4);
            for (std::size_t r = 0; r < 4; ++r) {
                copiedApart += bits(b[r]) != bits(a[r]) ? 1u : 0u;
            }
        }
        std::array<double, 4> c = in, d = in;
        assigned.tick(c.data(), 4);
        moved.tick(d.data(), 4);
        for (std::size_t r = 0; r < 4; ++r) {
            copiedApart += bits(c[r]) != bits(a[r]) ? 1u : 0u;
            movedApart += bits(d[r]) != bits(a[r]) ? 1u : 0u;
        }
    }
    std::printf("    a copy and an assigned copy %zu outputs apart from the original, a moved object %zu\n", copiedApart,
                movedApart);
    KEEL_CHECK_EQ(copiedApart, std::size_t{0});
    KEEL_CHECK_EQ(movedApart, std::size_t{0});
}
