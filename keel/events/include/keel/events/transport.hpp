#pragma once

#include <keel/base/types.hpp>

#include <cstdint>

// Host transport at frame 0 of a block (docs/ARCHITECTURE.md §4 `events`, ADR-0006). Distinct from
// the framework's own absolute position, which always advances by the block length: a host may
// loop, jump or stop while processing continues.

namespace keel::events {

struct TimeSignature {
    std::int16_t numerator = 4;
    std::int16_t denominator = 4;
};

struct Transport {
    bool hasTempo = false;
    bool hasTimeSignature = false;
    /// `samplePosition` and `secondsPosition` are meaningful: the host has a time line. It says nothing
    /// about the musical fields, because a host can have a time line and no tempo map at all - VST3 always
    /// has the sample position, and CLAP sets this for a seconds-only time line.
    bool hasPosition = false;
    /// `ppqPosition` is meaningful (VST3 `kProjectTimeMusicValid`, CLAP's beats time line). Without it ppq
    /// is 0, which a reader cannot otherwise tell from the downbeat at the start of a song: asked for by
    /// Velocity Magnet 2026-09-27, whose tempo lock would have placed everything at ppq 0 on a host with
    /// no musical time line and had no way to know.
    bool hasMusicalPosition = false;
    /// `barStartPpq` is meaningful (VST3 `kBarPositionValid`; in CLAP the bar start comes with the beats
    /// time line, so it follows `hasMusicalPosition` there). VST3 states the two separately, and a host
    /// may give quarter notes without saying where the bar began.
    bool hasBarPosition = false;
    bool hasLoop = false;         ///< loopStartPpq and loopEndPpq are meaningful
    bool playing = false;
    bool recording = false;
    bool looping = false;
    bool preroll = false;         ///< the host is rendering ahead of the play head
    double bpm = 120.0;
    TimeSignature timeSignature{};
    /// Quarter notes at frame 0 of the block, when `hasMusicalPosition`. Which instant of the music that
    /// frame is under a host's delay compensation - the moment the input was played, or the moment the
    /// output will be heard - is NOT VERIFIED: it takes a measurement in a real host with a plug-in that
    /// reports latency, and no such measurement has been made. Do not assume a sign for it.
    double ppqPosition = 0.0;
    double barStartPpq = 0.0;     ///< quarter notes where the current bar began, when `hasBarPosition`
    double loopStartPpq = 0.0;
    double loopEndPpq = 0.0;
    base::SamplePosition samplePosition = 0; ///< host time line position of frame 0
    double secondsPosition = 0.0; ///< host time line position in seconds, when hasPosition

    /// Quarter notes per frame at the current tempo (0 without tempo).
    [[nodiscard]] constexpr double ppqPerFrame(double sampleRate) const noexcept {
        return (hasTempo && sampleRate > 0.0) ? bpm / (60.0 * sampleRate) : 0.0;
    }
};

} // namespace keel::events
