#pragma once

// The showcase's card (docs/VISUAL_SYSTEM.md §8): one editor - tabs, three knobs, two switches, a
// button, a slider, a dropdown, a text field, two meters and a list - drawn in any theme, over a
// system's scenery or a concept's ground. keel-visual-showcase renders it for every system, and the
// explorer edits a theme on it (§12). Development only.

#include <keel/ui/core/element.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/dropdown.hpp>
#include <keel/ui/widgets/list_view.hpp>
#include <keel/ui/widgets/meter.hpp>
#include <keel/ui/widgets/tabs.hpp>
#include <keel/ui/widgets/text_field.hpp>
#include <keel/ui/widgets/visual_systems.hpp>

#include <array>
#include <optional>
#include <string>

namespace keel::showcase {

/// Places `e` at `b` in its parent's content box.
void place(ui::Element& e, ui::Rect b);

inline constexpr ui::Size kCard{520.0f, 420.0f};

/// What one card shows: a system's name and scenery, or a generated concept's.
struct CardSpec {
    std::string title;
    std::string note = "same controls, same values, another world";
    const ui::Theme* theme = nullptr;     ///< the card's own theme; null uses the scene's
    std::optional<ui::visual::System> system; ///< its scenery; a concept's own ground otherwise
};

/// The parts of a built card a caller opens, points at, restyles or puts in another state.
struct CardParts {
    ui::Element* root = nullptr; ///< holds the card's theme (Element::setThemeOverride)
    ui::Dropdown* mode = nullptr;
    ui::Button* reset = nullptr;
    ui::Tabs* tabs = nullptr;
    std::array<ui::Knob*, 3> knobs{}; ///< Drive, Tone and Width (bipolar)
    ui::Toggle* active = nullptr;     ///< on
    ui::Toggle* sync = nullptr;       ///< off
    ui::Slider* mix = nullptr;
    ui::Meter* levels = nullptr; ///< the upright pair
    ui::Meter* out = nullptr;    ///< the level pair across the foot
    ui::TextField* name = nullptr;
    ui::ListView* presets = nullptr; ///< a title and seven presets, the first chosen, three rows showing
};

/// The card at `at` in `parent`: the same controls, values and layout every time.
CardParts card(ui::Element& parent, const CardSpec& spec, ui::Point at);

} // namespace keel::showcase
