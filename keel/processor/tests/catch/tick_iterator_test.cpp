#include <keel/processor/tick_iterator.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <utility>
#include <vector>

using namespace keel::processor;

namespace {

// ---------------------------------------------------------------------------------------------
// Test-local deterministic randomness (no <random> distributions).

struct SplitMix64 {
    std::uint64_t state;

    explicit constexpr SplitMix64(std::uint64_t seed) noexcept : state(seed) {}

    constexpr std::uint64_t next() noexcept
    {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }

    /// Uniform in [0, bound). bound > 0.
    constexpr std::uint64_t below(std::uint64_t bound) noexcept { return next() % bound; }

    /// Uniform in [low, high] (inclusive) for small ranges.
    constexpr std::int64_t between(std::int64_t low, std::int64_t high) noexcept
    {
        return low + static_cast<std::int64_t>(below(static_cast<std::uint64_t>(high - low) + 1ULL));
    }

    /// Uniform in [-2^62, 2^62 - 1].
    constexpr std::int64_t wide() noexcept
    {
        const std::uint64_t u = below(1ULL << 63);  // [0, 2^63 - 1] fits in int64
        return static_cast<std::int64_t>(u) - (std::int64_t{1} << 62);
    }
};

// ---------------------------------------------------------------------------------------------
// Reference floor arithmetic with explicit remainder correction (the iterator uses mask/shift).

constexpr std::int64_t refFloorDiv(std::int64_t x, std::int64_t p) noexcept
{
    std::int64_t q = x / p;
    const std::int64_t r = x % p;
    if (r != 0 && ((r < 0) != (p < 0))) {
        --q;
    }
    return q;
}

constexpr std::int64_t refFloorMod(std::int64_t x, std::int64_t p) noexcept
{
    return x - p * refFloorDiv(x, p);
}

std::vector<TickSegment> collect(SampleIndex blockStart, Frames numFrames, Frames period)
{
    std::vector<TickSegment> out;
    TickIterator it(blockStart, numFrames, period);
    TickSegment s{};
    while (it.next(s)) {
        out.push_back(s);
    }
    return out;
}

bool sameSegment(const TickSegment& a, const TickSegment& b) noexcept
{
    return a.start == b.start && a.length == b.length && a.position == b.position && a.tickIndex == b.tickIndex &&
           a.beginsOnTick == b.beginsOnTick;
}

constexpr Frames kPeriods[] = {1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096};

Frames randomPeriod(SplitMix64& rng, std::size_t maxIndex = 12)
{
    return kPeriods[rng.below(maxIndex + 1)];
}

/// Checks every property the critique lists for one (blockStart, numFrames, P) case. Returns
/// the number of failed properties so callers can REQUIRE(== 0) with a single macro.
int checkBlockProperties(SampleIndex a, Frames numFrames, Frames period)
{
    int failures = 0;
    const auto segments = collect(a, numFrames, period);
    const std::int64_t p = period;
    const SampleIndex b = a + numFrames;

    if (numFrames == 0) {
        return segments.empty() ? 0 : 1;
    }

    // contiguity
    if (segments.empty() || segments.front().start != 0) {
        ++failures;
    }
    std::int64_t sum = 0;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const TickSegment& s = segments[i];
        sum += s.length;
        if (i > 0 && segments[i - 1].end() != s.start) {
            ++failures;
        }
        if (s.length < 1 || s.length > period) {
            ++failures;
        }
        if (s.position != a + s.start) {
            ++failures;
        }
        if (s.tickIndex != refFloorDiv(s.position, p)) {
            ++failures;
        }
        if (s.beginsOnTick != (refFloorMod(s.position, p) == 0)) {
            ++failures;
        }
        if (i > 0 && !s.beginsOnTick) {
            ++failures;  // only segment 0 may be a partial leading segment
        }
        if (refFloorDiv(s.position, p) != refFloorDiv(s.position + s.length - 1, p)) {
            ++failures;  // never crosses a multiple of P
        }
    }
    if (sum != numFrames) {
        ++failures;
    }
    const std::int64_t expectedCount = refFloorDiv(b - 1, p) - refFloorDiv(a, p) + 1;
    if (static_cast<std::int64_t>(segments.size()) != expectedCount) {
        ++failures;
    }
    return failures;
}

/// Splits [a, a + total) into blocks of size in [0, maxBlock] (zeros included), summing to
/// exactly total.
std::vector<Frames> randomPartition(SplitMix64& rng, Frames total, Frames maxBlock)
{
    std::vector<Frames> sizes;
    Frames remaining = total;
    while (remaining > 0) {
        const Frames n = static_cast<Frames>(rng.between(0, maxBlock));
        const Frames take = n < remaining ? n : remaining;
        sizes.push_back(take);
        remaining -= take;
    }
    // a few trailing zero-length blocks
    const auto zeros = rng.below(3);
    for (std::uint64_t i = 0; i < zeros; ++i) {
        sizes.push_back(0);
    }
    return sizes;
}

struct PartitionResult {
    std::vector<SampleIndex> tickStarts;    // positions where beginsOnTick segments start
    std::vector<SampleIndex> allBoundaries; // every segment start position
    std::vector<std::int64_t> tickOfFrame;  // per frame f in [a, a+N): tickIndex
};

PartitionResult runPartition(SampleIndex a, Frames total, Frames period, const std::vector<Frames>& sizes)
{
    PartitionResult r;
    r.tickOfFrame.assign(static_cast<std::size_t>(total), 0);
    std::int64_t* tickOf = r.tickOfFrame.data();
    SampleIndex pos = a;
    for (const Frames n : sizes) {
        TickIterator it(pos, n, period);
        TickSegment s{};
        while (it.next(s)) {
            r.allBoundaries.push_back(s.position);
            if (s.beginsOnTick) {
                r.tickStarts.push_back(s.position);
            }
            const std::size_t base = static_cast<std::size_t>(s.position - a);
            for (std::size_t f = 0; f < static_cast<std::size_t>(s.length); ++f) {
                tickOf[base + f] = s.tickIndex;
            }
        }
        pos += n;
    }
    return r;
}

// ---------------------------------------------------------------------------------------------
// Compile-time iteration.

struct ConstexprSummary {
    int count = 0;
    std::int64_t firstTick = 0;
    Frames firstLength = 0;
    bool firstBegins = true;
    std::int64_t lastTick = 0;
    Frames lastLength = 0;
    Frames sum = 0;
};

constexpr ConstexprSummary iterateAtCompileTime(SampleIndex blockStart, Frames numFrames, Frames period)
{
    ConstexprSummary r{};
    TickIterator it(blockStart, numFrames, period);
    TickSegment s{};
    while (it.next(s)) {
        if (r.count == 0) {
            r.firstTick = s.tickIndex;
            r.firstLength = s.length;
            r.firstBegins = s.beginsOnTick;
        }
        r.lastTick = s.tickIndex;
        r.lastLength = s.length;
        r.sum += s.length;
        ++r.count;
    }
    return r;
}

constexpr ConstexprSummary kCompileTime = iterateAtCompileTime(-33, 40, 32);
static_assert(kCompileTime.count == 3);
static_assert(kCompileTime.firstTick == -2);
static_assert(kCompileTime.firstLength == 1);
static_assert(!kCompileTime.firstBegins);
static_assert(kCompileTime.lastTick == 0);
static_assert(kCompileTime.lastLength == 7);
static_assert(kCompileTime.sum == 40);

constexpr ConstexprSummary kCompileTimeEmpty = iterateAtCompileTime(1234, 0, 64);
static_assert(kCompileTimeEmpty.count == 0);

static_assert((-1 >> 1) == -1 && (-1 & 31) == 31);
static_assert(std::is_trivially_copyable_v<TickIterator>);
static_assert(std::is_trivially_copyable_v<TickSegment>);
static_assert(std::is_nothrow_constructible_v<TickIterator, SampleIndex, Frames, Frames>);
static_assert(noexcept(std::declval<TickIterator&>().next(std::declval<TickSegment&>())));
static_assert(TickSegment{}.length == 0 && TickSegment{}.start == 0 && !TickSegment{}.beginsOnTick);
static_assert(TickSegment{3, 4, 0, 0, false}.end() == 7);

}  // namespace

// ---------------------------------------------------------------------------------------------

TEST_CASE("TickIterator property test over random blocks and periods")
{
    SplitMix64 rng(0x5EEDBA5Eu);
    int failures = 0;
    for (int c = 0; c < 2000; ++c) {
        const Frames numFrames = static_cast<Frames>(rng.between(0, 4096));
        const Frames period = randomPeriod(rng);
        SampleIndex a = 0;
        switch (c % 4) {
        case 0: a = std::numeric_limits<SampleIndex>::min(); break;
        case 1: a = std::numeric_limits<SampleIndex>::min() + 5; break;
        case 2: a = std::numeric_limits<SampleIndex>::max() - numFrames; break;
        default: a = rng.wide(); break;
        }
        failures += checkBlockProperties(a, numFrames, period);
    }
    REQUIRE(failures == 0);
}

TEST_CASE("TickIterator: numFrames == 0 yields no segments and next() is idempotent")
{
    SplitMix64 rng(42);
    int failures = 0;
    for (int c = 0; c < 200; ++c) {
        const SampleIndex a = (c % 3 == 0) ? rng.wide() : rng.between(-5000, 5000);
        const Frames period = randomPeriod(rng);
        TickIterator it(a, 0, period);
        TickSegment s{11, 22, 33, 44, true};
        if (it.next(s) || it.next(s)) {
            ++failures;
        }
        if (s.start != 11 || s.length != 22 || s.position != 33 || s.tickIndex != 44 || !s.beginsOnTick) {
            ++failures;  // `out` must be untouched
        }
    }
    REQUIRE(failures == 0);

    // after a non-empty block is exhausted, next() keeps returning false and leaves out alone
    TickIterator it(100, 70, 32);
    TickSegment s{};
    REQUIRE(it.next(s));
    REQUIRE(it.next(s));
    REQUIRE(it.next(s));
    REQUIRE(s.position == 160);
    REQUIRE(s.length == 10);
    REQUIRE_FALSE(it.next(s));
    REQUIRE_FALSE(it.next(s));
    REQUIRE(s.position == 160);
    REQUIRE(s.length == 10);
}

TEST_CASE("TickIterator: single-frame blocks and period 1")
{
    for (SampleIndex a : {SampleIndex{0}, SampleIndex{1}, SampleIndex{31}, SampleIndex{32}, SampleIndex{-1},
                          SampleIndex{-32}, SampleIndex{999}}) {
        const auto segs = collect(a, 1, 32);
        REQUIRE(segs.size() == 1);
        REQUIRE(segs[0].length == 1);
        REQUIRE(segs[0].start == 0);
        REQUIRE(segs[0].position == a);
        REQUIRE(segs[0].beginsOnTick == (refFloorMod(a, 32) == 0));
        REQUIRE(segs[0].tickIndex == refFloorDiv(a, 32));
    }

    const SampleIndex start = -7;
    const auto segs = collect(start, 20, 1);
    REQUIRE(segs.size() == 20);
    for (std::size_t i = 0; i < segs.size(); ++i) {
        REQUIRE(segs[i].length == 1);
        REQUIRE(segs[i].beginsOnTick);
        REQUIRE(segs[i].position == start + static_cast<SampleIndex>(i));
        REQUIRE(segs[i].tickIndex == segs[i].position);
    }

    TickIterator one(0, 8, 1);
    REQUIRE(one.controlPeriod() == 1);
    TickIterator big(0, 8, 4096);
    REQUIRE(big.controlPeriod() == 4096);
}

TEST_CASE("TickIterator: negative positions use floor semantics")
{
    {
        const auto segs = collect(-1, 1, 32);
        REQUIRE(segs.size() == 1);
        REQUIRE(segs[0].tickIndex == -1);
        REQUIRE_FALSE(segs[0].beginsOnTick);
        REQUIRE(segs[0].length == 1);
        REQUIRE(segs[0].position == -1);
    }
    {
        const auto segs = collect(-33, 40, 32);
        REQUIRE(segs.size() == 3);

        REQUIRE(segs[0].position == -33);
        REQUIRE(segs[0].length == 1);
        REQUIRE(segs[0].tickIndex == -2);
        REQUIRE_FALSE(segs[0].beginsOnTick);
        REQUIRE(segs[0].start == 0);

        REQUIRE(segs[1].position == -32);
        REQUIRE(segs[1].length == 32);
        REQUIRE(segs[1].tickIndex == -1);
        REQUIRE(segs[1].beginsOnTick);
        REQUIRE(segs[1].start == 1);

        REQUIRE(segs[2].position == 0);
        REQUIRE(segs[2].length == 7);
        REQUIRE(segs[2].tickIndex == 0);
        REQUIRE(segs[2].beginsOnTick);
        REQUIRE(segs[2].start == 33);
        REQUIRE(segs[2].end() == 40);
    }
    {
        // aligned negative start
        const auto segs = collect(-64, 64, 32);
        REQUIRE(segs.size() == 2);
        REQUIRE(segs[0].tickIndex == -2);
        REQUIRE(segs[0].beginsOnTick);
        REQUIRE(segs[1].tickIndex == -1);
        REQUIRE(segs[1].beginsOnTick);
    }
    {
        // INT64_MIN is a multiple of every power of two
        const auto segs = collect(std::numeric_limits<SampleIndex>::min(), 40, 32);
        REQUIRE(segs.size() == 2);
        REQUIRE(segs[0].beginsOnTick);
        REQUIRE(segs[0].length == 32);
        REQUIRE(segs[0].tickIndex == refFloorDiv(std::numeric_limits<SampleIndex>::min(), 32));
        REQUIRE(segs[1].length == 8);
        REQUIRE(segs[1].beginsOnTick);
    }
    {
        const auto segs = collect(std::numeric_limits<SampleIndex>::min() + 5, 40, 32);
        REQUIRE(segs.size() == 2);
        REQUIRE_FALSE(segs[0].beginsOnTick);
        REQUIRE(segs[0].length == 27);
        REQUIRE(segs[1].length == 13);
        REQUIRE(segs[1].beginsOnTick);
    }
    {
        const SampleIndex a = std::numeric_limits<SampleIndex>::max() - 40;
        const auto segs = collect(a, 40, 32);
        REQUIRE(!segs.empty());
        REQUIRE(segs.back().position + segs.back().length == std::numeric_limits<SampleIndex>::max());
        REQUIRE(checkBlockProperties(a, 40, 32) == 0);
    }
}

TEST_CASE("TickIterator: control period larger than the block")
{
    struct Case {
        SampleIndex position;
        std::size_t count;
        bool firstBegins;
        bool secondBegins;
    };
    const Case cases[] = {
        {0, 1, true, false},
        {96, 1, false, false},
        {100, 2, false, true},
        {127, 2, false, true},
    };
    for (const Case& c : cases) {
        const auto segs = collect(c.position, 32, 128);
        REQUIRE(segs.size() == c.count);
        REQUIRE(segs[0].beginsOnTick == c.firstBegins);
        REQUIRE(segs[0].start == 0);
        if (c.count == 2) {
            REQUIRE(segs[1].beginsOnTick == c.secondBegins);
            REQUIRE(segs[1].position == 128);
            REQUIRE(segs[1].tickIndex == 1);
            REQUIRE(segs[0].tickIndex == 0);
            REQUIRE(segs[0].length + segs[1].length == 32);
        } else {
            REQUIRE(segs[0].length == 32);
            REQUIRE(segs[0].tickIndex == 0);
        }
    }
}

TEST_CASE("TickIterator: tick boundaries and the frame->tick map are partition-invariant")
{
    SplitMix64 rng(0xB10C5ULL);
    int failures = 0;
    for (int c = 0; c < 1000; ++c) {
        const Frames total = static_cast<Frames>(rng.between(0, 20000));
        const Frames period = randomPeriod(rng);
        SampleIndex a = rng.between(-(std::int64_t{1} << 40), std::int64_t{1} << 40);
        if (c % 5 == 0) {
            a = refFloorDiv(a, period) * period;  // sometimes aligned
        }
        const SampleIndex b = a + total;

        const auto sizesA = randomPartition(rng, total, 1024);
        const auto sizesB = randomPartition(rng, total, 1024);
        const PartitionResult ra = runPartition(a, total, period, sizesA);
        const PartitionResult rb = runPartition(a, total, period, sizesB);

        // expected tick starts: {kP : a <= kP < b}
        std::vector<SampleIndex> expectedTicks;
        const std::int64_t firstK = refFloorDiv(a + period - 1, period);  // ceil(a / P)
        for (std::int64_t k = firstK; k * period < b; ++k) {
            expectedTicks.push_back(k * period);
        }
        if (ra.tickStarts != expectedTicks || rb.tickStarts != expectedTicks) {
            ++failures;
        }

        // full boundary set == tick starts UNION non-empty block starts
        auto expectedBoundaries = [&](const std::vector<Frames>& sizes) {
            std::vector<SampleIndex> out = expectedTicks;
            SampleIndex pos = a;
            for (const Frames n : sizes) {
                if (n > 0) {
                    out.push_back(pos);
                }
                pos += n;
            }
            std::sort(out.begin(), out.end());
            out.erase(std::unique(out.begin(), out.end()), out.end());
            return out;
        };
        if (ra.allBoundaries != expectedBoundaries(sizesA) || rb.allBoundaries != expectedBoundaries(sizesB)) {
            ++failures;
        }

        // per-frame tick map identical and equal to floorDiv(f, P)
        if (ra.tickOfFrame != rb.tickOfFrame) {
            ++failures;
        }
        for (std::size_t f = 0; f < ra.tickOfFrame.size(); ++f) {
            if (ra.tickOfFrame[f] != refFloorDiv(a + static_cast<SampleIndex>(f), period)) {
                ++failures;
                break;
            }
        }
    }
    REQUIRE(failures == 0);
}

TEST_CASE("TickIterator: cutting a block splits exactly one segment")
{
    SplitMix64 rng(0xC0FFEEULL);
    int failures = 0;
    for (int c = 0; c < 1000; ++c) {
        const Frames total = static_cast<Frames>(rng.between(2, 4096));
        const Frames period = randomPeriod(rng);
        const SampleIndex a = rng.between(-100000, 100000);
        const SampleIndex cut = a + rng.between(1, total - 1);  // strictly inside

        const auto uncut = collect(a, total, period);
        auto cutSegs = collect(a, static_cast<Frames>(cut - a), period);
        const auto second = collect(cut, static_cast<Frames>(a + total - cut), period);
        for (TickSegment s : second) {
            s.start = static_cast<Frames>(s.position - a);  // express relative to [a, b)
            cutSegs.push_back(s);
        }

        // the uncut segment containing the cut
        std::size_t j = 0;
        while (j < uncut.size() && !(uncut[j].position <= cut && cut < uncut[j].position + uncut[j].length)) {
            ++j;
        }
        if (j == uncut.size()) {
            ++failures;
            continue;
        }
        const bool cutIsStart = uncut[j].position == cut;
        if (cutIsStart) {
            // then the cut coincides with an existing (tick) boundary: sequences identical
            if (cutSegs.size() != uncut.size()) {
                ++failures;
                continue;
            }
            for (std::size_t i = 0; i < uncut.size(); ++i) {
                if (!sameSegment(cutSegs[i], uncut[i])) {
                    ++failures;
                    break;
                }
            }
            continue;
        }
        if (cutSegs.size() != uncut.size() + 1) {
            ++failures;
            continue;
        }
        bool ok = true;
        for (std::size_t i = 0; i < j; ++i) {
            ok = ok && sameSegment(cutSegs[i], uncut[i]);
        }
        const TickSegment& left = cutSegs[j];
        const TickSegment& right = cutSegs[j + 1];
        ok = ok && left.position == uncut[j].position && left.start == uncut[j].start &&
             left.beginsOnTick == uncut[j].beginsOnTick && left.tickIndex == uncut[j].tickIndex &&
             left.length == static_cast<Frames>(cut - uncut[j].position);
        ok = ok && right.position == cut && right.tickIndex == uncut[j].tickIndex &&
             right.beginsOnTick == (refFloorMod(cut, period) == 0) && !right.beginsOnTick &&
             right.length == uncut[j].length - left.length && right.start == left.end();
        for (std::size_t i = j + 1; i < uncut.size(); ++i) {
            ok = ok && sameSegment(cutSegs[i + 1], uncut[i]);
        }
        if (!ok) {
            ++failures;
        }
    }
    REQUIRE(failures == 0);
}

TEST_CASE("TickIterator: nested iteration is consistent")
{
    SplitMix64 rng(0x4E57ULL);
    int failures = 0;
    for (int c = 0; c < 500; ++c) {
        const Frames total = static_cast<Frames>(rng.between(0, 2048));
        const std::size_t pIndex = rng.below(9);  // P up to 256
        const Frames period = kPeriods[pIndex];
        const Frames subPeriod = kPeriods[rng.below(pIndex + 1)];  // divides period
        const SampleIndex a = rng.between(-100000, 100000);

        const auto outer = collect(a, total, period);
        const auto fine = collect(a, total, subPeriod);

        for (const TickSegment& s : outer) {
            // same period: exactly one segment equal to s with start 0
            const auto same = collect(s.position, s.length, period);
            if (same.size() != 1 || same[0].start != 0 || same[0].length != s.length ||
                same[0].position != s.position || same[0].tickIndex != s.tickIndex ||
                same[0].beginsOnTick != s.beginsOnTick) {
                ++failures;
            }

            // smaller period: sub-segments equal the fine segments restricted to s
            const auto sub = collect(s.position, s.length, subPeriod);
            std::vector<TickSegment> restricted;
            for (TickSegment f : fine) {
                if (f.position >= s.position && f.position < s.position + s.length) {
                    f.start = static_cast<Frames>(f.position - s.position);
                    restricted.push_back(f);
                }
            }
            if (sub.size() != restricted.size()) {
                ++failures;
                continue;
            }
            for (std::size_t i = 0; i < sub.size(); ++i) {
                if (!sameSegment(sub[i], restricted[i])) {
                    ++failures;
                    break;
                }
            }
        }
    }
    REQUIRE(failures == 0);
}

TEST_CASE("TickIterator: worked examples")
{
    // aligned block of two periods
    auto segs = collect(64, 64, 32);
    REQUIRE(segs.size() == 2);
    REQUIRE(segs[0].tickIndex == 2);
    REQUIRE(segs[0].beginsOnTick);
    REQUIRE(segs[1].tickIndex == 3);
    REQUIRE(segs[1].beginsOnTick);
    REQUIRE(segs[1].start == 32);

    // unaligned block partial at both ends
    segs = collect(40, 50, 32);
    REQUIRE(segs.size() == 2);
    REQUIRE(segs[0].position == 40);
    REQUIRE(segs[0].length == 24);
    REQUIRE_FALSE(segs[0].beginsOnTick);
    REQUIRE(segs[0].tickIndex == 1);
    REQUIRE(segs[1].position == 64);
    REQUIRE(segs[1].length == 26);
    REQUIRE(segs[1].beginsOnTick);
    REQUIRE(segs[1].tickIndex == 2);

    // a block inside one cell
    segs = collect(33, 30, 32);
    REQUIRE(segs.size() == 1);
    REQUIRE(segs[0].length == 30);
    REQUIRE_FALSE(segs[0].beginsOnTick);
    REQUIRE(segs[0].tickIndex == 1);

    // compile-time result agrees with run time
    const auto rt = iterateAtCompileTime(-33, 40, 32);
    REQUIRE(rt.count == kCompileTime.count);
    REQUIRE(rt.sum == kCompileTime.sum);
}
