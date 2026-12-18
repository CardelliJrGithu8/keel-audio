#pragma once

#include <string_view>

// When the machine last resumed from sleep, for the runner's header (backlog row 102, UnReal Reverb's ask
// of 2026-09-21 and 2026-09-23): their rows were taken 48 minutes after a four-hour battery sleep, none of
// them across it, with the spsc canary at 3.4 ns - the machine catching up, not contention - and nothing
// in the runner's output could say so. `scripts/four_legs.ps1` reads the same record for a gate's legs.

namespace keel::bench {

struct Resume {
    bool known = false;        ///< a resume was found and both of its times were read
    double sleptSeconds = 0.0; ///< how long the machine was down, the whole episode
    double secondsAgo = 0.0;   ///< how long ago it came back
};

/// The newest resume from sleep. On Windows, the System log's Power-Troubleshooter event 1, written
/// once on resume and carrying the whole episode's Sleep Time and Wake Time: not Kernel-Power 42/107,
/// whose pairs include momentary wakes inside a long sleep (a fourteen-second pair inside a four-hour
/// standby, UnReal Reverb's correction of 2026-09-21). Unknown on other platforms, when the log holds
/// none, or when it cannot be read. Non-realtime: it queries the event log and allocates.
[[nodiscard]] Resume lastResume();

/// The reading half of lastResume(), for tests: the episode in one such event's XML (the
/// `<Data Name='SleepTime'>` and `<Data Name='WakeTime'>` elements, ISO 8601 in UTC), measured
/// against `nowUtcSeconds`, seconds since 1970-01-01 UTC. Unknown when either time is missing or
/// malformed, or when the wake comes before the sleep.
[[nodiscard]] Resume resumeFromEventXml(std::string_view xml, double nowUtcSeconds) noexcept;

/// Seconds since 1970-01-01 UTC of an ISO 8601 UTC time ("2026-10-07T01:15:40.8380962Z"), or a
/// negative number when it is not one. Public for its test.
[[nodiscard]] double utcSecondsFromIso(std::string_view text) noexcept;

} // namespace keel::bench
