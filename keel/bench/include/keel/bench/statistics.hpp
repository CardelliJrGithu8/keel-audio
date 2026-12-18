#pragma once

#include <keel/base/assert.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <span>
#include <string>
#include <vector>

// The numbers a benchmark reports about a set of samples, computed in one place.
//
// This header exists because of a defect rather than a design: the runner used to take the median of
// its nanosecond samples and the MEAN of its cycle samples, nine lines apart in the same function,
// and print the two as adjacent columns with nothing saying which was which. A median rejects
// contention outliers and a mean carries them, so on a busy machine the same run read as steady or
// catastrophic depending which column was looked at, and two sessions wrote wrong conclusions into
// four documents in one afternoon (A Moment In Time, 2026-09-21).
//
// The fix is structural rather than documentary: both distributions now come from one function, so
// the two columns cannot drift apart again without somebody changing this file. And it takes samples
// rather than a running benchmark, so the arithmetic can be tested without timing anything - the
// difference between a test that measures the machine and a test that measures the statistic.

namespace keel::bench {

/// The fewest independent samples for which at least one of them lies above the true `fraction`
/// quantile with 95 % probability: the smallest n with fraction^n <= 0.05, which is
/// ceil(ln 0.05 / ln fraction). 299 for the 99th percentile, 2995 for the 99.9th, 59 for the 95th.
///
/// It is a floor for CAPTURING the tail, not for ESTIMATING it. At 299 samples the set probably
/// holds a value above the true p99, and holds only a few; the p99 reported from it is still a point
/// estimate with no confidence interval, and estimating the value itself needs many more. What the
/// number licenses is the negative: below it, a tail column is underpowered - with 298 samples even
/// the sample maximum has more than a 5 % chance of lying below the true 99th percentile.
///
/// Precondition: 0 < fraction < 1. At 1 the logarithm is 0 and the quotient is not a count.
[[nodiscard]] inline std::size_t minSamplesForTail(double fraction) noexcept {
    KEEL_EXPECT(fraction > 0.0 && fraction < 1.0);
    return static_cast<std::size_t>(std::ceil(std::log(0.05) / std::log(fraction)));
}

/// True when `samples` are too few for the `fraction` tail (see minSamplesForTail). Named for the
/// failing side on purpose: false does not mean the tail value is trustworthy, only that the set is
/// large enough to be 95 % likely to reach past it.
[[nodiscard]] inline bool tailUnderpowered(std::size_t samples, double fraction) noexcept {
    return samples < minSamplesForTail(fraction);
}

/// Every number the runner reports about one set of samples. `mean` is kept beside `median` rather
/// than instead of it: their ratio is what a contended run looks like, and it costs nothing here.
struct Distribution {
    double min = 0.0;
    double median = 0.0;
    double p90 = 0.0;
    double p99 = 0.0;
    double max = 0.0;
    double mean = 0.0;
    std::size_t samples = 0;

    /// How far the mean sits above the median: how SKEWED this run's samples are, not how slow.
    ///
    /// **A low value does not mean the machine was quiet, and reading it that way is the trap.** The
    /// ratio is taken within one run, so it sees the shape of that run's distribution and never its
    /// level. Interference that hits a minority of calls lifts the mean and leaves the median, and
    /// the ratio rises. Interference that slows EVERY call by about the same factor - several
    /// sustained compiles, which is the ordinary condition on a shared machine - scales the mean and
    /// the median together and leaves the ratio at 1.0, while every number in the row is wrong.
    ///
    /// A Moment In Time measured exactly that, one case six times: 5.98 % of budget at 100 % load and
    /// 2.61 % at 31 % load, both reading 1.0x. A filter of `busy <= 1.1` keeps the first and calls it
    /// clean. They had already published medians of five runs, spread under 8 %, taken at 100 % load
    /// and about four times too high - precision mistaken for accuracy, because a median rejects
    /// outliers and not a contaminated majority.
    ///
    /// No statistic computed inside one run can close this: a uniformly scaled run is self-consistent
    /// and has nothing to compare itself against. It needs a reference outside the samples - the
    /// fraction of wall time the thread actually ran, a calibration case of known cost, or a stored
    /// quiet baseline for this machine. Until one of those exists, this number answers "was the
    /// interference uneven" and nothing else.
    [[nodiscard]] double busy() const noexcept { return median > 0.0 ? mean / median : 1.0; }

    /// Whether `p99` came from fewer samples than the 99th percentile's tail needs (299). The rows
    /// this marks in the committed Release baseline (26 of 187) are all unbatched - GPU frames, grain
    /// engines, whole editor frames, the smallest at 21 samples - and ten of them are below
    /// kP99IsMaxBelow, where p99 is simply the largest sample.
    [[nodiscard]] bool p99Underpowered() const noexcept { return tailUnderpowered(samples, 0.99); }
};

/// percentileOf's p99 is the sample maximum for every set of up to 51 samples: its index is
/// floor(0.99 (n - 1) + 0.5), which reaches the last index n - 1 while 0.01 (n - 1) <= 0.5. From 52
/// samples on it is the second largest or lower. A test holds both sides of the boundary.
inline constexpr std::size_t kP99IsMaxBelow = 52;

/// How far the mean may sit above the median before a run is reported as contended. Clear of the
/// spread a quiet machine produces, and well below what A Moment In Time measured at 100 % load,
/// where the mean ran to 3.7 times the median. It lives here rather than in the runner so that a
/// test can hold the threshold and the arithmetic to each other.
inline constexpr double kBusyRatio = 1.5;

/// How much of the elapsed time a benchmark's thread must spend on a core before its numbers are
/// worth comparing with a quiet run. A run that holds a core throughout reads 1.0; anything that
/// takes the core away pulls it down. It is not sufficient on its own: with a benchmark pinned to
/// half the logical processors and the load on the other half, occupancy read 100 % while the median
/// was 46 % above its idle value.
inline constexpr double kMinOccupancy = 0.95;

/// How busy the whole machine may be before a benchmark's numbers stop being comparable with a
/// quiet run. The only one of the three signals that catches every case measured so far, which is
/// why it is the one the runner counts and reports at the end.
inline constexpr double kQuietLoad = 0.25;

/// The value at `fraction` of `sorted`, which must be sorted ascending. Nearest rank, rounded: with
/// ten samples, fraction 0.5 is index 5 - stated because a test asserts exact values against it.
[[nodiscard]] inline double percentileOf(std::span<const double> sorted, double fraction) noexcept {
    if (sorted.empty()) {
        return 0.0;
    }
    const auto index = static_cast<std::size_t>(fraction * static_cast<double>(sorted.size() - 1) + 0.5);
    return sorted[index < sorted.size() ? index : sorted.size() - 1];
}

/// `samples` need not be sorted; a copy is taken and sorted here.
[[nodiscard]] inline Distribution distributionOf(std::span<const double> samples) {
    Distribution d;
    d.samples = samples.size();
    if (samples.empty()) {
        return d;
    }
    std::vector<double> sorted(samples.begin(), samples.end());
    std::sort(sorted.begin(), sorted.end());
    d.min = sorted.front();
    d.max = sorted.back();
    d.median = percentileOf(sorted, 0.5);
    d.p90 = percentileOf(sorted, 0.9);
    d.p99 = percentileOf(sorted, 0.99);
    double total = 0.0;
    for (const double value : sorted) {
        total += value;
    }
    d.mean = total / static_cast<double>(sorted.size());
    return d;
}

/// The runner's p99 cell: the value to 0.1 ns, then '*' when it came from an underpowered set of
/// samples, or a space. The runner prints the cell 11 characters wide, so the digits of every row
/// stay in one column while p99 is below 1e8 ns (100 ms): "99999999.9*" is 11 characters, and a
/// longer cell pushes the rest of its row right. Here, rather than in the runner's anonymous
/// namespace, so that a test can hold the marker.
[[nodiscard]] inline std::string formatP99Cell(double p99, std::size_t samples) {
    return std::format("{:.1f}{}", p99, tailUnderpowered(samples, 0.99) ? '*' : ' ');
}

/// The line the runner prints under its table when `rows` of them carry the '*' (no line at 0).
/// Worded for the failing side only: at or above minSamplesForTail(0.99) the set is 95 % likely to
/// hold one value above the true 99th percentile, which does not certify the p99 printed from it,
/// and below it even the sample maximum has more than a 5 % chance of lying under that percentile.
/// Here so that a test holds the words the runner prints, not only the cell.
[[nodiscard]] inline std::string formatP99Footnote(std::size_t rows) {
    if (rows == 0) {
        return {};
    }
    return std::format("* {} benchmark(s) have fewer than {} samples: too few to be 95 % likely to "
                       "contain a value above the true 99th percentile, so their p99 is underpowered; "
                       "below {} samples it is the sample maximum. At any sample count p99 is a point "
                       "estimate with no confidence interval.",
                       rows, minSamplesForTail(0.99), kP99IsMaxBelow);
}

} // namespace keel::bench
