#include <keel/spectral/detail/spectrum_fft.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

namespace keel::spectral::detail {

void SpectrumFft::prepare(const base::NonRealtime& nrt, int size) {
    size_ = size;
    fft_.emplace(nrt, static_cast<std::uint32_t>(size));
    time_.assign(static_cast<std::size_t>(size), 0.0f);
    bins_.assign(static_cast<std::size_t>(size / 2 + 1), dsp::Complex{});
}

void SpectrumFft::forward(const float* samples, float* spectrum) noexcept KEEL_RT {
    const auto n = static_cast<std::size_t>(size_);
    for (std::size_t i = 0; i < n; ++i) {
        time_[i] = samples[i];
    }
    fft_->forward(std::span<const float>(time_), std::span<dsp::Complex>(bins_));
    for (std::size_t b = 0; b < bins_.size(); ++b) {
        spectrum[2 * b] = bins_[b].re;
        spectrum[2 * b + 1] = bins_[b].im;
    }
}

void SpectrumFft::inverse(const float* spectrum, float* samples) noexcept KEEL_RT {
    for (std::size_t b = 0; b < bins_.size(); ++b) {
        bins_[b] = dsp::Complex{spectrum[2 * b], spectrum[2 * b + 1]};
    }
    fft_->inverse(std::span<const dsp::Complex>(bins_), std::span<float>(time_));
    const auto n = static_cast<std::size_t>(size_);
    for (std::size_t i = 0; i < n; ++i) {
        samples[i] = time_[i];
    }
}

} // namespace keel::spectral::detail
