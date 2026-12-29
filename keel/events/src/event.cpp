#include <keel/events/event.hpp>

namespace keel::events {

const char* toString(EventKind kind) noexcept {
    switch (kind) {
    case EventKind::NoteOn:
        return "note-on";
    case EventKind::NoteOff:
        return "note-off";
    case EventKind::NoteChoke:
        return "note-choke";
    case EventKind::NoteEnd:
        return "note-end";
    case EventKind::NoteExpression:
        return "note-expression";
    case EventKind::ParamValue:
        return "param-value";
    case EventKind::ParamModulation:
        return "param-modulation";
    case EventKind::Midi1:
        return "midi1";
    case EventKind::Ump:
        return "ump";
    case EventKind::Sysex:
        return "sysex";
    case EventKind::Transport:
        return "transport";
    }
    return "unknown";
}

const char* toString(ExpressionKind kind) noexcept {
    switch (kind) {
    case ExpressionKind::Volume:
        return "volume";
    case ExpressionKind::Pan:
        return "pan";
    case ExpressionKind::Tuning:
        return "tuning";
    case ExpressionKind::Vibrato:
        return "vibrato";
    case ExpressionKind::Expression:
        return "expression";
    case ExpressionKind::Brightness:
        return "brightness";
    case ExpressionKind::Pressure:
        return "pressure";
    }
    return "unknown";
}

} // namespace keel::events
