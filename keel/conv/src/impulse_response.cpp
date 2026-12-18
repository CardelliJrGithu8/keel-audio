#include <keel/conv/impulse_response.hpp>

#include <keel/dsp/fft.hpp>

#include <algorithm>

namespace keel::conv {

base::Status ImpulseResponse::configure(const base::NonRealtime& nrt, const Scheme& scheme, std::uint32_t inputs,
                                        std::uint32_t outputs, std::uint32_t length, double sampleRate) {
    static_cast<void>(nrt);
    const base::Status valid = scheme.validate();
    if (!valid.ok()) {
        return valid;
    }
    if (inputs == 0 || outputs == 0 || inputs > 64 || outputs > 64) {
        return base::baseError(base::BaseError::InvalidArgument, "ImpulseResponse: channels 1..64");
    }
    if (length == 0 || length > scheme.maxLength()) {
        return base::baseError(base::BaseError::InvalidArgument, "ImpulseResponse: length must be 1..scheme.maxLength()");
    }
    scheme_ = scheme;
    inputs_ = inputs;
    outputs_ = outputs;
    length_ = length;
    sampleRate_ = sampleRate;
    const std::size_t pairs = static_cast<std::size_t>(inputs) * outputs;
    heads_.assign(pairs * scheme.head(), 0.0f);
    spectraC_.assign(scheme.levelCount(), std::vector<float>());
    spectraD_.assign(scheme.levelCount(), std::vector<float>());
    used_.assign(scheme.levelCount(), 0);
    for (std::uint32_t k = 0; k < scheme.levelCount(); ++k) {
        const Level& level = scheme.level(k);
        const std::size_t floats = pairs * level.partitions * spectrumFloats(k);
        spectraC_[k].assign(floats, 0.0f);
        spectraD_[k].assign(floats, 0.0f);
        // Partitions that can hold taps of a response of `length` frames.
        if (length > level.offset) {
            used_[k] = std::min(level.partitions, (length - level.offset + level.size - 1) / level.size);
        }
    }
    return {};
}

base::Status ImpulseResponse::setChannel(const base::NonRealtime& nrt, std::uint32_t input, std::uint32_t output,
                                         std::span<const float> taps) {
    if (!valid() || input >= inputs_ || output >= outputs_) {
        return base::baseError(base::BaseError::InvalidArgument, "ImpulseResponse: channel pair out of range");
    }
    const std::size_t pair = pairIndex(input, output);
    const std::uint32_t head = scheme_.head();
    const auto tap = [&](std::size_t index) noexcept -> float { return index < taps.size() && index < length_ ? taps[index] : 0.0f; };
    float* reversed = heads_.data() + pair * head;
    for (std::uint32_t m = 0; m < head; ++m) {
        reversed[m] = tap(head - 1 - m);
    }
    for (std::uint32_t k = 0; k < scheme_.levelCount(); ++k) {
        const Level& level = scheme_.level(k);
        dsp::RealFft fft(nrt, 2 * level.size);
        std::vector<float> time(2 * level.size, 0.0f);
        std::vector<dsp::Complex> bins(fft.bins());
        const std::size_t floats = spectrumFloats(k);
        for (std::uint32_t p = 0; p < level.partitions; ++p) {
            const std::size_t start = static_cast<std::size_t>(level.offset) + static_cast<std::size_t>(p) * level.size;
            for (std::uint32_t i = 0; i < level.size; ++i) {
                time[i] = tap(start + i);
            }
            fft.forward(time, bins);
            float* c = spectraC_[k].data() + (pair * level.partitions + p) * floats;
            float* d = spectraD_[k].data() + (pair * level.partitions + p) * floats;
            for (std::size_t b = 0; b < bins.size(); ++b) {
                c[2 * b] = bins[b].re;
                c[2 * b + 1] = bins[b].re;
                d[2 * b] = -bins[b].im;
                d[2 * b + 1] = bins[b].im;
            }
        }
    }
    return {};
}

std::uint32_t ImpulseResponse::partitionsUsed(std::uint32_t level) const noexcept {
    return level < used_.size() ? used_[level] : 0;
}

std::span<const float> ImpulseResponse::headReversed(std::uint32_t input, std::uint32_t output) const noexcept {
    if (!valid() || input >= inputs_ || output >= outputs_) {
        return {};
    }
    return std::span<const float>(heads_.data() + pairIndex(input, output) * scheme_.head(), scheme_.head());
}

const float* ImpulseResponse::spectrumC(std::uint32_t level, std::uint32_t input, std::uint32_t output,
                                        std::uint32_t partition) const noexcept {
    const std::size_t index = (pairIndex(input, output) * scheme_.level(level).partitions + partition) * spectrumFloats(level);
    return spectraC_[level].data() + index;
}

const float* ImpulseResponse::spectrumD(std::uint32_t level, std::uint32_t input, std::uint32_t output,
                                        std::uint32_t partition) const noexcept {
    const std::size_t index = (pairIndex(input, output) * scheme_.level(level).partitions + partition) * spectrumFloats(level);
    return spectraD_[level].data() + index;
}

} // namespace keel::conv
