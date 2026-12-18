// The runner's last-resume line (backlog row 102): the ISO times of a Power-Troubleshooter event read as
// seconds, and an episode read from an event's XML. Every expected value here was computed outside Keel,
// by .NET's DateTimeOffset on 2026-10-07, so the test does not check the arithmetic against itself. The
// sample event is this machine's, from that morning, trimmed: it slept at 23:09:08 UTC and woke at
// 01:15:40, 7592.694 s later.

#include <keel/bench/resume.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string_view>

using namespace keel;
using keel::bench::Resume;

namespace {

constexpr std::string_view kEvent =
    "<Event xmlns='http://schemas.microsoft.com/win/2004/08/events/event'><System><Provider "
    "Name='Microsoft-Windows-Power-Troubleshooter'/><EventID>1</EventID></System><EventData>"
    "<Data Name='SleepTime'>2026-10-06T23:09:08.1438904Z</Data>"
    "<Data Name='WakeTime'>2026-10-07T01:15:40.8380962Z</Data>"
    "<Data Name='SleepDuration'>16916</Data><Data Name='WakeDuration'>3332</Data></EventData></Event>";

} // namespace

KEEL_TEST(bench_iso_times_read_as_seconds_since_1970) {
    struct Case {
        std::string_view text;
        double seconds; ///< DateTimeOffset's, to its seven decimal places
    };
    const Case cases[] = {
        {"1970-01-01T00:00:00Z", 0.0},
        {"2000-03-01T00:00:00Z", 951868800.0},            // the day after a leap day of a 400-year year
        {"2024-02-29T12:00:00Z", 1709208000.0},           // a leap day
        {"2026-10-06T23:09:08.1438904Z", 1791328148.1438904},
        {"2026-10-07T01:15:40.8380962Z", 1791335740.8380962},
        {"2026-12-31T23:59:59.5Z", 1798761599.5},
        {"2027-01-01T00:00:00Z", 1798761600.0},           // across a year
    };
    std::uint32_t wrong = 0;
    for (const Case& c : cases) {
        const double read = bench::utcSecondsFromIso(c.text);
        const bool ok = std::fabs(read - c.seconds) <= 1e-6;
        wrong += ok ? 0u : 1u;
        std::printf("    %-30.*s %.7f (expected %.7f)%s\n", static_cast<int>(c.text.size()), c.text.data(), read, c.seconds,
                    ok ? "" : "  <- FAILS");
    }
    KEEL_CHECK_EQ(wrong, 0u);
    // Not times: each is refused rather than read as some other instant.
    for (const std::string_view bad : {"", "2026-13-01T00:00:00Z", "2026-10-07 01:15:40Z", "2026-10-07T01:15:40",
                                       "2026-10-07T01:15:40.Z", "2026-10-07T01:15:40Zx", "2026-10-07T24:00:00Z",
                                       "26-10-07T01:15:40Z"}) {
        KEEL_CHECK(bench::utcSecondsFromIso(bad) < 0.0);
    }
}

KEEL_TEST(bench_a_resume_event_gives_how_long_the_machine_slept_and_how_long_ago_it_woke) {
    const double woke = 1791335740.8380962;
    const Resume resume = bench::resumeFromEventXml(kEvent, woke + 21793.0);
    std::printf("    slept %.4f s (expected 7592.6942), woke %.4f s ago (expected 21793)\n", resume.sleptSeconds, resume.secondsAgo);
    KEEL_REQUIRE(resume.known);
    KEEL_CHECK(std::fabs(resume.sleptSeconds - 7592.6942058) <= 1e-4);
    KEEL_CHECK(std::fabs(resume.secondsAgo - 21793.0) <= 1e-4);
    // Double quotes read the same; a name that only begins with SleepTime is not SleepTime.
    const Resume quoted = bench::resumeFromEventXml(
        "<Data Name=\"SleepTimeX\">2020-01-01T00:00:00Z</Data><Data Name=\"SleepTime\">2026-10-06T23:09:08.1438904Z</Data>"
        "<Data Name=\"WakeTime\">2026-10-07T01:15:40.8380962Z</Data>",
        woke);
    KEEL_REQUIRE(quoted.known);
    KEEL_CHECK(std::fabs(quoted.sleptSeconds - 7592.6942058) <= 1e-4);
    KEEL_CHECK(std::fabs(quoted.secondsAgo) <= 1e-4);
    // No wake time, an unreadable one, or a wake before the sleep: unknown, never a made-up span.
    KEEL_CHECK(!bench::resumeFromEventXml("<Data Name='SleepTime'>2026-10-06T23:09:08Z</Data>", woke).known);
    KEEL_CHECK(!bench::resumeFromEventXml("<Data Name='SleepTime'>2026-10-06T23:09:08Z</Data><Data Name='WakeTime'>soon</Data>",
                                          woke).known);
    KEEL_CHECK(!bench::resumeFromEventXml(
                    "<Data Name='SleepTime'>2026-10-07T01:15:40Z</Data><Data Name='WakeTime'>2026-10-06T23:09:08Z</Data>", woke)
                    .known);
}

KEEL_TEST(bench_the_last_resume_is_read_from_the_system_log) {
    // What this machine's log says now. Printed, not asserted: a machine that has not slept since its
    // log began has no event, and a platform other than Windows reads none.
    const Resume resume = bench::lastResume();
    if (resume.known) {
        std::printf("    the machine resumed from a %.0f s sleep %.0f s ago\n", resume.sleptSeconds, resume.secondsAgo);
        KEEL_CHECK(resume.sleptSeconds >= 0.0);
        KEEL_CHECK(resume.secondsAgo > -60.0); // a clock set back a little is not an error
    } else {
        std::printf("    no resume read\n");
    }
}
