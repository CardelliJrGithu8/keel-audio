#pragma once

#include <keel/ui/core/theme.hpp>
#include <keel/ui/paint/painter.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Looks (docs/VISUAL_SYSTEM.md §5): how a family of controls is drawn, kept apart from what the
// controls do. A widget keeps all of its behaviour - value, gestures, keys, semantics, parameter
// binding - and hands a look a description of its state to paint. A theme names the look for each
// family ("look.knob") or for every family ("look.all"); a scene holds the looks a product
// registers (Scene::looks), and the widgets module holds Keel's own (keel/ui/widgets/looks.hpp).
// An element can name its own (Element::setLook). A look that does not paint a family, or a name
// nothing answers to, falls back to the widget's own painting. Threads: Control (UI thread).

namespace keel::ui {

/// The families of controls a look can paint. A text field, a dropdown, a tab, a menu's row, a
/// tooltip and a list's row draw their text themselves; the look paints what the text sits on and
/// what marks it. A popup is the frame a menu, a dropdown's list or a sheet opens in; a list is the
/// box a list, a tree or a table shows its rows in, and a row one of those rows or their titles; a
/// scroll bar is the bar of whatever scrolls. A ground is what an editor stands on: the window
/// behind everything else, under the panel a product marks as its ground (Panel::setGround), where
/// a visual system paints its scenery (docs/VISUAL_SYSTEM.md §16).
enum class LookPart : std::uint8_t { Knob, Slider, Toggle, Button, Panel, Meter, Field, Dropdown, Tab, MenuItem, Tooltip,
                                     Popup, List, Row, Scrollbar, Ground };

/// Everything about a control that changes its picture, and nothing that changes its behaviour.
struct LookState {
    float value = 0.0f;       ///< Knob, Slider: the normalized value; Toggle: the thumb's travel, 0 off to 1 on; Scrollbar: where its thumb ends along its track, 0..1
    float origin = 0.0f;      ///< Knob, Slider: where the value's arc or fill starts (0.5 for a bipolar value); Scrollbar: where its thumb starts
    std::uint32_t steps = 0;  ///< Knob, Slider: the positions of a stepped control; 0 or 1 continuous
    bool vertical = false;    ///< Slider, Meter, Scrollbar
    bool hovered = false;     ///< MenuItem: the highlighted row; Row: the row under the pointer
    bool pressed = false;     ///< Button, Dropdown: held down; Knob, Slider: being dragged; Scrollbar: its thumb held
    bool focused = false;     ///< the focus ring is the widget's own; a look may still answer to focus
    bool enabled = true;
    bool checked = false;     ///< Toggle; Tab: the selected tab; MenuItem: a checked item; Row: the selected row
    bool open = false;        ///< Dropdown: its list is showing
    bool separator = false;   ///< MenuItem: a separator between items, not an item
    bool header = false;      ///< Row: a row of titles - a table's columns', a list's section's - not an item
    std::uint32_t index = 0;  ///< Tab: its place in its strip, from 0; Row: its place in its list
    std::uint32_t count = 0;  ///< Tab: how many tabs share the strip
    ThemeKey tone = 0;        ///< Panel: its background token
    bool border = true;       ///< Panel: whether it draws its edge
    float radius = -1.0f;     ///< Panel: its own corner radius, or -1 for the theme's
    std::span<const float> levels; ///< Meter: each channel's level, 0..1 of its scale
    std::span<const float> peaks;  ///< Meter: each channel's held peak, 0..1
    float over = 1.0f;        ///< Meter: where on the scale a peak counts as over (-0.5 dB)
    std::uint32_t seed = 0;   ///< a stable number per control, for looks drawn by hand: the same wobble every frame
};

/// Paths a look records into, owned by the widget, so a steady-state frame allocates nothing.
struct LookScratch {
    std::array<Path, 4> paths;
};

class Look {
public:
    virtual ~Look() = default;
    /// Whether this look paints `part`. One that does not leaves the widget to its own painting.
    [[nodiscard]] virtual bool paints(LookPart part) const noexcept = 0;
    /// Paints `part` into `box`, the widget's face (a knob's dial, a toggle's switch, a dropdown's
    /// box, a menu's row) or its bounds, in the widget's local coordinates. A dropdown keeps its text
    /// out of the last 32 dips of its box (Dropdown::kChevronWidth + kPadX); its mark goes there. A
    /// tooltip's box is in the scene's coordinates: the scene draws it. A row's box is its band,
    /// short of the scroll bar; a scroll bar's is its track, along which LookState::origin and value
    /// place the thumb the widget takes hold of.
    virtual void paint(Painter& painter, LookPart part, const Rect& box, const LookState& state, const Theme& theme,
                       LookScratch& scratch) const = 0;
    /// How far beyond `box` this look paints - a glow, a cast shadow - in dips. The widget makes it
    /// its ink outset (Element::setInkOutset), so what it paints is repainted with it.
    [[nodiscard]] virtual float reach(LookPart part, const Rect& box, const Theme& theme) const noexcept {
        static_cast<void>(part);
        static_cast<void>(box);
        static_cast<void>(theme);
        return 0.0f;
    }
};

/// Looks by name. A scene holds one for the looks its product registers; they are found before
/// Keel's own of the same name.
class LookLibrary {
public:
    /// Adds or replaces `name`. A null look removes it.
    void add(std::string_view name, std::shared_ptr<const Look> look);
    [[nodiscard]] const Look* find(ThemeKey name) const noexcept;
    [[nodiscard]] const Look* find(std::string_view name) const noexcept { return find(themeKey(name)); }
    [[nodiscard]] std::size_t size() const noexcept { return looks_.size(); }

private:
    struct Named {
        ThemeKey key = 0;
        std::string name;
        std::shared_ptr<const Look> look;
    };
    std::vector<Named> looks_;
};

namespace look {
/// Theme name tokens: which look draws each family. "look.all" covers every family a more
/// specific token does not name.
constexpr ThemeKey kAll = themeKey("look.all");
constexpr ThemeKey kKnob = themeKey("look.knob");
constexpr ThemeKey kSlider = themeKey("look.slider");
constexpr ThemeKey kToggle = themeKey("look.toggle");
constexpr ThemeKey kButton = themeKey("look.button");
constexpr ThemeKey kPanel = themeKey("look.panel");
constexpr ThemeKey kMeter = themeKey("look.meter");
constexpr ThemeKey kField = themeKey("look.field");
constexpr ThemeKey kDropdown = themeKey("look.dropdown");
constexpr ThemeKey kTab = themeKey("look.tab");
constexpr ThemeKey kMenu = themeKey("look.menu"); ///< a menu's rows (LookPart::MenuItem)
constexpr ThemeKey kTooltip = themeKey("look.tooltip");
constexpr ThemeKey kPopup = themeKey("look.popup");
constexpr ThemeKey kList = themeKey("look.list"); ///< a list's box and its rows (LookPart::List, LookPart::Row)
constexpr ThemeKey kScrollbar = themeKey("look.scrollbar");
/// An editor's ground (LookPart::Ground). "look.all" does not cover it: a look paints a ground only
/// where a theme names it here, and a ground no look paints is painted as any other panel.
constexpr ThemeKey kGround = themeKey("look.ground");

[[nodiscard]] constexpr ThemeKey tokenFor(LookPart part) noexcept {
    switch (part) {
    case LookPart::Knob:
        return kKnob;
    case LookPart::Slider:
        return kSlider;
    case LookPart::Toggle:
        return kToggle;
    case LookPart::Button:
        return kButton;
    case LookPart::Panel:
        return kPanel;
    case LookPart::Meter:
        return kMeter;
    case LookPart::Field:
        return kField;
    case LookPart::Dropdown:
        return kDropdown;
    case LookPart::Tab:
        return kTab;
    case LookPart::MenuItem:
        return kMenu;
    case LookPart::Tooltip:
        return kTooltip;
    case LookPart::Popup:
        return kPopup;
    case LookPart::List:
    case LookPart::Row:
        return kList;
    case LookPart::Scrollbar:
        return kScrollbar;
    case LookPart::Ground:
        return kGround;
    }
    return kAll;
}

/// Keel's own looks by name, for what no widget draws: the scene's tooltip is painted by core,
/// which cannot know the widgets module. The widgets module registers its looks here the first time
/// it resolves one (keel/ui/widgets/looks.hpp). A registration names the look for the process and
/// is never undone; a name registered again takes the newer look. Threads: any; the table is
/// lock-free and holds a few entries.
void registerBuiltin(ThemeKey name, const Look* look) noexcept;
/// The built-in look registered under `name`, or null.
[[nodiscard]] const Look* builtin(ThemeKey name) noexcept;

/// The look `theme` names for `part` in the scene's own ink: its "look.<part>", then "look.all",
/// each looked up in `library` and then among the built-ins. Null when none answers.
[[nodiscard]] const Look* resolve(const Theme& theme, const LookLibrary& library, LookPart part) noexcept;
} // namespace look

} // namespace keel::ui
