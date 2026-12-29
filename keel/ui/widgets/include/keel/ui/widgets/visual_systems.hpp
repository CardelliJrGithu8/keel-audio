#pragma once

#include <keel/ui/core/theme.hpp>
#include <keel/ui/paint/color_vision.hpp>
#include <keel/ui/paint/painter.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// Visual systems (docs/VISUAL_SYSTEM.md §7): complete, coherent looks for a whole editor, each a
// Theme. A system is a visual::Design (a palette and a style, composed into tokens by
// visual::compose) with the parametric look's parts and proportions, its light and shadow, and
// its typography's treatment on top. Each is a starting point a product copies and changes,
// token by token, in code or in a theme's JSON, not a fixed skin: the same knob is a machined
// dial, a neon ring or a hand-drawn circle because of the tokens alone.
//
// The scenery is what an editor in the system sits on. A product draws its own artwork there; the
// scenery here is what the showcase and a quick prototype use, so that glass has something to
// frost and light something to fall on. Threads: Control (UI thread).

namespace keel::ui::visual {

enum class System : std::uint8_t {
    Classic,     ///< Keel's dark theme as it was: no look named, every widget painting itself
    Studio,      ///< bright and clean: white, one bold accent, soft elevation
    Neon,        ///< luminous tubes on near-black: light where it matters, darkness everywhere else
    Phosphor,    ///< glow-in-the-dark: luminous markings on a black instrument
    Ultraviolet, ///< blacklight: fluorescent discs and dots against deep violet
    Glass,       ///< frosted panes over colour
    Holographic, ///< iridescent glass, chromatic halos
    Laboratory,  ///< a retro analogue laboratory instrument: cream panels, bakelite dials, printed scales
    Digital,     ///< an early digital instrument: LED rings, segment bars, membrane keys, a grid
    Industrial,  ///< machinery: hex nuts, bold ticks, brushed steel, hazard yellow
    Brut,        ///< Art Brut: raw paper, crude paint, ink drawn by hand
    Street,      ///< street art: concrete, spray colour, stickers
    Psychedelic, ///< swirling colour fields and glowing dots
    Organic,     ///< bio-organic: membranes, spores, soft rubber
    Luxury,      ///< minimal luxury: black, machined steel, hairline gold, space
    Toy,         ///< a toy: primary colours, rubber, chunky shapes, hard shadows
    Blueprint,   ///< a technical drawing: white line on blue, needles and scales
    Surreal,     ///< controls floating over a dusk, casting long shadows
    Count
};

[[nodiscard]] std::string_view systemName(System system) noexcept;
/// The system's id: lower case, stable across versions, what a person's choice of appearance keeps
/// ("toy", "brut") and what the scenery look reads (kScenery).
[[nodiscard]] std::string_view systemId(System system) noexcept;
/// The system with `id`, or none.
[[nodiscard]] std::optional<System> systemWithId(std::string_view id) noexcept;
/// The system's theme: every token Keel's widgets read, the look they are drawn with, and what an
/// editor's ground shows (kSceneryLook): every system but Classic stands on its scenery.
[[nodiscard]] Theme systemTheme(System system);
/// The scenery the system's editor sits on, over `bounds`.
void paintScenery(Painter& painter, const Rect& bounds, System system);

/// The look that paints a visual system's scenery as an editor's ground (LookPart::Ground,
/// Panel::setGround; docs/VISUAL_SYSTEM.md §16). Every system but Classic names it on "look.ground".
/// It paints the scenery of the system kScenery names, then lays the veil over it: kVeil at
/// kVeilAmount, the least that keeps words, secondary text included, at 4.5:1 and a lit part at
/// 3:1 on every pixel, for every kind of eyes. With no scenery named, or an id no system has, it
/// paints the ground flat in the panel's colour.
inline constexpr std::string_view kSceneryLook = "keel.scenery";
/// Which system's scenery: a system's id (systemId).
constexpr ThemeKey kScenery = themeKey("look.ground.scenery");
/// The veil's colour, falling back to the background.
constexpr ThemeKey kVeil = themeKey("color.look.veil");
/// How much of the veil is laid over the scenery: 0..1 (0).
constexpr ThemeKey kVeilAmount = themeKey("metric.look.veil");

/// Every token `theme` holds that Keel knows by name - the framework's, the design layer's visual tokens, the
/// looks' - as theme JSON that Theme::mergeJson reads back: a system to copy into a product, or a
/// file to edit while an editor watches it (keel-visual-showcase --live).
[[nodiscard]] std::string themeJson(const Theme& theme);

/// Only what `theme` changes from `base`, in themeJson's form: each token Keel knows by name that
/// `base` does not hold or holds with another value as written. Merged onto `base`
/// (Theme::mergeJson), it gives back everything themeJson writes of `theme`. It is how a product
/// keeps its departures from a system, and what the explorer saves as changes
/// (docs/VISUAL_SYSTEM.md §12). A token `base` holds and `theme` does not cannot be written.
[[nodiscard]] std::string themeJsonChanges(const Theme& base, const Theme& theme);

/// Whether Keel knows `key` by name: every token themeJson writes - the framework's, the design layer's visual
/// tokens, the looks' inks, metrics and parts. A token a product adds for itself is not. What a
/// visual system keeps to itself when a product's theme fills it in (visualSystemChoices).
[[nodiscard]] bool isKeelToken(ThemeKey key) noexcept;

/// How far apart the colours stand that the parametric look draws one on another, where the
/// one must be seen against the other (docs/VISUAL_SYSTEM.md §9). They are read through the same
/// token resolution the look paints with, and composited as it draws them: the panel over the
/// background, glass at its opacity, a translucent cap over the panel. They are nominal, taken from
/// flat colours before textures, light and shading, and as WCAG 2 defines contrast, for the eyes
/// that see each pair closest: typical vision and each of the three dichromacies (§13).
struct LookContrast {
    double text = 0.0;      ///< label text on the panel
    double muted = 0.0;     ///< secondary text on the panel
    double lit = 0.0;       ///< the lit colour (value arcs, fills, a switch that is on) on the panel
    double value = 0.0;     ///< the lit part of a scale, track or switch against its unlit part
    bool pointer = true;    ///< the knob has a pointer; without one, its scale alone shows the value
    double indicator = 0.0; ///< the pointer against what it is drawn on: its cap, or the panel (0 without one)
    double button = 0.0;    ///< a button's label on its face
    double meter = 0.0;     ///< the worst of a meter's lit colours against its unlit part
    bool showsValue = true; ///< the knob shows its value: a pointer, or a scale lit up to it
    double field = 0.0;       ///< a text field's or a dropdown's text on its face
    double placeholder = 0.0; ///< a field's placeholder, secondary text, on its face
    double tab = 0.0;         ///< the selected tab's title on its face
    double tabIdle = 0.0;     ///< an unselected tab's title, secondary text, on its face
    double highlight = 0.0;   ///< a menu's highlighted row's and a list's selected row's text on its highlight
    double tooltip = 0.0;     ///< a tooltip's text on its face
    /// How different the selected tab looks from an idle one where the look marks it - its face, its
    /// lit bar, its edge - as a CIEDE2000 difference, not a ratio (§13).
    double tabShows = 0.0;
    /// How different a menu's highlighted row and a list's selected row look from the rows around
    /// them - the fill, the lit bar or outline - as a CIEDE2000 difference (§13).
    double highlightShows = 0.0;
    double popup = 0.0;      ///< a menu's text on the face of the popup it opens in (§14)
    double popupMuted = 0.0; ///< its secondary text there: details, shortcuts, items that are off
    double row = 0.0;        ///< a list's, a tree's or a table's text on its rows, striped or not
    double rowMuted = 0.0;   ///< their secondary text there, and their titles on theirs
    double scrollbar = 0.0;  ///< a scroll bar's thumb against what it lies on: its groove, a list, a popup, the panel
};
[[nodiscard]] LookContrast lookContrast(const Theme& theme);
/// The same pairs as someone with `vision` alone sees them (color_vision.hpp).
[[nodiscard]] LookContrast lookContrast(const Theme& theme, ColorVision vision);

/// The contrast a theme must reach, for everyone: typical vision and each of the three dichromacies
/// (docs/VISUAL_SYSTEM.md §13). The defaults are the rule generated systems keep: WCAG 2's 7:1 for
/// text, 4.5:1 for secondary text and for the words on a control (a button's label, a field's text,
/// a tab's title, a highlighted menu row, a menu's rows on their popup, a list's rows, a tooltip),
/// and 3:1, its figure for the graphics a user needs to see a state, for everything that shows a
/// value or a place (a scroll bar's thumb).
struct ReadabilityRule {
    double text = 7.0;
    double muted = 4.5;
    double button = 4.5;
    double graphics = 3.0;
    /// How different a selected tab and a highlighted menu row must look from what is not, as a
    /// CIEDE2000 difference: 10 is plainly another colour, whether by light or by hue (§13).
    double shows = 10.0;
};
/// WCAG 2's level AA throughout: 4.5:1 for all text, 3:1 for graphics. Every one of the eighteen
/// systems meets it (`ui_visual_systems_meet_wcag_aa`).
inline constexpr ReadabilityRule kWcagAA{4.5, 4.5, 4.5, 3.0};
[[nodiscard]] bool meets(const LookContrast& contrast, const ReadabilityRule& rule = {}) noexcept;

/// `theme` with the colours that fall short of `rule` moved, each toward white or black and no
/// further than it must. That covers text on the panel (the panel deepens or pales first if it
/// leaves no room), the lit colour on the panel, the pointer on its cap, the lit part against the
/// unlit, a button's label on its face, a meter's colours on their cells, a menu's words on its
/// popup and a list's on its rows, and a scroll bar's thumb, each as the eyes that see it closest
/// see it. What already reaches the rule is left exactly as it was. This is for themes a user edits
/// and ones a generator makes: a designed system is better fixed by its designer.
[[nodiscard]] Theme readable(Theme theme, const ReadabilityRule& rule = {});

/// A product's own colour - a section's tint, a display's ink, words in a colour of its own - held to
/// `ratio` on the grounds `theme` paints: the editor's ground (its background under the veil a
/// visual system lays over its scenery, kVeil) and its panels' face, for every kind of eyes
/// (docs/VISUAL_SYSTEM.md §16). The colour moves toward the theme's text colour, a hundredth of the
/// way at a time and no further than it must, so a tint stays a tint; one that already holds comes
/// back as it was. 3:1 for what shows a state or a shape, 4.5:1 for words. The grounds are read
/// flat, as lookContrast reads them; the scenery's pixels are held by the veil (§16).
[[nodiscard]] Color readableInk(Color ink, const Theme& theme, double ratio);

/// What a high-contrast appearance keeps: WCAG's AAA figure, 7:1, for every word, secondary text
/// included, and 4.5:1 for everything that shows a state.
inline constexpr ReadabilityRule kHighContrast{7.0, 7.0, 7.0, 4.5};

/// How far a high-contrast theme keeps secondary text from its text. Secondary text is also what a
/// disabled control's words and a field's placeholder are drawn in, and once both are held to 7:1
/// they must still not pass for enabled words or typed ones. Keel's own dark theme keeps the two
/// 2.1:1 apart.
inline constexpr double kHighContrastApart = 2.0;

/// `theme` for someone who needs more contrast than it gives (docs/VISUAL_SYSTEM.md §11). Its hues
/// and its look's shapes stay; what stands behind words and cannot be read flat goes (textures,
/// glass, glows, sheen). Its text goes to white or black, whichever side it was on; its secondary
/// text is held to 7:1 on every ground it sits on and kHighContrastApart from the text; what shows
/// a state is held to 4.5:1; outlines stand at 3:1 and the focus ring at 4.5:1, drawn wider. It
/// holds the pairs Keel's widgets draw with or without a look, so a product that paints its own
/// widgets from theme tokens gets them too; its own tokens are its own to hold.
[[nodiscard]] Theme highContrast(Theme theme);

/// A generated visual system (docs/VISUAL_SYSTEM.md §9): a design exploration, not chaos. The
/// parts come from one coherent material family, with now and then a single part borrowed from
/// another. The palette is built on a colour scheme; light goes with dark grounds and cast shadows
/// with light ones. Then the colours are moved, each toward white or black, until the theme meets
/// the ReadabilityRule, and the result is named and described the way a designer would pitch it.
struct Concept {
    std::string name;        ///< "Radioactive Laboratory"
    std::string description; ///< one line per aspect: palette, material, knobs, faders, switches, tabs, lists, meters, panel, type
    Theme theme;
};
/// The same seed gives the same concept, and every concept meets the ReadabilityRule.
[[nodiscard]] Concept generateSystem(std::uint32_t seed);

} // namespace keel::ui::visual
