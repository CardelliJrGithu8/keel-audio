#pragma once

#include <keel/base/types.hpp>
#include <keel/events/transport.hpp>

#include <cstdint>
#include <type_traits>

// The one event vocabulary products see (ADR-0006). Adapters translate every host and device
// format into these events and back; nothing here depends on a format's headers.
//
// Values carry MIDI 2.0-grade resolution: velocities, pressures and controller values are floats
// in [0, 1] regardless of whether they came from 7-, 14- or 32-bit sources. Tuning is in semitones.
// Note identity follows the union of the formats' semantics: a host id when the host assigns one,
// otherwise key, channel and port, with -1 as the wildcard in every field (NoteId::matches).

namespace keel::events {

using base::Frames;

/// Identity of a note or the addressing of a message to notes.
struct NoteId {
    static constexpr std::int32_t kAny = -1;
    /// Ids at or above this value are assigned by the plugin for notes it generates itself, so
    /// they never collide with host-assigned ids (hosts use non-negative ids below it).
    static constexpr std::int32_t kGeneratedBase = 0x40000000;

    std::int32_t id = kAny;      ///< host-assigned note id, or kAny
    std::int16_t port = kAny;
    std::int16_t channel = kAny; ///< 0..15
    std::int16_t key = kAny;     ///< 0..127

    /// True when this (possibly wildcarded) address selects `note`, which is a concrete note.
    /// Every field that is set here must equal the note's field; a set id must match the note's id.
    [[nodiscard]] constexpr bool matches(const NoteId& note) const noexcept {
        return (id == kAny || id == note.id) && (port == kAny || port == note.port) &&
               (channel == kAny || channel == note.channel) && (key == kAny || key == note.key);
    }

    [[nodiscard]] constexpr bool hasId() const noexcept { return id != kAny; }
    [[nodiscard]] static constexpr bool isGenerated(std::int32_t noteId) noexcept { return noteId >= kGeneratedBase; }

    [[nodiscard]] constexpr bool operator==(const NoteId&) const noexcept = default;
};

enum class EventKind : std::uint8_t {
    NoteOn,
    NoteOff,        ///< release with velocity; the voice enters its release phase
    NoteChoke,      ///< stop immediately (host cut, voice stealing by the host)
    NoteEnd,        ///< plugin → host: the voice for this note has finished
    NoteExpression,
    ParamValue,     ///< a parameter's authoritative value changes (plain domain)
    ParamModulation,///< a plain-domain delta added after mapping (per note when addressed)
    Midi1,          ///< raw MIDI 1.0 message, for controllers and messages the union does not name
    Ump,            ///< raw Universal MIDI Packet
    Sysex,          ///< reference into a side buffer owned by the stream's producer
    Transport,
};

enum class ExpressionKind : std::uint8_t {
    Volume,     ///< linear amplitude factor, 0..4 (1 is unity)
    Pan,        ///< 0 left .. 1 right, 0.5 centre
    Tuning,     ///< semitones, relative to the note's key (-120..120)
    Vibrato,    ///< 0..1
    Expression, ///< 0..1
    Brightness, ///< 0..1
    Pressure,   ///< 0..1
};

inline constexpr std::uint8_t kExpressionKindCount = 7;

struct NoteOn {
    NoteId note{};
    float velocity = 1.0f;   ///< 0..1
    float tuning = 0.0f;     ///< initial detune in semitones
    Frames length = 0;       ///< known duration in frames, 0 when unknown
};

struct NoteOff {
    NoteId note{};
    float velocity = 0.5f;   ///< release velocity, 0..1
};

struct NoteRef {
    NoteId note{};
};

struct NoteExpression {
    NoteId note{};
    ExpressionKind kind = ExpressionKind::Volume;
    double value = 0.0;
};

struct ParamEvent {
    std::uint32_t paramId = 0; ///< params::Id hash
    double value = 0.0;        ///< plain value, or plain delta for modulation
    NoteId note{};             ///< all wildcards for a global event
};

struct Midi1Message {
    std::uint8_t bytes[3] = {0, 0, 0};
    std::uint8_t size = 0;     ///< 1..3
    std::uint16_t port = 0;

    [[nodiscard]] constexpr std::uint8_t status() const noexcept { return bytes[0] & 0xF0u; }
    [[nodiscard]] constexpr std::uint8_t channel() const noexcept { return bytes[0] & 0x0Fu; }
};

struct UmpMessage {
    std::uint32_t words[4] = {0, 0, 0, 0};
    std::uint8_t wordCount = 0; ///< 1..4
    std::uint16_t port = 0;

    [[nodiscard]] constexpr std::uint8_t messageType() const noexcept { return static_cast<std::uint8_t>(words[0] >> 28); }
    [[nodiscard]] constexpr std::uint8_t group() const noexcept { return static_cast<std::uint8_t>((words[0] >> 24) & 0x0Fu); }
};

struct SysexRef {
    std::uint32_t offset = 0;  ///< byte offset into the producer's side buffer
    std::uint32_t size = 0;
    std::uint16_t port = 0;
};

/// One event: a frame offset within the block, a kind, and the payload the kind selects.
///
/// Trivially copyable; the payload union holds only trivially copyable structs. `sequence` is
/// assigned by Stream to keep insertion order among events at the same frame.
struct Event {
    Frames frame = 0;
    EventKind kind = EventKind::NoteOn;
    std::uint32_t sequence = 0;
    union {
        NoteOn noteOn;
        NoteOff noteOff;
        NoteRef noteRef;        ///< NoteChoke, NoteEnd
        NoteExpression expression;
        ParamEvent param;       ///< ParamValue, ParamModulation
        Midi1Message midi1;
        UmpMessage ump;
        SysexRef sysex;
        events::Transport transport;
    };

    constexpr Event() noexcept : noteOn{} {}

    // ---- Factories --------------------------------------------------------------------------------

    [[nodiscard]] static constexpr Event makeNoteOn(Frames frame, NoteId note, float velocity, float tuning = 0.0f,
                                                    Frames length = 0) noexcept {
        Event event;
        event.frame = frame;
        event.kind = EventKind::NoteOn;
        event.noteOn = NoteOn{note, velocity, tuning, length};
        return event;
    }
    [[nodiscard]] static constexpr Event makeNoteOff(Frames frame, NoteId note, float velocity = 0.5f) noexcept {
        Event event;
        event.frame = frame;
        event.kind = EventKind::NoteOff;
        event.noteOff = NoteOff{note, velocity};
        return event;
    }
    [[nodiscard]] static constexpr Event makeNoteChoke(Frames frame, NoteId note) noexcept {
        Event event;
        event.frame = frame;
        event.kind = EventKind::NoteChoke;
        event.noteRef = NoteRef{note};
        return event;
    }
    [[nodiscard]] static constexpr Event makeNoteEnd(Frames frame, NoteId note) noexcept {
        Event event;
        event.frame = frame;
        event.kind = EventKind::NoteEnd;
        event.noteRef = NoteRef{note};
        return event;
    }
    [[nodiscard]] static constexpr Event makeExpression(Frames frame, NoteId note, ExpressionKind kind,
                                                        double value) noexcept {
        Event event;
        event.frame = frame;
        event.kind = EventKind::NoteExpression;
        event.expression = NoteExpression{note, kind, value};
        return event;
    }
    [[nodiscard]] static constexpr Event makeParamValue(Frames frame, std::uint32_t paramId, double value,
                                                        NoteId note = {}) noexcept {
        Event event;
        event.frame = frame;
        event.kind = EventKind::ParamValue;
        event.param = ParamEvent{paramId, value, note};
        return event;
    }
    [[nodiscard]] static constexpr Event makeParamModulation(Frames frame, std::uint32_t paramId, double delta,
                                                             NoteId note = {}) noexcept {
        Event event;
        event.frame = frame;
        event.kind = EventKind::ParamModulation;
        event.param = ParamEvent{paramId, delta, note};
        return event;
    }
    [[nodiscard]] static constexpr Event makeMidi1(Frames frame, std::uint8_t status, std::uint8_t data1,
                                                   std::uint8_t data2, std::uint8_t size, std::uint16_t port = 0) noexcept {
        Event event;
        event.frame = frame;
        event.kind = EventKind::Midi1;
        event.midi1 = Midi1Message{{status, data1, data2}, size, port};
        return event;
    }
    [[nodiscard]] static constexpr Event makeUmp(Frames frame, const UmpMessage& message) noexcept {
        Event event;
        event.frame = frame;
        event.kind = EventKind::Ump;
        event.ump = message;
        return event;
    }
    [[nodiscard]] static constexpr Event makeSysex(Frames frame, std::uint32_t offset, std::uint32_t size,
                                                   std::uint16_t port = 0) noexcept {
        Event event;
        event.frame = frame;
        event.kind = EventKind::Sysex;
        event.sysex = SysexRef{offset, size, port};
        return event;
    }
    [[nodiscard]] static constexpr Event makeTransport(Frames frame, const events::Transport& transport) noexcept {
        Event event;
        event.frame = frame;
        event.kind = EventKind::Transport;
        event.transport = transport;
        return event;
    }

    // ---- Queries -----------------------------------------------------------------------------------

    [[nodiscard]] constexpr bool isNoteEvent() const noexcept {
        return kind == EventKind::NoteOn || kind == EventKind::NoteOff || kind == EventKind::NoteChoke ||
               kind == EventKind::NoteEnd || kind == EventKind::NoteExpression;
    }

    /// The note address of a note event or an addressed parameter event; nullptr otherwise.
    [[nodiscard]] constexpr const NoteId* noteId() const noexcept {
        switch (kind) {
        case EventKind::NoteOn:
            return &noteOn.note;
        case EventKind::NoteOff:
            return &noteOff.note;
        case EventKind::NoteChoke:
        case EventKind::NoteEnd:
            return &noteRef.note;
        case EventKind::NoteExpression:
            return &expression.note;
        case EventKind::ParamValue:
        case EventKind::ParamModulation:
            return &param.note;
        default:
            return nullptr;
        }
    }
};

static_assert(std::is_trivially_copyable_v<Event>);
static_assert(sizeof(Event) <= 112, "Event grew; streams are sized by it");

/// Stable name of a kind for diagnostics.
[[nodiscard]] const char* toString(EventKind kind) noexcept;
[[nodiscard]] const char* toString(ExpressionKind kind) noexcept;

} // namespace keel::events
