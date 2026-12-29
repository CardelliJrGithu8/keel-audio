#pragma once

#include <keel/render/audio_file.hpp>

#include <cstdint>
#include <string>

// Golden comparison with tolerance policies (docs/ARCHITECTURE.md §4 `render`, ADR-0016).

namespace keel::render {

struct Tolerance {
    enum class Kind : std::uint8_t {
        Exact,    ///< bit-identical
        Absolute, ///< |a - b| <= value
        Relative, ///< |a - b| <= value * max(|a|, |b|, floor)
    };
    Kind kind = Kind::Exact;
    double value = 0.0;
    double floor = 1.0e-6; ///< Relative: magnitudes below this compare as absolute `value * floor`

    [[nodiscard]] static constexpr Tolerance exact() noexcept { return Tolerance{}; }
    [[nodiscard]] static constexpr Tolerance absolute(double value) noexcept { return Tolerance{Kind::Absolute, value, 1.0e-6}; }
    [[nodiscard]] static constexpr Tolerance relative(double value, double floor = 1.0e-6) noexcept {
        return Tolerance{Kind::Relative, value, floor};
    }
};

struct Comparison {
    bool equal = false;
    bool sameShape = false;        ///< channel counts and lengths agree
    std::uint32_t channel = 0;     ///< of the first difference
    std::int64_t frame = -1;       ///< of the first difference, -1 when none
    double maxAbsError = 0.0;
    double rmsError = 0.0;
    std::int64_t differing = 0;    ///< samples outside the tolerance
    /// Samples of `actual` that are not finite. A WAV golden cannot record one: the writer stores 0 for a
    /// NaN or an infinity, whatever the coding (docs/AUDIO_FILES.md §8), so a render holding one could
    /// never match a golden written from it. Two renders compared in memory still count a NaN facing a NaN
    /// as the same sample, because that answers a different question - whether the output changed.
    std::int64_t nonFinite = 0;
    std::uint32_t nonFiniteChannel = 0; ///< of the first sample that is not finite
    std::int64_t nonFiniteFrame = -1;   ///< of the first sample that is not finite, -1 when none

    [[nodiscard]] std::string describe() const;
};

[[nodiscard]] Comparison compare(const AudioFile& actual, const AudioFile& expected, const Tolerance& tolerance) noexcept;

/// Compares `actual` with the WAV at `goldenPath`. With `update` true (or when the file does not
/// exist) `actual` is written there instead and the comparison reports equal. False with a
/// message on I/O failure, and on a render that holds a sample which is not a number, which no WAV
/// golden can record: that is a defect in the render, and writing the golden anyway would leave a file
/// nothing can ever match.
[[nodiscard]] bool compareWithGolden(const AudioFile& actual, const std::string& goldenPath, const Tolerance& tolerance,
                                     bool update, Comparison& out, std::string& error);

} // namespace keel::render
