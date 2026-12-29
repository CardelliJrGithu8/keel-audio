// Audio kernel benchmarks: each operation on 2 × 512 frames at 48 kHz, once per available target.

#include <keel/audio/buffer.hpp>
#include <keel/audio/detail/kernels.hpp>
#include <keel/audio/ops.hpp>
#include <keel/bench/bench.hpp>
#include <keel/rt/denormals.hpp>
#include <keel/simd/dispatch.hpp>

#include <vector>

using namespace keel;
using namespace keel::audio;
using keel::base::NonRealtime;

namespace {

constexpr uint32_t kFrames = 512;
constexpr double kSampleRate = 48000.0;

struct Fixture {
    rt::DenormalGuard denormals; // realtime threads run with flush-to-zero (RS-11); repeated scaling decays to zero
    NonRealtime nrt;
    Buffer<float> a;
    Buffer<float> b;
    std::vector<float> packed;
    Fixture() : a(nrt, 2, kFrames), b(nrt, 2, kFrames), packed(2 * kFrames, 0.0f) {
        fill(a.view(), 0.25f);
        fill(b.view(), 0.5f);
    }
};

struct Override {
    explicit Override(simd::Target target) noexcept { simd::overrideTarget(target); }
    ~Override() noexcept { simd::clearTargetOverride(); }
};

bool available(simd::Target target) noexcept {
    return simd::isTargetCompiled(target) && simd::isTargetSupported(target);
}

} // namespace

#define KEEL_AUDIO_BENCH(name, target, body)                                                                 \
    KEEL_BENCH(name) {                                                                                       \
        if (!available(target)) {                                                                            \
            return;                                                                                          \
        }                                                                                                    \
        Override override(target);                                                                           \
        Fixture f;                                                                                           \
        state.setFrames(kFrames).setSampleRate(kSampleRate);                                                 \
        const detail::Kernels& k = detail::kernels();                                                        \
        static_cast<void>(k);                                                                                \
        state.measure([&]() noexcept { body; });                                                             \
    }

KEEL_AUDIO_BENCH(audio_fill_2x512_baseline, simd::Target::Baseline, fill(f.a.view(), 0.5f))
KEEL_AUDIO_BENCH(audio_fill_2x512_avx2, simd::Target::Avx2, fill(f.a.view(), 0.5f))
KEEL_AUDIO_BENCH(audio_copy_2x512_baseline, simd::Target::Baseline, copy(f.b.view(), f.a.constView()))
KEEL_AUDIO_BENCH(audio_add_scaled_2x512_baseline, simd::Target::Baseline, add(f.b.view(), f.a.constView(), 0.5f))
KEEL_AUDIO_BENCH(audio_add_scaled_2x512_avx2, simd::Target::Avx2, add(f.b.view(), f.a.constView(), 0.5f))
KEEL_AUDIO_BENCH(audio_scale_2x512_baseline, simd::Target::Baseline, scale(f.a.view(), 0.999f))
KEEL_AUDIO_BENCH(audio_scale_2x512_avx2, simd::Target::Avx2, scale(f.a.view(), 0.999f))
KEEL_AUDIO_BENCH(audio_ramp_2x512_baseline, simd::Target::Baseline, applyRamp(f.a.view(), 1.0f, 0.999f))
KEEL_AUDIO_BENCH(audio_ramp_2x512_avx2, simd::Target::Avx2, applyRamp(f.a.view(), 1.0f, 0.999f))
KEEL_AUDIO_BENCH(audio_peak_2x512_baseline, simd::Target::Baseline, bench::doNotOptimize(peak(f.a.constView())))
KEEL_AUDIO_BENCH(audio_peak_2x512_avx2, simd::Target::Avx2, bench::doNotOptimize(peak(f.a.constView())))
KEEL_AUDIO_BENCH(audio_rms_2x512_baseline, simd::Target::Baseline, bench::doNotOptimize(rms(f.a.constView())))
KEEL_AUDIO_BENCH(audio_rms_2x512_avx2, simd::Target::Avx2, bench::doNotOptimize(rms(f.a.constView())))
KEEL_AUDIO_BENCH(audio_is_finite_2x512_baseline, simd::Target::Baseline, bench::doNotOptimize(isFinite(f.a.constView())))
KEEL_AUDIO_BENCH(audio_is_finite_2x512_avx2, simd::Target::Avx2, bench::doNotOptimize(isFinite(f.a.constView())))
KEEL_AUDIO_BENCH(audio_interleave_2x512_baseline, simd::Target::Baseline,
                 interleave(f.a.constView(), Interleaved<float>(f.packed.data(), 2, kFrames)))
KEEL_AUDIO_BENCH(audio_interleave_2x512_avx2, simd::Target::Avx2,
                 interleave(f.a.constView(), Interleaved<float>(f.packed.data(), 2, kFrames)))
KEEL_AUDIO_BENCH(audio_deinterleave_2x512_baseline, simd::Target::Baseline,
                 deinterleave(Interleaved<const float>(f.packed.data(), 2, kFrames), f.b.view()))
KEEL_AUDIO_BENCH(audio_deinterleave_2x512_avx2, simd::Target::Avx2,
                 deinterleave(Interleaved<const float>(f.packed.data(), 2, kFrames), f.b.view()))
