#pragma once

#include <keel/base/result.hpp>
#include <keel/ui/paint/geometry.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// The semantic tree (docs/UI_DESIGN.md §9): what assistive technology and automation see, address,
// operate and are told about. Elements describe themselves; the scene collects the descriptions in
// tree order; a SemanticSurface (semantic_surface.hpp) gives a platform bridge stable identities, a
// verb channel and change events, so a bridge in ui/platform needs no module edge beyond ui/core.
// Platform bridges (UIA, NSAccessibility) mirror the result. Threads: Control (UI thread).

namespace keel::ui {

/// "the element itself" rather than one of the rows or entries it paints.
inline constexpr std::uint32_t kNoSemanticItem = 0xffffffffu;

enum class SemanticRole : std::uint8_t {
    None, ///< purely visual: not exposed
    Group,
    Panel,
    Label,
    Button,
    Toggle,
    Slider,
    Knob,
    Meter,
    TextField,
    List,
    ListItem,
    Menu,
    MenuItem,
    Tab,
    ComboBox,
    Separator, ///< a menu divider: exposed so item indices stay dense, never selectable
};

/// A stable handle on one element for as long as it lives. Minted when the element joins a scene
/// and retired when it leaves: the slot is reused, the generation is not, so an identity whose
/// element died resolves to nothing for the rest of the session rather than to whatever took its
/// place. It survives a Scene::semantics() rebuild, a layout, a re-parent, and a plugin host
/// destroying and rebuilding the editor's window while the scene lives on. A bridge keys its
/// provider objects on this and never on an Element*.
struct SemanticId {
    std::uint32_t slot = 0;
    std::uint32_t generation = 0; ///< 0 names no element, so a default-constructed id is invalid

    [[nodiscard]] constexpr bool valid() const noexcept { return generation != 0; }
    /// One 64-bit word, for a UIA runtime id or an NSAccessibility element key.
    [[nodiscard]] constexpr std::uint64_t bits() const noexcept {
        return (static_cast<std::uint64_t>(generation) << 32) | static_cast<std::uint64_t>(slot);
    }
    [[nodiscard]] static constexpr SemanticId fromBits(std::uint64_t value) noexcept {
        return SemanticId{static_cast<std::uint32_t>(value & 0xffffffffu), static_cast<std::uint32_t>(value >> 32)};
    }
    friend constexpr bool operator==(const SemanticId&, const SemanticId&) noexcept = default;
};

/// What an assistive technology may ask of a node. Closed on purpose: each verb is exactly one UI
/// Automation pattern method and one NSAccessibility action, so a bridge translates and never
/// interprets. Increment and Decrement are their own verbs rather than SetValue arithmetic,
/// because a stepped control moves by one of its steps and no bridge can know how large that is.
enum class SemanticAction : std::uint8_t {
    Invoke,    ///< press a button, activate a row
    Toggle,    ///< flip a two-state control
    SetValue,  ///< a range control, to SemanticRequest::value
    Increment, ///< one step up
    Decrement, ///< one step down
    SetText,   ///< a text field, to SemanticRequest::text
    Select,    ///< make this the container's selection
    Expand,    ///< open a dropdown or a disclosure
    Collapse,  ///< close one
    Dismiss,   ///< close a popup, a menu, a sheet
    Reveal,    ///< scroll the element into view; the scene answers it for every element
    Focus,     ///< take the keyboard focus; the scene answers it too
    Count,
};

/// The verbs a node offers, one bit each. Filled by describe(), so role and verbs cannot drift
/// apart into two sources of truth; the scene adds Focus and Reveal, which no widget must declare.
class SemanticActionSet {
public:
    constexpr SemanticActionSet() noexcept = default;

    constexpr SemanticActionSet& add(SemanticAction action) noexcept {
        bits_ |= mask(action);
        return *this;
    }
    constexpr SemanticActionSet& remove(SemanticAction action) noexcept {
        bits_ &= ~mask(action);
        return *this;
    }
    [[nodiscard]] constexpr bool has(SemanticAction action) const noexcept { return (bits_ & mask(action)) != 0u; }
    [[nodiscard]] constexpr bool empty() const noexcept { return bits_ == 0u; }
    [[nodiscard]] constexpr std::uint32_t bits() const noexcept { return bits_; }
    friend constexpr bool operator==(const SemanticActionSet&, const SemanticActionSet&) noexcept = default;

private:
    [[nodiscard]] static constexpr std::uint32_t mask(SemanticAction action) noexcept {
        return 1u << static_cast<std::uint32_t>(action);
    }
    std::uint32_t bits_ = 0; ///< 32 bits, not 16: the verb set will grow and the field is public API
};
static_assert(static_cast<std::uint32_t>(SemanticAction::Count) <= 32u);

/// Codes of base::Domain::Ui reserved for the accessibility channel (1 belongs to ui/gpu, 2 to
/// ui/text, 3 to the platform window).
enum class SemanticError : std::uint32_t {
    NotFound = 40, ///< the identity names no live element in this scene
    Unsupported,   ///< the element does not offer this verb at all
    Refused,       ///< it offers the verb, but not now: disabled, hidden, behind a modal, mid-drag
    Closed,        ///< the surface outlived its scene
};

[[nodiscard]] base::Error semanticError(SemanticError code, const char* message) noexcept;

struct SemanticRequest {
    SemanticAction action = SemanticAction::Invoke;
    /// SetValue: in the node's own advertised minimum..maximum, never an assumed 0..1. Saying it
    /// that way is what lets a range control report real parameter units later without changing
    /// what any bridge already written against this means.
    float value = 0.0f;
    std::string_view text;                ///< SetText; borrowed for the length of the call only
    std::uint32_t item = kNoSemanticItem; ///< which item of a container the verb targets
};

/// A list row or a menu entry: data a container paints, described on demand by index. Items are
/// never Elements and never carry a SemanticId; a bridge addresses one by (container id, index)
/// and re-fetches when the container node's itemEpoch moves.
struct SemanticItem {
    SemanticRole role = SemanticRole::ListItem;
    std::string name;
    std::string value; ///< a row's secondary text
    SemanticActionSet actions;
    Rect bounds; ///< the container's LOCAL coordinates; the surface maps them to the scene
    std::uint32_t index = 0;
    bool enabled = true;
    bool selected = false;
    bool checked = false;
    bool focused = false; ///< the keyboard focus rests on this item rather than on the container
};

struct SemanticNode {
    SemanticRole role = SemanticRole::None;
    std::string name;  ///< accessible name (label text, tooltip)
    std::string value; ///< formatted value for ranges and fields
    float minimum = 0.0f;
    float maximum = 0.0f;
    float current = 0.0f;
    float step = 0.0f; ///< one Increment, in the same units as minimum..maximum; 0 without a range
    /// What one Page Up moves, in the same units, measured where the element stands as step is: in a
    /// parameter's own units that is 0 at the top of the range, where the key moves nothing. 0 also
    /// when the element does not say, and a bridge then advertises ten steps. Every range control
    /// says, because on a stepped one ten steps can be the whole range while its page key moves one
    /// position.
    float largeStep = 0.0f;
    bool hasRange = false;
    bool focusable = false;
    bool focused = false;
    bool enabled = true;
    bool checked = false;
    bool selected = false;       ///< this node is its container's selection
    bool expanded = false;       ///< a dropdown or popup that is open
    bool modal = false;          ///< the root of an open modal scope
    bool inert = false;          ///< outside an open modal scope, and not on its ancestor chain
    bool offscreen = false;      ///< clipped away by an ancestor right now
    bool presentational = false; ///< a control's own text: exposed, but not a stop for a reader
    SemanticActionSet actions;   ///< what perform() will take; describe() fills it
    SemanticId id;
    SemanticId parentId; ///< so one node stands alone, without the tree's indices
    std::uint32_t itemCount = 0; ///< items this node owns, none of them in the tree
    std::uint32_t itemEpoch = 0; ///< moves when the items were replaced
    std::uint32_t selectedItem = kNoSemanticItem;
    std::uint32_t focusedItem = kNoSemanticItem;
    Rect sceneBounds;
    std::uint32_t parent = kNoParent; ///< index into the tree, or kNoParent for the root; a node
                                      ///< fetched on its own leaves this kNoParent (see parentId)
    std::uint32_t depth = 0;          ///< 0 in a node fetched on its own

    static constexpr std::uint32_t kNoParent = 0xffffffffu;
};

struct SemanticTree {
    std::vector<SemanticNode> nodes; ///< pre-order

    void clear() noexcept { nodes.clear(); }
};

enum class SemanticChange : std::uint8_t {
    TreeChanged,      ///< children came or went under `id`; an invalid id means the whole tree
    Removed,          ///< the element behind `id` left; the id will never resolve again
    FocusMoved,       ///< `id` holds the keyboard focus (invalid when nothing does)
    ValueChanged,
    NameChanged,
    StateChanged,     ///< enabled, checked or expanded
    SelectionChanged, ///< a container's selection; `item` says which
    ItemsChanged,     ///< a container's items were replaced; its itemEpoch moved
    BoundsChanged,    ///< raised once on the root after a layout pass, never per element
};

struct SemanticEvent {
    SemanticChange change = SemanticChange::TreeChanged;
    SemanticId id;
    std::uint32_t item = kNoSemanticItem;
    /// The container's itemEpoch at publication, not when a bridge later drains or reads it.
    /// Ignored for itemless events. Zero is a valid initial epoch.
    std::uint32_t itemEpoch = 0;
};

/// Keyboard containment. While a Modal scope is visible and enabled, Tab cycles inside it,
/// Scene::setFocus refuses a target outside it, nothing outside it answers a semantic verb, and
/// the tree marks everything outside it (bar its own ancestors) inert.
enum class FocusScope : std::uint8_t { None, Modal };

} // namespace keel::ui
