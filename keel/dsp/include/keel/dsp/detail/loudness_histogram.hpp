#pragma once

#include <keel/base/assert.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

// Bounded-memory gating for dsp::LoudnessMeter (docs/LOUDNESS_METERING.md section 4). Not user API.

namespace keel::dsp::detail {

/// The constant of ITU-R BS.1770-5 equation (2), in LU.
inline constexpr double kLoudnessOffsetLu = -0.691;

/// Loudness in LUFS of a K-weighted, channel-weighted mean square. Zero reads negative infinity and
/// NaN reads NaN; only a positive argument reaches log10, which therefore never reports an error.
[[nodiscard]] inline double loudnessOf(double energy) noexcept {
    if (energy > 0.0) {
        return kLoudnessOffsetLu + 10.0 * std::log10(energy);
    }
    return energy == 0.0 ? -std::numeric_limits<double>::infinity()
                         : std::numeric_limits<double>::quiet_NaN();
}

/// A distribution of window energies (gating blocks or short-term values) in 10000 bins of 0.01 LU
/// from -70 LUFS; the last bin also holds everything above +30 LUFS. Every bin keeps the exact sum
/// of its energies and their count, and every group of 100 bins keeps the same totals, so a gate or
/// a rank touches at most 300 entries. Memory is fixed at about 162 KB whatever the programme length.
///
/// A gate at threshold T counts every bin above the bin that holds T, and that bin as a whole when
/// the mean of its energies passes the gate. The mean decides exactly when the bin holds a single
/// level; otherwise only blocks within 0.01 LU of T can land on the wrong side.
/// Threads: one owner; every member is realtime-safe (no allocation, bounded loops).
class LoudnessHistogram {
public:
    static constexpr std::uint32_t kBins = 10000;
    static constexpr std::uint32_t kGroupBins = 100;
    static constexpr std::uint32_t kGroups = kBins / kGroupBins;
    static constexpr double kFloorLufs = -70.0;
    static constexpr double kBinsPerLu = 100.0;

    /// The energies above a gate: bins from `first` to the top, their energy sum and count.
    struct Gate {
        std::uint32_t first = kBins;
        std::uint64_t count = 0;
        double energy = 0.0;
    };

    // Plain loops rather than std::array::fill: under the fuzz preset's coverage instrumentation the
    // library's fill reaches memset, which Clang cannot infer nonblocking, and the meter's KEEL_RT
    // resetIntegration() calls this.
    void clear() noexcept {
        for (std::uint32_t bin = 0; bin < kBins; ++bin) {
            energy_[bin] = 0.0;
            count_[bin] = 0;
        }
        for (std::uint32_t group = 0; group < kGroups; ++group) {
            groupEnergy_[group] = 0.0;
            groupCount_[group] = 0;
        }
        totalEnergy_ = 0.0;
        total_ = 0;
    }

    /// The bin of an energy: -1 below the floor (or NaN), clamped to the last bin above the top.
    [[nodiscard]] static std::int64_t binOf(double energy) noexcept {
        const double position = std::floor((loudnessOf(energy) - kFloorLufs) * kBinsPerLu);
        if (!(position >= 0.0)) {
            return -1;
        }
        return position < static_cast<double>(kBins) ? static_cast<std::int64_t>(position)
                                                     : static_cast<std::int64_t>(kBins - 1);
    }

    /// Adds one window energy. Precondition: finite and positive (callers gate at -70 LUFS first;
    /// rounding that puts such an energy just below the floor files it in bin 0).
    void add(double energy) noexcept {
        KEEL_ASSERT(energy > 0.0 && energy <= std::numeric_limits<double>::max());
        const std::int64_t bin = binOf(energy);
        const auto index = static_cast<std::uint32_t>(bin < 0 ? 0 : bin);
        energy_[index] += energy;
        ++count_[index];
        groupEnergy_[index / kGroupBins] += energy;
        ++groupCount_[index / kGroupBins];
        totalEnergy_ += energy;
        ++total_;
    }

    [[nodiscard]] std::uint64_t count() const noexcept { return total_; }
    [[nodiscard]] double totalEnergy() const noexcept { return totalEnergy_; }
    [[nodiscard]] double meanEnergy() const noexcept {
        return total_ != 0 ? totalEnergy_ / static_cast<double>(total_) : 0.0;
    }
    [[nodiscard]] std::uint64_t binCount(std::uint32_t bin) const noexcept {
        return bin < kBins ? count_[bin] : 0;
    }
    [[nodiscard]] double binEnergy(std::uint32_t bin) const noexcept {
        return bin < kBins ? energy_[bin] : 0.0;
    }

    /// Energies above `threshold` (strictly, or at least when `inclusive`), resolved per bin as the
    /// class comment describes.
    [[nodiscard]] Gate gate(double threshold, bool inclusive) const noexcept {
        Gate result;
        const std::int64_t bin = binOf(threshold);
        if (bin < 0) {
            result.first = 0;
        } else {
            const auto index = static_cast<std::uint32_t>(bin);
            const std::uint64_t n = count_[index];
            const double mean = n != 0 ? energy_[index] / static_cast<double>(n) : 0.0;
            const bool passes = n != 0 && (inclusive ? mean >= threshold : mean > threshold);
            result.first = passes ? index : index + 1;
        }
        std::uint32_t bin2 = result.first;
        const std::uint32_t groupEnd = groupEndOf(result.first);
        for (; bin2 < groupEnd; ++bin2) {
            result.energy += energy_[bin2];
            result.count += count_[bin2];
        }
        for (std::uint32_t group = groupEnd / kGroupBins; group < kGroups; ++group) {
            result.energy += groupEnergy_[group];
            result.count += groupCount_[group];
        }
        return result;
    }

    /// The mean energy of the bin holding the rank-th smallest energy of a gate (rank from 1).
    /// Precondition: 1 <= rank <= gate.count. Returns NaN when violated.
    [[nodiscard]] double rankEnergy(const Gate& gated, std::uint64_t rank) const noexcept {
        KEEL_ASSERT(rank >= 1 && rank <= gated.count);
        std::uint64_t seen = 0;
        const std::uint32_t groupEnd = groupEndOf(gated.first);
        for (std::uint32_t bin = gated.first; bin < groupEnd; ++bin) {
            if (seen + count_[bin] >= rank) {
                return energy_[bin] / static_cast<double>(count_[bin]);
            }
            seen += count_[bin];
        }
        for (std::uint32_t group = groupEnd / kGroupBins; group < kGroups; ++group) {
            if (seen + groupCount_[group] < rank) {
                seen += groupCount_[group];
                continue;
            }
            for (std::uint32_t bin = group * kGroupBins; bin < (group + 1) * kGroupBins; ++bin) {
                if (seen + count_[bin] >= rank) {
                    return energy_[bin] / static_cast<double>(count_[bin]);
                }
                seen += count_[bin];
            }
        }
        return std::numeric_limits<double>::quiet_NaN();
    }

private:
    [[nodiscard]] static std::uint32_t groupEndOf(std::uint32_t first) noexcept {
        const std::uint32_t end = (first + kGroupBins - 1) / kGroupBins * kGroupBins;
        return end < kBins ? end : kBins;
    }

    std::array<double, kBins> energy_{};
    std::array<std::uint64_t, kBins> count_{};
    std::array<double, kGroups> groupEnergy_{};
    std::array<std::uint64_t, kGroups> groupCount_{};
    double totalEnergy_ = 0.0;
    std::uint64_t total_ = 0;
};

} // namespace keel::dsp::detail
