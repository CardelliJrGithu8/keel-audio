// What each benchmark column IS, asserted as arithmetic rather than measured off the machine.
//
// keel/bench had no test target at all until this file, and summarise() computed the nanosecond
// columns as a median and the cycles column as a mean, nine lines apart, printing them side by side
// with nothing saying which was which. That is how a mean sat among medians for as long as it did:
// nothing anywhere asserted that `median_ns` was a median, so nothing noticed that `cycles` was not.
//
// The samples here are a distribution with a known median and a known mean, so every number below is
// exact by construction and the test cannot flake, whatever else the machine is doing. The shape and
// its arithmetic are A Moment In Time's (2026-09-21): nine calls at cost c and one at 10c give a
// median of c and a mean of 1.9c, so `busy` must read 1.9x - on a quiet machine or a loaded one.

#include <keel/bench/statistics.hpp>
#include <keel/testing/test.hpp>

#include <string>
#include <vector>

using namespace keel;
using keel::bench::distributionOf;
using keel::bench::Distribution;

KEEL_TEST(bench_statistics_take_the_median_and_the_mean_of_the_same_samples) {
    // Nine cheap calls and one ten times as slow, deliberately out of order: distributionOf sorts.
    const std::vector<double> bimodal{100.0, 100.0, 1000.0, 100.0, 100.0, 100.0, 100.0, 100.0, 100.0, 100.0};
    const Distribution d = distributionOf(bimodal);

    KEEL_CHECK_EQ(d.samples, std::size_t{10});
    KEEL_CHECK_NEAR(d.min, 100.0, 1e-9);
    KEEL_CHECK_NEAR(d.max, 1000.0, 1e-9);
    // Ten samples: percentileOf's index is 0.5 * 9 + 0.5 = 5, and sorted[5] is a cheap call.
    KEEL_CHECK_NEAR(d.median, 100.0, 1e-9);
    // (9 x 100 + 1000) / 10. The one slow call moves the mean by 90 % and the median not at all,
    // which is the whole reason the two columns disagreed on a busy machine.
    KEEL_CHECK_NEAR(d.mean, 190.0, 1e-9);
    KEEL_CHECK_NEAR(d.busy(), 1.9, 1e-9);
    KEEL_CHECK(d.busy() >= keel::bench::kBusyRatio); // and so this run reports itself as contended
}

KEEL_TEST(bench_statistics_busy_is_one_when_nothing_is_skewed) {
    const std::vector<double> flat(10, 42.0);
    const Distribution d = distributionOf(flat);
    KEEL_CHECK_NEAR(d.median, 42.0, 1e-9);
    KEEL_CHECK_NEAR(d.mean, 42.0, 1e-9);
    KEEL_CHECK_NEAR(d.busy(), 1.0, 1e-9);
    KEEL_CHECK(d.busy() < keel::bench::kBusyRatio);

    // The threshold is inclusive in the runner, so the case that lands exactly on it must count as
    // contended: nine at c and one at 6c is a mean of 1.5c against a median of c.
    std::vector<double> edge(9, 100.0);
    edge.push_back(600.0);
    const Distribution e = distributionOf(edge);
    KEEL_CHECK_NEAR(e.busy(), keel::bench::kBusyRatio, 1e-9);
    KEEL_CHECK(e.busy() >= keel::bench::kBusyRatio);
}

KEEL_TEST(bench_statistics_are_defined_for_one_sample_and_for_none) {
    const Distribution none = distributionOf({});
    KEEL_CHECK_EQ(none.samples, std::size_t{0});
    KEEL_CHECK_NEAR(none.median, 0.0, 1e-9);
    KEEL_CHECK_NEAR(none.busy(), 1.0, 1e-9); // not a division by zero

    const std::vector<double> one{7.5};
    const Distribution d = distributionOf(one);
    KEEL_CHECK_NEAR(d.min, 7.5, 1e-9);
    KEEL_CHECK_NEAR(d.max, 7.5, 1e-9);
    KEEL_CHECK_NEAR(d.median, 7.5, 1e-9);
    KEEL_CHECK_NEAR(d.p90, 7.5, 1e-9);
    KEEL_CHECK_NEAR(d.p99, 7.5, 1e-9);
    KEEL_CHECK_NEAR(d.mean, 7.5, 1e-9);
}

KEEL_TEST(bench_statistics_percentiles_climb_with_the_fraction) {
    std::vector<double> ramp;
    for (int i = 1; i <= 100; ++i) {
        ramp.push_back(static_cast<double>(i));
    }
    const Distribution d = distributionOf(ramp);
    KEEL_CHECK_NEAR(d.min, 1.0, 1e-9);
    KEEL_CHECK_NEAR(d.max, 100.0, 1e-9);
    KEEL_CHECK_NEAR(d.mean, 50.5, 1e-9);
    KEEL_CHECK(d.median < d.p90);
    KEEL_CHECK(d.p90 < d.p99);
    KEEL_CHECK(d.p99 <= d.max);
}

namespace {

Distribution rampOf(std::size_t n) {
    std::vector<double> ramp;
    for (std::size_t i = 1; i <= n; ++i) {
        ramp.push_back(static_cast<double>(i));
    }
    return distributionOf(ramp);
}

} // namespace

// How many samples a tail needs before its column means anything: the smallest n with p^n <= 0.05,
// so that the set is 95 % likely to hold a value above the true quantile. A floor for reaching the
// tail, not for estimating it, which is why the predicate is named for the side that fails.
KEEL_TEST(bench_statistics_say_when_a_tail_is_underpowered) {
    KEEL_CHECK_EQ(keel::bench::minSamplesForTail(0.99), std::size_t{299});
    KEEL_CHECK_EQ(keel::bench::minSamplesForTail(0.999), std::size_t{2995});
    KEEL_CHECK_EQ(keel::bench::minSamplesForTail(0.95), std::size_t{59});

    // The boundary: 0.99^298 is just above 0.05 and 0.99^299 just below it.
    KEEL_CHECK(rampOf(298).p99Underpowered());
    KEEL_CHECK_FALSE(rampOf(299).p99Underpowered());
    KEEL_CHECK(rampOf(20).p99Underpowered());
    KEEL_CHECK(keel::bench::tailUnderpowered(58, 0.95));
    KEEL_CHECK_FALSE(keel::bench::tailUnderpowered(59, 0.95));
}

// Below 52 samples the p99 column is the largest sample, whatever the distribution: percentileOf's
// index floor(0.99 (n - 1) + 0.5) reaches n - 1 up to n = 51.
KEEL_TEST(bench_statistics_p99_is_the_maximum_below_fifty_two_samples) {
    KEEL_CHECK_EQ(keel::bench::kP99IsMaxBelow, std::size_t{52});
    const Distribution twenty = rampOf(20);
    KEEL_CHECK_NEAR(twenty.p99, twenty.max, 1e-12);
    const Distribution fiftyOne = rampOf(51);
    KEEL_CHECK_NEAR(fiftyOne.p99, fiftyOne.max, 1e-12);
    const Distribution fiftyTwo = rampOf(52);
    KEEL_CHECK(fiftyTwo.p99 < fiftyTwo.max);
    KEEL_CHECK_NEAR(fiftyTwo.p99, 51.0, 1e-12);
}

// The helpers the runner calls for the table's cell and the line under it: the mark on an
// underpowered row, a space otherwise so the digits stay aligned, and a footnote that states the
// 95 % criterion rather than "likely". This holds the helpers, not the runner: a runner that stopped
// calling them would still pass here.
KEEL_TEST(bench_statistics_p99_cell_carries_the_underpowered_mark) {
    KEEL_CHECK_EQ(keel::bench::formatP99Cell(1234.56, 20), std::string("1234.6*"));
    KEEL_CHECK_EQ(keel::bench::formatP99Cell(1234.56, 298), std::string("1234.6*"));
    KEEL_CHECK_EQ(keel::bench::formatP99Cell(1234.56, 299), std::string("1234.6 "));
    KEEL_CHECK_EQ(keel::bench::formatP99Cell(0.5, 20000), std::string("0.5 "));
    // The widest cell that keeps the runner's 11-character column.
    KEEL_CHECK_EQ(keel::bench::formatP99Cell(99999999.9, 21).size(), std::size_t{11});

    KEEL_CHECK(keel::bench::formatP99Footnote(0).empty());
    const std::string footnote = keel::bench::formatP99Footnote(26);
    KEEL_CHECK(footnote.starts_with("* 26 benchmark(s) have fewer than 299 samples: too few to be 95 % likely"));
    KEEL_CHECK(footnote.find("below 52 samples it is the sample maximum") != std::string::npos);
    KEEL_CHECK(footnote.find("point estimate") != std::string::npos);
}
