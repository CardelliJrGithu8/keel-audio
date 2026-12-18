#include <keel/base/cpu.hpp>
#include <keel/simd/dispatch.hpp>
#include <keel/simd/vec.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <cstdio>
#include <string_view>

using namespace keel;

KEEL_TEST(dispatch_reports_consistent_targets) {
    const simd::Target best = simd::bestSupportedTarget();
    KEEL_CHECK(simd::isTargetSupported(best));
    KEEL_CHECK(simd::isTargetCompiled(best));
    KEEL_CHECK(simd::isTargetSupported(simd::Target::Baseline));
#if KEEL_ARCH_X64
    KEEL_CHECK_EQ(simd::isTargetSupported(simd::Target::Avx2), base::cpu().x86v3());
    if (simd::isTargetSupported(simd::Target::Avx2) && simd::isTargetCompiled(simd::Target::Avx2)) {
        KEEL_CHECK(best == simd::Target::Avx2);
    }
#endif
    KEEL_CHECK(std::string_view{simd::targetName(best)}.size() > 0);
    KEEL_CHECK_EQ(std::string_view{simd::targetName(simd::Target::Avx2)}, std::string_view{"avx2"});
    std::printf("  best target on this machine: %s\n", simd::targetName(best));
}

KEEL_TEST(dispatch_takes_the_avx2_target_only_with_every_set_its_units_are_compiled_for) {
    // The avx2 units are compiled for AVX2, FMA, F16C, BMI1, BMI2, LZCNT and POPCNT, and the compiler
    // may use any of them anywhere in a kernel. Dispatch asked for two of the seven (found by reading,
    // 2026-11-12). The decision is put to machines this one is not: each set taken away in turn.
    base::CpuFeatures all;
    all.sse2 = all.sse3 = all.ssse3 = all.sse41 = all.sse42 = all.popcnt = true;
    all.avx = all.avx2 = all.fma = all.f16c = all.bmi1 = all.bmi2 = all.lzcnt = true;
    KEEL_CHECK(simd::isTargetUsable(simd::Target::Baseline, base::CpuFeatures{}));
#if KEEL_ARCH_X64
    KEEL_CHECK(simd::isTargetUsable(simd::Target::Avx2, all));
    bool base::CpuFeatures::* const needed[] = {&base::CpuFeatures::avx,   &base::CpuFeatures::avx2,  &base::CpuFeatures::fma,
                                                &base::CpuFeatures::f16c,  &base::CpuFeatures::bmi1,  &base::CpuFeatures::bmi2,
                                                &base::CpuFeatures::lzcnt, &base::CpuFeatures::popcnt, &base::CpuFeatures::sse42};
    for (bool base::CpuFeatures::* const member : needed) {
        base::CpuFeatures without = all;
        without.*member = false;
        KEEL_CHECK(!simd::isTargetUsable(simd::Target::Avx2, without));
        KEEL_CHECK(simd::isTargetUsable(simd::Target::Baseline, without));
    }
#else
    KEEL_CHECK(!simd::isTargetUsable(simd::Target::Avx2, all));
#endif
}

KEEL_TEST(dispatch_override_and_clear) {
    simd::overrideTarget(simd::Target::Baseline);
    KEEL_CHECK(simd::activeTarget() == simd::Target::Baseline);
    simd::overrideTarget(simd::Target::Avx2); // falls back to Baseline when unsupported or not compiled
    if (simd::isTargetSupported(simd::Target::Avx2) && simd::isTargetCompiled(simd::Target::Avx2)) {
        KEEL_CHECK(simd::activeTarget() == simd::Target::Avx2);
    } else {
        KEEL_CHECK(simd::activeTarget() == simd::Target::Baseline);
    }
    simd::clearTargetOverride();
    KEEL_CHECK(simd::activeTarget() == simd::bestSupportedTarget());
    simd::Target seen = simd::Target::Count;
    KEEL_CHECK_REALTIME_SAFE("activeTarget", [&]() noexcept { seen = simd::activeTarget(); });
    KEEL_CHECK(seen == simd::bestSupportedTarget());
}

KEEL_TEST(baseline_unit_sees_baseline_lane_count) {
    // This translation unit is a baseline unit: 4 lanes on SSE/NEON, 8 only when the whole build is v3.
#if defined(KEEL_SIMD_BASELINE_AVX2)
    KEEL_CHECK_EQ(simd::kNativeLanes, 8);
#else
    KEEL_CHECK_EQ(simd::kNativeLanes, 4);
#endif
    KEEL_CHECK_EQ(std::string_view{KEEL_SIMD_TARGET_STRING}, std::string_view{"baseline"});
}
