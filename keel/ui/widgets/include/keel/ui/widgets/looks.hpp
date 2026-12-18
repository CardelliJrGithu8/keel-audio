#pragma once

#include <keel/ui/core/element.hpp>
#include <keel/ui/core/look.hpp>

#include <span>
#include <string_view>

// Keel's own looks, and how a widget finds the look it is drawn with (docs/VISUAL_SYSTEM.md §5,
// and §14 for popups, lists and scroll bars).
//
// The one Keel ships is the parametric look: every family of controls built from named parts and
// proportions a theme sets. A knob is a cap, an indicator and a scale, each chosen by name, sized
// by metrics, lit or shaded by the light and shadow metrics, and coloured by colour tokens that
// fall back to the theme's general ones. Because every choice is a token, a look is data: it
// travels in a theme's JSON, a subtree can override it, and the Theme Explorer can edit it. A
// machined-aluminium knob with a printed scale, a glowing neon ring and a hand-drawn circle are
// the same knob with different tokens, and its value, gestures, keys, semantics and parameter
// binding do not change at all. Threads: Control (UI thread).

namespace keel::ui {

/// The look `element` is drawn with for `part`: the element's own name (Element::setLook), then
/// its theme's "look.<part>", then "look.all"; each looked up in the scene's library and then among
/// Keel's own. Null when none answers, and the widget paints itself as it always has.
[[nodiscard]] const Look* resolveLook(const Element& element, LookPart part) noexcept;

/// Keel's own looks by name; null for any other name.
[[nodiscard]] const Look* builtinLook(ThemeKey name) noexcept;

namespace look {

/// The parametric look's name: set it on "look.all" (or one family's token) to use it.
inline constexpr std::string_view kParametric = "keel.parametric";

/// Its parts: name tokens, each naming one of the choices listed (the first is the default).
namespace part {
/// flat | dome | machined | soft | glass | disc | fluted | sketch | polygon | none
constexpr ThemeKey kKnobCap = themeKey("look.knob.cap");
/// line | dot | notch | needle | glow | none
constexpr ThemeKey kKnobIndicator = themeKey("look.knob.indicator");
/// arc | segments | dots | ticks | ring | none
constexpr ThemeKey kKnobScale = themeKey("look.knob.scale");
/// line | groove | rail | segments | fill
constexpr ThemeKey kSliderTrack = themeKey("look.slider.track");
/// disc | cap | bar | glow | none
constexpr ThemeKey kSliderThumb = themeKey("look.slider.thumb");
/// pill | rocker | lever | lamp | slide
constexpr ThemeKey kToggleShape = themeKey("look.toggle.shape");
/// flat | raised | pill | outline | glass | key | sticker | sketch
constexpr ThemeKey kButtonShape = themeKey("look.button.shape");
/// flat | gradient | glass | brushed | paper | grid | scanlines | noise | cells | dots | hatch
constexpr ThemeKey kPanelSurface = themeKey("look.panel.surface");
/// line | double | bevel | glow | rough | none
constexpr ThemeKey kPanelEdge = themeKey("look.panel.edge");
/// bar | segments | dots
constexpr ThemeKey kMeterStyle = themeKey("look.meter.style");
/// box | underline | inset | pill | glass | sketch: a text field's box, and a dropdown's, a list's
/// and a table's
constexpr ThemeKey kFieldShape = themeKey("look.field.shape");
/// chevron | triangle | arrows: what a dropdown shows it opens with
constexpr ThemeKey kDropdownMark = themeKey("look.dropdown.mark");
/// underline | pill | box | folder | segmented
constexpr ThemeKey kTabStyle = themeKey("look.tab.style");
/// fill | bar | outline: a menu's highlighted row, and a list's selected one
constexpr ThemeKey kMenuHighlight = themeKey("look.menu.highlight");
/// tick | dot | bar: a menu's checked row
constexpr ThemeKey kMenuCheck = themeKey("look.menu.check");
/// box | pill | glass | sketch | card
constexpr ThemeKey kTooltipShape = themeKey("look.tooltip.shape");
/// panel | card | glass | outline | sketch: the frame a menu, a dropdown's list or a sheet opens in
constexpr ThemeKey kPopupFrame = themeKey("look.popup.frame");
/// plain | stripes | rules: how a list's, a tree's or a table's rows are told apart
constexpr ThemeKey kListRows = themeKey("look.list.rows");
/// rule | band | plain: a table's column titles, and a list's section titles
constexpr ThemeKey kListHeader = themeKey("look.list.header");
/// overlay | groove | glow | rail | sketch: the bar of whatever scrolls
constexpr ThemeKey kScrollbarStyle = themeKey("look.scrollbar.style");
} // namespace part

/// Its proportions, light and material: metric tokens, each with the default and range given.
namespace metric {
constexpr ThemeKey kLight = themeKey("metric.look.light");               ///< 0..1 (0): how brightly lit parts glow
constexpr ThemeKey kGlowRadius = themeKey("metric.look.glowRadius");     ///< dips (4): the glow's sigma
constexpr ThemeKey kShadow = themeKey("metric.look.shadow");             ///< 0..1 (0): how dark cast shadows are
constexpr ThemeKey kShadowRadius = themeKey("metric.look.shadowRadius"); ///< dips (4): a cast shadow's sigma
constexpr ThemeKey kShadowOffset = themeKey("metric.look.shadowOffset"); ///< dips (2): how far below it falls
constexpr ThemeKey kSheen = themeKey("metric.look.sheen");               ///< 0..1 (0.5): specular light on curved and polished parts
constexpr ThemeKey kCapSize = themeKey("metric.look.capSize");           ///< 0.3..0.95 (0.72): a knob cap's radius over the dial's
constexpr ThemeKey kScaleWidth = themeKey("metric.look.scaleWidth");     ///< dips (3): a knob scale's or slider track's width
constexpr ThemeKey kSegments = themeKey("metric.look.segments");         ///< 3..64 (21): segments, dots or ticks in a scale
constexpr ThemeKey kRoughness = themeKey("metric.look.roughness");       ///< 0..1 (0.5): how far hand-drawn lines wander
constexpr ThemeKey kTexture = themeKey("metric.look.texture");           ///< 0..1 (0.5): a surface pattern's strength
constexpr ThemeKey kTexturePeriod = themeKey("metric.look.texturePeriod"); ///< dips (per surface): a pattern's period
constexpr ThemeKey kFrost = themeKey("metric.look.frost");               ///< dips (10): a glass surface's blur
constexpr ThemeKey kTilt = themeKey("metric.look.tilt");                 ///< radians (0.03): how far a sticker leans
} // namespace metric

/// Its colours: colour tokens, each falling back to the general token named.
namespace ink {
constexpr ThemeKey kCap = themeKey("color.look.cap");         ///< a knob's cap, a thumb, a lever: surfaceRaised
constexpr ThemeKey kKey = themeKey("color.look.key");         ///< a button's face, under its label: surfaceRaised
constexpr ThemeKey kPointer = themeKey("color.look.pointer"); ///< a knob's indicator, drawn on its cap: mark
constexpr ThemeKey kEdge = themeKey("color.look.edge");       ///< their outline: border
constexpr ThemeKey kLit = themeKey("color.look.lit");         ///< a value, a lamp, a lit segment: accent
constexpr ThemeKey kUnlit = themeKey("color.look.unlit");     ///< what is not lit: track
constexpr ThemeKey kMark = themeKey("color.look.mark");       ///< pointers, ticks, drawn lines: text
constexpr ThemeKey kGlow = themeKey("color.look.glow");       ///< the glow of lit parts: lit
constexpr ThemeKey kPattern = themeKey("color.look.pattern"); ///< a surface pattern's ink: border
constexpr ThemeKey kWell = themeKey("color.look.well");       ///< a text field's, a dropdown's and a list's face, under their text: track
constexpr ThemeKey kHighlight = themeKey("color.look.highlight"); ///< a menu's highlighted row and a list's selected one, under its text: selection
constexpr ThemeKey kTip = themeKey("color.look.tip");         ///< a tooltip's face, under its text: surfaceRaised
constexpr ThemeKey kPopup = themeKey("color.look.popup");     ///< a popup's face, under a menu's rows (a panel frame's is the panel's): surfaceRaised
constexpr ThemeKey kThumb = themeKey("color.look.thumb");     ///< a scroll bar's thumb: lit in a groove or glowing, else mark
} // namespace ink

/// The parametric look's vocabulary as data, for a tool that offers it to a person (the explorer,
/// docs/VISUAL_SYSTEM.md §12) and for tests that walk it. These are the tables the look itself
/// reads a theme with, so nothing listed here can drift from what it draws.
struct PartVocabulary {
    ThemeKey token;
    std::string_view name;  ///< the token as theme JSON's "names" spells it: "look.knob.cap"
    std::string_view label; ///< what a person calls it: "Knob cap"
    LookPart family;        ///< the family of controls it belongs to
    std::span<const std::string_view> choices; ///< in order; the first is the default
};
/// A metric the look reads, with the range it clamps it to and what it uses when a theme sets none.
struct MetricVocabulary {
    ThemeKey token;
    std::string_view name;  ///< as theme JSON's "metrics" spells it: "look.light"
    std::string_view label;
    float minimum;
    float maximum;
    float fallback;
    bool whole;             ///< read as a whole number
};
/// One of the look's inks, and the colour token it is drawn in when a theme sets none.
struct InkVocabulary {
    ThemeKey token;
    std::string_view name;  ///< as theme JSON's "colors" spells it: "look.cap"
    std::string_view label;
    ThemeKey fallsBackTo;   ///< the pointer's depends on its shape and the thumb's on its bar: effectiveInk() knows
};
[[nodiscard]] std::span<const PartVocabulary> partVocabulary() noexcept;
[[nodiscard]] std::span<const MetricVocabulary> metricVocabulary() noexcept;
[[nodiscard]] std::span<const InkVocabulary> inkVocabulary() noexcept;
/// The colour the parametric look draws `ink` in under `theme`: the ink's own token, or what it
/// falls back to. Any other key is read from the theme as it is.
[[nodiscard]] Color effectiveInk(const Theme& theme, ThemeKey ink);

} // namespace look

} // namespace keel::ui
