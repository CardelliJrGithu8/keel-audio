#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>

// Recovery after overload (KR-04 of the Electrical Abstractions work, 2026-12-10; docs/TESTING.md "Measurement
// kit"). A unit is rendered twice on the same signal, once with an overload in it (a burst that drives it out of
// its linear range) and once without, at a level where it is linear: the second render is the linear response.
// Recovery is the time from the overload's end to the frame from which the overloaded render stays within the
// band of the linear one until the render ends. "Stays" is the point: a unit that comes back and then leaves the
// band again - a bias network still discharging, a limiter's release ringing - has not recovered until the last
// time it leaves. The in-band stretch at the end must last at least `holdSeconds`, or the render was too short to
// show recovery at all.

namespace keel::testing::measure {

struct RecoverySettings {
    double sampleRate = 48000.0;
    std::size_t overloadEndFrame = 0;  ///< the first frame after the burst
    double band = 0.01;                ///< within this times the linear response's peak after the burst
    double holdSeconds = 0.05;         ///< the in-band stretch at the end must last at least this long
    double toleranceSeconds = 0.01;    ///< pass when recovery takes no longer than this
};

struct RecoveryReport {
    bool valid = false;                ///< matching renders, the burst's end inside them, a linear response with level
    bool recovered = false;            ///< in band from some frame to the end, for at least the hold
    bool pass = false;                 ///< recovered within the tolerance
    std::size_t recoveryFrames = 0;    ///< from the burst's end to the frame from which it stays in band
    double recoverySeconds = 0.0;
    double linearPeak = 0.0;           ///< the linear response's peak magnitude after the burst
    double bandAbsolute = 0.0;         ///< band x linearPeak: the deviation allowed
    double deviationAtEnd = 0.0;       ///< |overloaded - linear| at the burst's end, over linearPeak
    double worstAfterRecovery = 0.0;   ///< the largest deviation once recovered, over linearPeak
};

/// Measures how long `overloaded` takes after the settings' burst to come back within the band of `linear`.
[[nodiscard]] inline RecoveryReport recoveryTime(std::span<const double> overloaded, std::span<const double> linear,
                                                 const RecoverySettings& settings) {
    RecoveryReport report;
    const std::size_t end = settings.overloadEndFrame;
    if (overloaded.size() != linear.size() || end >= linear.size() || !(settings.sampleRate > 0.0) ||
        !(settings.band > 0.0) || !(settings.holdSeconds >= 0.0)) {
        return report;
    }
    for (std::size_t n = end; n < linear.size(); ++n) {
        report.linearPeak = std::max(report.linearPeak, std::fabs(linear[n]));
    }
    if (!(report.linearPeak > 0.0) || !std::isfinite(report.linearPeak)) {
        return report;
    }
    report.valid = true;
    report.bandAbsolute = settings.band * report.linearPeak;
    report.deviationAtEnd = std::fabs(overloaded[end] - linear[end]) / report.linearPeak;
    // Walk back from the end to the last frame out of band (a non-finite deviation is out of band).
    std::size_t first = linear.size(); // the first frame of the in-band stretch that reaches the end
    for (std::size_t n = linear.size(); n-- > end;) {
        if (!(std::fabs(overloaded[n] - linear[n]) <= report.bandAbsolute)) {
            break;
        }
        first = n;
    }
    const auto hold = static_cast<std::size_t>(std::ceil(settings.holdSeconds * settings.sampleRate));
    if (first == linear.size() || linear.size() - first < std::max<std::size_t>(hold, 1)) {
        return report;
    }
    report.recovered = true;
    report.recoveryFrames = first - end;
    report.recoverySeconds = static_cast<double>(report.recoveryFrames) / settings.sampleRate;
    for (std::size_t n = first; n < linear.size(); ++n) {
        report.worstAfterRecovery = std::max(report.worstAfterRecovery, std::fabs(overloaded[n] - linear[n]) / report.linearPeak);
    }
    report.pass = report.recoverySeconds <= settings.toleranceSeconds;
    return report;
}

} // namespace keel::testing::measure
