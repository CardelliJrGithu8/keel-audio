#pragma once

#include <keel/events/event.hpp>

#include <cstdint>

// The per-voice identity the modulation engine and the voice engine share (docs/ARCHITECTURE.md
// §4 `mod`, docs/MODULATION.md §2). `voices` fills a VoiceSlot per pool slot from note events;
// `mod` reads it at every control tick to evaluate per-voice sources (velocity, key, pressure,
// expression) and to retrigger envelopes and voice LFOs. Plain data, trivially copyable.

namespace keel::mod {

/// Largest polyphony the per-voice modulation state is sized for.
inline constexpr std::uint32_t kMaxVoices = 64;

struct VoiceSlot {
    bool active = false;   ///< sounding: held or releasing
    bool gate = false;     ///< held (between note on and note off)
    events::NoteId note{}; ///< identity of the note the voice plays
    float velocity = 0.0f; ///< note-on velocity, 0..1
    float releaseVelocity = 0.0f;
    float key = 60.0f;     ///< MIDI key plus tuning, in semitones
    float pressure = 0.0f; ///< latest per-note pressure, 0..1
    float expression[events::kExpressionKindCount] = {1.0f, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f}; ///< latest per-note expression, plain (ExpressionKind order)
    std::uint64_t sequence = 0;  ///< start ordinal, unique over the pool's life
    std::int64_t startTick = 0;  ///< absolute control tick index of the note on
};

} // namespace keel::mod
