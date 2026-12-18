#include <keel/base/cpu.hpp>

#include <keel/base/thread.hpp>

#include <cstring>

#if KEEL_ARCH_X64
#if KEEL_COMPILER_MSVC
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif

namespace keel::base {

namespace {

#if KEEL_ARCH_X64

struct CpuidResult {
    uint32_t eax = 0;
    uint32_t ebx = 0;
    uint32_t ecx = 0;
    uint32_t edx = 0;
};

CpuidResult cpuid(uint32_t leaf, uint32_t subleaf) noexcept {
    CpuidResult result;
#if KEEL_COMPILER_MSVC
    int registers[4] = {0, 0, 0, 0};
    __cpuidex(registers, static_cast<int>(leaf), static_cast<int>(subleaf));
    result.eax = static_cast<uint32_t>(registers[0]);
    result.ebx = static_cast<uint32_t>(registers[1]);
    result.ecx = static_cast<uint32_t>(registers[2]);
    result.edx = static_cast<uint32_t>(registers[3]);
#else
    unsigned int a = 0;
    unsigned int b = 0;
    unsigned int c = 0;
    unsigned int d = 0;
    __get_cpuid_count(leaf, subleaf, &a, &b, &c, &d);
    result.eax = a;
    result.ebx = b;
    result.ecx = c;
    result.edx = d;
#endif
    return result;
}

uint64_t xgetbv0() noexcept {
#if KEEL_COMPILER_MSVC
    return _xgetbv(0);
#else
    uint32_t eax = 0;
    uint32_t edx = 0;
    __asm__ volatile("xgetbv" : "=a"(eax), "=d"(edx) : "c"(0));
    return (static_cast<uint64_t>(edx) << 32) | eax;
#endif
}

constexpr bool bit(uint32_t value, unsigned index) noexcept { return ((value >> index) & 1u) != 0; }

#endif // KEEL_ARCH_X64

const CpuFeatures gCpu = detectCpu();

} // namespace

CpuFeatures detectCpu() noexcept {
    CpuFeatures features;
    features.logicalCores = hardwareThreadCount();
#if KEEL_ARCH_X64
    const CpuidResult leaf0 = cpuid(0, 0);
    std::memcpy(features.vendor + 0, &leaf0.ebx, 4);
    std::memcpy(features.vendor + 4, &leaf0.edx, 4);
    std::memcpy(features.vendor + 8, &leaf0.ecx, 4);
    features.vendor[12] = '\0';
    const uint32_t maxLeaf = leaf0.eax;

    if (maxLeaf >= 1) {
        const CpuidResult leaf1 = cpuid(1, 0);
        features.sse2 = bit(leaf1.edx, 26);
        features.sse3 = bit(leaf1.ecx, 0);
        features.ssse3 = bit(leaf1.ecx, 9);
        features.sse41 = bit(leaf1.ecx, 19);
        features.sse42 = bit(leaf1.ecx, 20);
        features.popcnt = bit(leaf1.ecx, 23);
        const bool osxsave = bit(leaf1.ecx, 27);
        const bool avxFlag = bit(leaf1.ecx, 28);
        const bool fmaFlag = bit(leaf1.ecx, 12);
        const bool f16cFlag = bit(leaf1.ecx, 29);

        bool ymmEnabled = false;
        bool zmmEnabled = false;
        if (osxsave) {
            const uint64_t xcr0 = xgetbv0();
            ymmEnabled = (xcr0 & 0x6) == 0x6;     // XMM and YMM state
            zmmEnabled = ymmEnabled && (xcr0 & 0xE0) == 0xE0; // opmask, ZMM_Hi256, Hi16_ZMM
        }
        features.avx = avxFlag && ymmEnabled;
        features.fma = fmaFlag && features.avx;
        features.f16c = f16cFlag && features.avx;

        if (maxLeaf >= 7) {
            const CpuidResult leaf7 = cpuid(7, 0);
            features.avx2 = features.avx && bit(leaf7.ebx, 5);
            features.bmi1 = bit(leaf7.ebx, 3);
            features.bmi2 = bit(leaf7.ebx, 8);
            features.avx512f = zmmEnabled && bit(leaf7.ebx, 16);
            features.avx512dq = features.avx512f && bit(leaf7.ebx, 17);
            features.avx512bw = features.avx512f && bit(leaf7.ebx, 30);
            features.avx512vl = features.avx512f && bit(leaf7.ebx, 31);
        }
    }
    if (cpuid(0x80000000u, 0).eax >= 0x80000001u) {
        features.lzcnt = bit(cpuid(0x80000001u, 0).ecx, 5);
    }
#else
    features.neon = true;
    std::memcpy(features.vendor, "arm64", 6);
#endif
    return features;
}

const CpuFeatures& cpu() noexcept KEEL_RT { return gCpu; }

} // namespace keel::base
