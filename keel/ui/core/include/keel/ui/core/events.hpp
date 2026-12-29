#pragma once

#include <keel/ui/paint/geometry.hpp>

#include <cstdint>
#include <span>
#include <string>

// Input events delivered to elements (docs/UI_DESIGN.md §9). Platforms translate native
// messages into these; the Scene routes them. Threads: Control (UI thread).

namespace keel::ui {

struct Modifiers {
    bool shift = false;
    bool control = false;
    bool alt = false;
    bool command = false; ///< the platform's primary shortcut modifier (Ctrl on Windows, Cmd on macOS)

    friend constexpr bool operator==(const Modifiers&, const Modifiers&) noexcept = default;
};

enum class PointerButton : std::uint8_t { None, Primary, Secondary, Middle, Back, Forward };

enum class PointerKind : std::uint8_t {
    Move,
    Down,
    Up,
    Enter,  ///< the pointer started hovering the element
    Leave,  ///< the pointer stopped hovering the element
    Wheel,
    Cancel, ///< the interaction was taken away (capture lost, window deactivated)
};

struct PointerEvent {
    PointerKind kind = PointerKind::Move;
    Point position;      ///< in the receiving element's coordinates
    Point scenePosition; ///< in scene coordinates
    PointerButton button = PointerButton::None;
    std::uint32_t buttonsDown = 0; ///< bit mask of PointerButton values currently held
    Modifiers modifiers;
    float wheelX = 0.0f; ///< Wheel: horizontal steps, positive to the right
    float wheelY = 0.0f; ///< Wheel: vertical steps, positive away from the user (scroll up)
    std::uint32_t clickCount = 0; ///< Down: 1 for a click, 2 for a double click
    double time = 0.0;            ///< seconds, monotonic

    [[nodiscard]] static constexpr std::uint32_t mask(PointerButton b) noexcept {
        return b == PointerButton::None ? 0u : 1u << (static_cast<std::uint32_t>(b) - 1);
    }
    [[nodiscard]] constexpr bool isDown(PointerButton b) const noexcept { return (buttonsDown & mask(b)) != 0; }
};

enum class Key : std::uint16_t {
    Unknown = 0,
    A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    Digit0, Digit1, Digit2, Digit3, Digit4, Digit5, Digit6, Digit7, Digit8, Digit9,
    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
    Enter, Escape, Tab, Backspace, Delete, Insert, Space,
    Left, Right, Up, Down, Home, End, PageUp, PageDown,
    Shift, Control, Alt, Command,
    Minus, Equal, Comma, Period, Slash, Backslash, Semicolon, Quote, BracketLeft, BracketRight, Grave,
    NumpadAdd, NumpadSubtract, NumpadMultiply, NumpadDivide, NumpadDecimal, NumpadEnter,
    Count,
};

enum class KeyKind : std::uint8_t {
    Down, ///< a key went down (repeats while held, with `repeat` set)
    Up,
    Text, ///< a character was typed: `text` holds it in UTF-8
};

struct KeyEvent {
    KeyKind kind = KeyKind::Down;
    Key key = Key::Unknown;
    Modifiers modifiers;
    bool repeat = false;
    char text[8] = {}; ///< Text: one code point in UTF-8, terminated
    double time = 0.0;
};

enum class DropKind : std::uint8_t {
    Over,  ///< a drag carrying files is over the element (its first Over is also its entry)
    Leave, ///< the drag went elsewhere or was cancelled; `paths` is empty
    Drop,  ///< the files were let go over the element
};

/// A drag carrying files from outside the application (docs/UI_DESIGN.md §9). Elements take one
/// by returning true from Element::onDrop for an Over, which makes them the scene's drop target
/// until the drag leaves or is dropped. The paths belong to the platform for the length of the
/// call: an element that keeps them copies them.
struct DropEvent {
    DropKind kind = DropKind::Over;
    Point position;      ///< in the receiving element's coordinates
    Point scenePosition; ///< in scene coordinates
    std::span<const std::string> paths;
    Modifiers modifiers;
    double time = 0.0; ///< seconds, monotonic
};

/// Pointer shapes an element can ask for while hovered.
enum class Cursor : std::uint8_t {
    Arrow,
    Hand,
    IBeam,
    Crosshair,
    ResizeHorizontal,
    ResizeVertical,
    ResizeDiagonalUp,   ///< bottom-left to top-right
    ResizeDiagonalDown, ///< top-left to bottom-right
    Move,
    NotAllowed,
    Hidden,
};

} // namespace keel::ui
