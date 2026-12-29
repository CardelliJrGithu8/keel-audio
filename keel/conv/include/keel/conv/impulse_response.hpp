#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/conv/scheme.hpp>

#include <cstdint>
#include <span>
#include <vector>

// An impulse response prepared for a Convolver (docs/CONVOLUTION.md §2): per (input, output)
// pair the head taps for the direct convolution and, per level and partition, the spectrum of
// the zero-padded partition in the duplicated layout the complex multiply-accumulate kernel
// wants (c = (re, re), d = (-im, im) per bin). Built off the audio thread; immutable afterwards,
// so one object may be read by any number of tasks at once. A product hands it to the audio
// thread through rt::Handoff and to the convolver per block.

namespace keel::conv {

class ImpulseResponse {
public:
    /// Allocates `inputs` x `outputs` channel pairs of `length` frames (zero) under `scheme`
    /// (`length` at most the scheme's maxLength). Non-realtime.
    [[nodiscard]] base::Status configure(const base::NonRealtime& nrt, const Scheme& scheme, std::uint32_t inputs,
                                         std::uint32_t outputs, std::uint32_t length, double sampleRate);
    /// Sets the taps of one channel pair (shorter than length() is zero-padded, longer is cut)
    /// and rebuilds its partition spectra. Non-realtime.
    [[nodiscard]] base::Status setChannel(const base::NonRealtime& nrt, std::uint32_t input, std::uint32_t output,
                                          std::span<const float> taps);

    [[nodiscard]] const Scheme& scheme() const noexcept { return scheme_; }
    [[nodiscard]] std::uint32_t inputs() const noexcept { return inputs_; }
    [[nodiscard]] std::uint32_t outputs() const noexcept { return outputs_; }
    [[nodiscard]] std::uint32_t length() const noexcept { return length_; }
    [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }
    [[nodiscard]] bool valid() const noexcept { return inputs_ != 0 && outputs_ != 0; }
    /// Partitions of level `level` that hold taps (the rest are zero and skipped).
    [[nodiscard]] std::uint32_t partitionsUsed(std::uint32_t level) const noexcept;

    /// The head taps of a pair, reversed (tap head - 1 first) for a forward dot product.
    [[nodiscard]] std::span<const float> headReversed(std::uint32_t input, std::uint32_t output) const noexcept;
    /// The (re, re) and (-im, im) arrays of a partition's spectrum: 2 * (size + 1) floats each.
    [[nodiscard]] const float* spectrumC(std::uint32_t level, std::uint32_t input, std::uint32_t output,
                                         std::uint32_t partition) const noexcept;
    [[nodiscard]] const float* spectrumD(std::uint32_t level, std::uint32_t input, std::uint32_t output,
                                         std::uint32_t partition) const noexcept;

private:
    [[nodiscard]] std::size_t pairIndex(std::uint32_t input, std::uint32_t output) const noexcept {
        return static_cast<std::size_t>(input) * outputs_ + output;
    }
    [[nodiscard]] std::size_t spectrumFloats(std::uint32_t level) const noexcept { return 2 * (static_cast<std::size_t>(scheme_.level(level).size) + 1); }

    Scheme scheme_{};
    std::uint32_t inputs_ = 0;
    std::uint32_t outputs_ = 0;
    std::uint32_t length_ = 0;
    double sampleRate_ = 48000.0;
    std::vector<float> heads_;                 ///< pairs x head, reversed taps
    std::vector<std::vector<float>> spectraC_; ///< per level: pairs x partitions x 2(size+1)
    std::vector<std::vector<float>> spectraD_;
    std::vector<std::uint32_t> used_;          ///< per level: partitions with taps
};

} // namespace keel::conv
