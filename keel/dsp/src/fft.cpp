#include <keel/dsp/fft.hpp>

#include <keel/base/assert.hpp>
#include <keel/dsp/detail/fft_kernels.hpp>

#include <cmath>
#include <cstring>
#include <numbers>

namespace keel::dsp {
namespace {

[[nodiscard]] bool isPowerOfTwo(std::uint32_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

[[nodiscard]] std::uint32_t log2Of(std::uint32_t value) noexcept {
    std::uint32_t bits = 0;
    while ((std::uint32_t{1} << bits) < value) {
        ++bits;
    }
    return bits;
}

/// Appends `count` twiddles of a stage of length `stageLength` (e^{-2 pi i k / stageLength} for
/// k < count) as [cos cos ...] followed by [sin -sin ...]: 2 * count floats each.
void appendTwiddles(std::vector<float>& table, std::uint32_t stageLength, std::uint32_t count) {
    const std::size_t cosOffset = table.size();
    const std::size_t sinOffset = cosOffset + 2 * static_cast<std::size_t>(count);
    table.resize(sinOffset + 2 * static_cast<std::size_t>(count));
    for (std::uint32_t k = 0; k < count; ++k) {
        const double angle = 2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(stageLength);
        const float c = static_cast<float>(std::cos(angle));
        const float s = static_cast<float>(std::sin(angle));
        table[cosOffset + 2 * k] = c;
        table[cosOffset + 2 * k + 1] = c;
        table[sinOffset + 2 * k] = s;
        table[sinOffset + 2 * k + 1] = -s;
    }
}

[[nodiscard]] float* floats(Complex* data) noexcept { return reinterpret_cast<float*>(data); }
[[nodiscard]] const float* floats(const Complex* data) noexcept { return reinterpret_cast<const float*>(data); }

} // namespace

Fft::Fft(const base::NonRealtime& nrt, std::uint32_t size) {
    static_cast<void>(nrt);
    KEEL_ASSERT(size >= 2 && isPowerOfTwo(size) && "Fft: size must be a power of two >= 2");
    if (size < 2 || !isPowerOfTwo(size)) {
        return;
    }
    size_ = size;
    const std::uint32_t bits = log2Of(size);
    for (std::uint32_t i = 0; i < size; ++i) {
        std::uint32_t reversed = 0;
        for (std::uint32_t bit = 0; bit < bits; ++bit) {
            reversed = (reversed << 1) | ((i >> bit) & 1u);
        }
        if (reversed > i) {
            swaps_.push_back(i);
            swaps_.push_back(reversed);
        }
    }
    // The first pass covers lengths 2 and 4; fused passes follow while two more stages fit, and
    // a lone radix-2 stage closes an odd stage count.
    std::uint32_t length = 8;
    while (2 * length <= size) {
        passes_.push_back(Pass{length, static_cast<std::uint32_t>(twiddles_.size()), true});
        appendTwiddles(twiddles_, length, length / 2);     // W1: the stage of length L
        appendTwiddles(twiddles_, 2 * length, length / 2); // W2: the first half of the stage of length 2L
        length *= 4;
    }
    if (length <= size) {
        passes_.push_back(Pass{size, static_cast<std::uint32_t>(twiddles_.size()), false});
        appendTwiddles(twiddles_, size, size / 2);
    }
}

void Fft::transform(Complex* data, bool inverse) const noexcept KEEL_RT {
    float* f = floats(data);
    for (std::size_t p = 0; p + 1 < swaps_.size(); p += 2) {
        const Complex swap = data[swaps_[p]];
        data[swaps_[p]] = data[swaps_[p + 1]];
        data[swaps_[p + 1]] = swap;
    }
    const float direction = inverse ? -1.0f : 1.0f;
    const detail::FftKernels& kernels = detail::fftKernels();
    if (size_ == 2) {
        const Complex a = data[0];
        const Complex b = data[1];
        data[0] = Complex{a.re + b.re, a.im + b.im};
        data[1] = Complex{a.re - b.re, a.im - b.im};
    } else {
        kernels.firstPass(f, size_, direction);
        for (const Pass& pass : passes_) {
            if (pass.fused) {
                kernels.fusedPass(f, size_, pass.length, twiddles_.data() + pass.twiddleOffset, direction);
            } else {
                kernels.radix2Pass(f, size_, twiddles_.data() + pass.twiddleOffset, direction);
            }
        }
    }
    if (inverse) {
        kernels.scale(f, size_, 1.0f / static_cast<float>(size_));
    }
}

void Fft::forward(std::span<const Complex> in, std::span<Complex> out) const noexcept KEEL_RT {
    KEEL_EXPECT(in.size() >= size_ && out.size() >= size_);
    if (!valid() || in.size() < size_ || out.size() < size_) {
        return;
    }
    if (out.data() != in.data()) {
        std::memcpy(out.data(), in.data(), sizeof(Complex) * size_);
    }
    transform(out.data(), false);
}

void Fft::inverse(std::span<const Complex> in, std::span<Complex> out) const noexcept KEEL_RT {
    KEEL_EXPECT(in.size() >= size_ && out.size() >= size_);
    if (!valid() || in.size() < size_ || out.size() < size_) {
        return;
    }
    if (out.data() != in.data()) {
        std::memcpy(out.data(), in.data(), sizeof(Complex) * size_);
    }
    transform(out.data(), true);
}

RealFft::RealFft(const base::NonRealtime& nrt, std::uint32_t size)
    : half_(nrt, size >= 4 && isPowerOfTwo(size) ? size / 2 : 0) {
    KEEL_ASSERT(size >= 4 && isPowerOfTwo(size) && "RealFft: size must be a power of two >= 4");
    if (size < 4 || !isPowerOfTwo(size)) {
        return;
    }
    size_ = size;
    scratch_.resize(size / 2);
    splitTwiddles_.resize(2 * (static_cast<std::size_t>(size / 2) + 1));
    for (std::uint32_t k = 0; k <= size / 2; ++k) {
        const double angle = 2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(size);
        splitTwiddles_[2 * k] = static_cast<float>(std::cos(angle));
        splitTwiddles_[2 * k + 1] = static_cast<float>(std::sin(angle));
    }
}

void RealFft::forward(std::span<const float> in, std::span<Complex> out) noexcept KEEL_RT {
    KEEL_EXPECT(in.size() >= size_ && out.size() >= bins());
    if (!valid() || in.size() < size_ || out.size() < bins()) {
        return;
    }
    // (even, odd) sample pairs are the interleaved half-size complex input as they lie.
    std::memcpy(static_cast<void*>(scratch_.data()), in.data(), sizeof(float) * size_);
    half_.forward(scratch_, scratch_);
    detail::fftKernels().realSplitForward(floats(scratch_.data()), floats(out.data()), size_, splitTwiddles_.data());
}

void RealFft::inverse(std::span<const Complex> in, std::span<float> out) noexcept KEEL_RT {
    KEEL_EXPECT(in.size() >= bins() && out.size() >= size_);
    if (!valid() || in.size() < bins() || out.size() < size_) {
        return;
    }
    detail::fftKernels().realSplitInverse(floats(in.data()), floats(scratch_.data()), size_, splitTwiddles_.data());
    half_.inverse(scratch_, scratch_);
    std::memcpy(out.data(), scratch_.data(), sizeof(float) * size_);
}

float magnitudeToDecibels(float magnitude) noexcept {
    if (!(magnitude > 0.0f)) {
        return -200.0f;
    }
    const float db = 20.0f * std::log10(magnitude);
    return db < -200.0f ? -200.0f : db;
}

} // namespace keel::dsp
