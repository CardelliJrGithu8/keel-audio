#include <keel/base/clock.hpp>
#include <keel/base/cpu.hpp>
#include <keel/base/thread.hpp>
#include <keel/testing/test.hpp>

#include <cstdio>
#include <cstring>

#if KEEL_ARCH_X64
#if KEEL_COMPILER_MSVC
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif

using namespace keel::base;

#if KEEL_ARCH_X64
namespace {
/// One register of one CPUID leaf, read here and not through keel::base: 0 eax, 1 ebx, 2 ecx, 3 edx.
unsigned cpuidRegister(unsigned leaf, int which) noexcept {
#if KEEL_COMPILER_MSVC
    int registers[4] = {0, 0, 0, 0};
    __cpuidex(registers, static_cast<int>(leaf), 0);
    return static_cast<unsigned>(registers[which]);
#else
    unsigned registers[4] = {0, 0, 0, 0};
    __get_cpuid_count(leaf, 0, &registers[0], &registers[1], &registers[2], &registers[3]);
    return registers[which];
#endif
}
} // namespace
#endif

KEEL_TEST(cpu_features_are_consistent) {
    const CpuFeatures& features = cpu();
    KEEL_CHECK(features.logicalCores >= 1u);
#if KEEL_ARCH_X64
    KEEL_CHECK(features.sse2); // every x86-64 CPU
    KEEL_CHECK(std::strlen(features.vendor) > 0);
    if (features.avx2) {
        KEEL_CHECK(features.avx);
    }
    if (features.fma) {
        KEEL_CHECK(features.avx);
    }
    if (features.avx512f) {
        KEEL_CHECK(features.avx2);
    }
    if (features.x86v3()) {
        KEEL_CHECK(features.x86v2());
    }
    std::printf("  %s: v2 %d, v3 %d (avx2 %d fma %d f16c %d popcnt %d bmi1 %d bmi2 %d lzcnt %d)\n", features.vendor, features.x86v2() ? 1 : 0,
                features.x86v3() ? 1 : 0, features.avx2 ? 1 : 0, features.fma ? 1 : 0, features.f16c ? 1 : 0, features.popcnt ? 1 : 0,
                features.bmi1 ? 1 : 0, features.bmi2 ? 1 : 0, features.lzcnt ? 1 : 0);
#else
    KEEL_CHECK(features.neon);
#endif
    const CpuFeatures again = detectCpu();
    KEEL_CHECK_EQ(again.avx2, features.avx2);
    KEEL_CHECK_EQ(again.logicalCores, features.logicalCores);
}

KEEL_TEST(cpu_the_sets_dispatch_asks_for_are_the_bits_the_processor_reports) {
    // Dispatch takes the avx2 target only with POPCNT, BMI1, BMI2 and LZCNT (2026-11-12). A wrong bit
    // here would not fail anything: it would move a machine to the baseline target, or to the avx2
    // target without what it needs, and every test would agree with itself. So the four are read again
    // from the processor, with the masks written out, and compared.
#if KEEL_ARCH_X64
    const CpuFeatures& features = cpu();
    KEEL_CHECK_EQ(features.popcnt, (cpuidRegister(1, 2) & 0x00800000u) != 0);
    const bool leaf7 = cpuidRegister(0, 0) >= 7;
    KEEL_CHECK_EQ(features.bmi1, leaf7 && (cpuidRegister(7, 1) & 0x00000008u) != 0);
    KEEL_CHECK_EQ(features.bmi2, leaf7 && (cpuidRegister(7, 1) & 0x00000100u) != 0);
    const bool extended = cpuidRegister(0x80000000u, 0) >= 0x80000001u;
    KEEL_CHECK_EQ(features.lzcnt, extended && (cpuidRegister(0x80000001u, 2) & 0x00000020u) != 0);
    // The level is all of them or it is not the level.
    CpuFeatures all;
    all.sse2 = all.sse3 = all.ssse3 = all.sse41 = all.sse42 = all.popcnt = true;
    all.avx = all.avx2 = all.fma = all.f16c = all.bmi1 = all.bmi2 = all.lzcnt = true;
    KEEL_CHECK(all.x86v2());
    KEEL_CHECK(all.x86v3());
    bool CpuFeatures::* const v3[] = {&CpuFeatures::avx,  &CpuFeatures::avx2, &CpuFeatures::fma,  &CpuFeatures::f16c,
                                      &CpuFeatures::bmi1, &CpuFeatures::bmi2, &CpuFeatures::lzcnt};
    for (bool CpuFeatures::* const member : v3) {
        CpuFeatures without = all;
        without.*member = false;
        KEEL_CHECK(!without.x86v3());
        KEEL_CHECK(without.x86v2());
    }
    CpuFeatures noPopcnt = all;
    noPopcnt.popcnt = false;
    KEEL_CHECK(!noPopcnt.x86v2());
    KEEL_CHECK(!noPopcnt.x86v3());
#endif
}

KEEL_TEST(monotonic_clock_advances) {
    const NonRealtime nrt;
    const uint64_t start = monotonicNanos();
    sleepMillis(nrt, 2);
    const uint64_t end = monotonicNanos();
    KEEL_CHECK(end > start);
    KEEL_CHECK(end - start >= 1000000ull); // at least 1 ms elapsed
    KEEL_CHECK(end - start < 5000000000ull); // and far less than 5 s
}

KEEL_TEST(cycle_counter_advances_and_calibrates) {
    const NonRealtime nrt;
    const uint64_t first = cycleCount();
    const uint64_t second = cycleCount();
    KEEL_CHECK(second >= first);
    const double nanosPerCycle = calibrateNanosPerCycle(nrt);
    KEEL_CHECK(nanosPerCycle > 0.0);
    KEEL_CHECK(nanosPerCycle < 1000.0); // counters tick at least at 1 MHz
}
