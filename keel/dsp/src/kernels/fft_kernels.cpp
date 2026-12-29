// FFT kernels, compiled once per instruction-set target (keel_add_simd_kernels). Everything below
// lives in keel::dsp::detail::<target>; the dispatcher in ../fft_kernels.cpp selects a table.
//
// The transform is decimation in time over bit-reversed data. Two radix-2 stages are fused into
// one pass so that the data crosses memory half as often, and every pass vectorises over the
// butterflies of a block: the four quarters of a block are contiguous runs of `length` floats,
// as are the twiddle tables. Complex numbers stay interleaved (re, im); a complex multiply by a
// twiddle w = c + i d is a * (c, c) + swapPairs(a) * (-d, d), which is why the tables store each
// twiddle duplicated and the imaginary parts with the (-d, d) sign pattern.

#include <keel/dsp/detail/fft_kernels.hpp>
#include <keel/simd/vec.hpp>

#include <cstdint>

namespace keel::dsp::detail::KEEL_SIMD_TARGET_NAME {

using V = simd::Vec<float, simd::kNativeLanes>;
constexpr std::uint32_t kLanes = static_cast<std::uint32_t>(V::kLanes);

/// a * w for interleaved lanes; `wd` already carries the direction.
KEEL_SIMD_INLINE V mulComplex(V a, V wc, V wd) noexcept { return simd::fma(simd::swapPairs(a), wd, a * wc); }

/// The lane pattern (direction, -direction, ...): swapPairs(a) * pattern rotates a by -i (forward)
/// or +i (inverse).
KEEL_SIMD_INLINE V rotationPattern(float direction) noexcept {
    float pattern[V::kLanes];
    for (int i = 0; i < V::kLanes; ++i) {
        pattern[i] = (i & 1) != 0 ? -direction : direction;
    }
    return V::load(pattern);
}

/// Lengths 2 and 4: within every group of four complex values a b c d, the length-2 stage forms
/// a +- b and c +- d, the length-4 stage combines those with twiddles 1 and -i.
void firstPass(float* data, std::uint32_t n, float direction) noexcept KEEL_RT {
    for (std::uint32_t i = 0; i < 2 * n; i += 8) {
        float* p = data + i;
        const float ar = p[0];
        const float ai = p[1];
        const float br = p[2];
        const float bi = p[3];
        const float cr = p[4];
        const float ci = p[5];
        const float dr = p[6];
        const float di = p[7];
        const float a1r = ar + br;
        const float a1i = ai + bi;
        const float b1r = ar - br;
        const float b1i = ai - bi;
        const float c1r = cr + dr;
        const float c1i = ci + di;
        const float d1r = cr - dr;
        const float d1i = ci - di;
        const float tr = direction * d1i; // d1 rotated by -i (forward) or +i (inverse)
        const float ti = -direction * d1r;
        p[0] = a1r + c1r;
        p[1] = a1i + c1i;
        p[4] = a1r - c1r;
        p[5] = a1i - c1i;
        p[2] = b1r + tr;
        p[3] = b1i + ti;
        p[6] = b1r - tr;
        p[7] = b1i - ti;
    }
}

/// Stages of length L and 2L over blocks of 2L complex values. Within a block the quarters
/// a b c d are contiguous runs of L floats (L / 2 complex values each). Stage L pairs (a, b) and
/// (c, d) with w1 = e^{-2 pi i k / L}; stage 2L pairs (a', c') with w2 = e^{-2 pi i k / 2L} and
/// (b', d') with -i w2.
KEEL_SIMD_ATTR void fusedPass(float* data, std::uint32_t n, std::uint32_t length, const float* twiddles,
                              float direction) noexcept KEEL_RT {
    const V dir = V::broadcast(direction);
    const V rot = rotationPattern(direction);
    const float* w1c = twiddles;
    const float* w1d = twiddles + length;
    const float* w2c = twiddles + 2 * length;
    const float* w2d = twiddles + 3 * length;
    const std::uint32_t block = 4 * length; // floats per 2L complex values
    for (std::uint32_t start = 0; start < 2 * n; start += block) {
        float* a = data + start;
        float* b = a + length;
        float* c = a + 2 * length;
        float* d = a + 3 * length;
        for (std::uint32_t k = 0; k < length; k += kLanes) {
            const V vw1c = V::load(w1c + k);
            const V vw1d = V::load(w1d + k) * dir;
            const V vw2c = V::load(w2c + k);
            const V vw2d = V::load(w2d + k) * dir;
            const V va = V::load(a + k);
            const V vb = V::load(b + k);
            const V vc = V::load(c + k);
            const V vd = V::load(d + k);
            const V t1 = mulComplex(vb, vw1c, vw1d);
            const V t2 = mulComplex(vd, vw1c, vw1d);
            const V a1 = va + t1;
            const V b1 = va - t1;
            const V c1 = vc + t2;
            const V d1 = vc - t2;
            const V t3 = mulComplex(c1, vw2c, vw2d);
            const V t4 = simd::swapPairs(mulComplex(d1, vw2c, vw2d)) * rot;
            (a1 + t3).store(a + k);
            (a1 - t3).store(c + k);
            (b1 + t4).store(b + k);
            (b1 - t4).store(d + k);
        }
    }
    simd::finishKernel();
}

KEEL_SIMD_ATTR void radix2Pass(float* data, std::uint32_t n, const float* twiddles, float direction) noexcept KEEL_RT {
    const V dir = V::broadcast(direction);
    float* a = data;
    float* b = data + n; // the second half: n / 2 complex values = n floats in
    const float* wc = twiddles;
    const float* wd = twiddles + n;
    for (std::uint32_t k = 0; k < n; k += kLanes) {
        const V va = V::load(a + k);
        const V t = mulComplex(V::load(b + k), V::load(wc + k), V::load(wd + k) * dir);
        (va - t).store(b + k);
        (va + t).store(a + k);
    }
    simd::finishKernel();
}

KEEL_SIMD_ATTR void scale(float* data, std::uint32_t n, float value) noexcept KEEL_RT {
    const V g = V::broadcast(value);
    const std::uint32_t floats = 2 * n;
    std::uint32_t i = 0;
    for (; i + kLanes <= floats; i += kLanes) {
        (V::load(data + i) * g).store(data + i);
    }
    for (; i < floats; ++i) {
        data[i] *= value;
    }
    simd::finishKernel();
}

/// X[k] = E[k] + w^k O[k] with E = (Z[k] + conj Z[h - k]) / 2, O = -i (Z[k] - conj Z[h - k]) / 2,
/// h = n / 2, indices modulo h, w = e^{-2 pi i / n}.
void realSplitForward(const float* in, float* out, std::uint32_t n, const float* twiddles) noexcept KEEL_RT {
    const std::uint32_t h = n / 2;
    for (std::uint32_t k = 0; k <= h; ++k) {
        const std::uint32_t kk = k == h ? 0 : k;
        const std::uint32_t km = k == 0 ? 0 : h - k;
        const float zr = in[2 * kk];
        const float zi = in[2 * kk + 1];
        const float mr = in[2 * km];
        const float mi = -in[2 * km + 1];
        const float er = 0.5f * (zr + mr);
        const float ei = 0.5f * (zi + mi);
        const float dr = zr - mr;
        const float di = zi - mi;
        const float orr = 0.5f * di; // -i D / 2
        const float oi = -0.5f * dr;
        const float c = twiddles[2 * k];
        const float s = twiddles[2 * k + 1];
        out[2 * k] = er + c * orr + s * oi; // (c - i s)(orr + i oi)
        out[2 * k + 1] = ei + c * oi - s * orr;
    }
}

/// Z[k] = E[k] + i O[k] with E = (X[k] + conj X[h - k]) / 2, O = conj(w^k) (X[k] - conj X[h - k]) / 2.
void realSplitInverse(const float* in, float* out, std::uint32_t n, const float* twiddles) noexcept KEEL_RT {
    const std::uint32_t h = n / 2;
    for (std::uint32_t k = 0; k < h; ++k) {
        const std::uint32_t km = h - k;
        const float xr = in[2 * k];
        const float xi = in[2 * k + 1];
        const float mr = in[2 * km];
        const float mi = -in[2 * km + 1];
        const float er = 0.5f * (xr + mr);
        const float ei = 0.5f * (xi + mi);
        const float dr = 0.5f * (xr - mr);
        const float di = 0.5f * (xi - mi);
        const float c = twiddles[2 * k];
        const float s = twiddles[2 * k + 1];
        const float orr = c * dr - s * di; // (c + i s)(dr + i di)
        const float oi = c * di + s * dr;
        out[2 * k] = er - oi;
        out[2 * k + 1] = ei + orr;
    }
}

/// acc += a * b with b in the duplicated layout (bc = (re, re), bd = (-im, im) per bin): the
/// same interleaved complex multiply as the butterflies, over whole vectors plus a scalar tail.
KEEL_SIMD_ATTR void mulAccumulateDup(float* acc, const float* a, const float* bc, const float* bd, std::uint32_t floats) noexcept KEEL_RT {
    std::uint32_t i = 0;
    for (; i + kLanes <= floats; i += kLanes) {
        const V va = V::load(a + i);
        const V product = simd::fma(simd::swapPairs(va), V::load(bd + i), va * V::load(bc + i));
        (V::load(acc + i) + product).store(acc + i);
    }
    for (; i + 1 < floats; i += 2) {
        const float ar = a[i];
        const float ai = a[i + 1];
        acc[i] += ar * bc[i] + ai * bd[i];         // ar*re - ai*im  (bd[i] == -im)
        acc[i + 1] += ai * bc[i + 1] + ar * bd[i + 1]; // ai*re + ar*im
    }
    simd::finishKernel();
}

const FftKernels kTable{
    &firstPass, &fusedPass, &radix2Pass, &scale, &realSplitForward, &realSplitInverse, &mulAccumulateDup, KEEL_SIMD_TARGET_STRING,
};

const FftKernels& table() noexcept KEEL_RT { return kTable; }

} // namespace keel::dsp::detail::KEEL_SIMD_TARGET_NAME
