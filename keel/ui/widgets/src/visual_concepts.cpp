// A theme as JSON, how far apart the parametric look's colours stand, and generated visual systems
// (docs/VISUAL_SYSTEM.md §9).

#include <keel/ui/widgets/visual_systems.hpp>

#include <keel/ui/core/visual_design.hpp>
#include <keel/ui/widgets/looks.hpp>
#include <keel/ui/widgets/artwork.hpp>

#include "parametric_look.hpp"
#include "visual_builder.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>
#include <string>
#include <utility>

namespace keel::ui::visual {

namespace {

// ---- the tokens Keel knows by name ------------------------------------------------------------

constexpr std::array<const char*, 45> kColourNames{
    "background", "surface",   "surfaceRaised", "border",       "text",       "textMuted",   "accent",       "accentText",
    "hover",      "pressed",   "focus",         "track",        "meterLow",   "meterMid",    "meterHigh",    "meterPeak",
    "selection",  "scrim",     "shadow",        "bevelLight",   "bevelDark",  "specular",    "accentSecondary", "accentTertiary",
    "textDisabled", "modulation", "automation", "warning",      "error",      "success",     "look.cap",     "look.key",
    "look.pointer", "look.edge", "look.lit",    "look.unlit",   "look.mark",  "look.glow",   "look.pattern", "look.well",
    "look.highlight", "look.tip", "look.popup", "look.thumb",   "look.veil"};

constexpr std::array<const char*, 39> kMetricNames{
    "radius",           "border",            "spacing",          "controlHeight",     "focusRing",       "depth",
    "tooltipWidth",     "trackOutline",      "look.light",       "look.glowRadius",   "look.shadow",     "look.shadowRadius", "look.shadowOffset",
    "look.sheen",       "look.capSize",      "look.scaleWidth",  "look.segments",     "look.roughness",  "look.texture",
    "look.texturePeriod", "look.frost",      "look.tilt",        "visual.enabled",    "visual.material", "visual.dial",
    "visual.motif",     "visual.texture",    "visual.opacity",   "visual.glow",       "visual.glowRadius", "visual.shadow",
    "visual.highlight", "visual.padding",    "visual.dialStroke", "visual.toggleSeconds", "visual.reducedMotion", "look.veil",
    "artwork.enabled", "artwork.strength"};

constexpr std::array<const char*, 4> kFontNames{"label", "value", "title", "small"};

constexpr std::array<const char*, 37> kNameTokens{
    "look.all",           "look.knob",         "look.slider",       "look.toggle",        "look.button",      "look.panel",
    "look.meter",         "look.field",        "look.dropdown",     "look.tab",           "look.menu",        "look.tooltip",
    "look.popup",         "look.list",         "look.scrollbar",    "look.ground",        "look.ground.scenery",
    "look.knob.cap",      "look.knob.indicator", "look.knob.scale", "look.slider.track",  "look.slider.thumb", "look.toggle.shape",
    "look.button.shape",  "look.panel.surface", "look.panel.edge",  "look.meter.style",   "look.field.shape", "look.dropdown.mark",
    "look.tab.style",     "look.menu.highlight", "look.menu.check", "look.tooltip.shape", "look.popup.frame", "look.list.rows",
    "look.list.header",   "look.scrollbar.style"};

void appendEscaped(std::string& out, std::string_view text) {
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(c);
        } else if (static_cast<unsigned char>(c) >= 0x20) {
            out.push_back(c);
        }
    }
}

std::string metricText(float value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.6g", static_cast<double>(value));
    return buffer;
}

/// A font role as theme JSON writes it: `{"size": ..., "family": "..."}`.
std::string fontText(const ThemeFont& f) {
    char buffer[160];
    std::snprintf(buffer, sizeof(buffer), "{\"size\": %.6g, \"weight\": %.6g, \"tracking\": %.6g, \"case\": \"%s\", \"glow\": %.6g, \"family\": \"",
                  static_cast<double>(f.sizePx), static_cast<double>(f.weight), static_cast<double>(f.tracking), f.upper ? "upper" : "none",
                  static_cast<double>(f.glow));
    std::string out = buffer;
    appendEscaped(out, f.family);
    out += "\"}";
    return out;
}

/// Every token `theme` holds that Keel knows by name; given `base`, only those `base` does not
/// hold or holds with another value, as the JSON would write it.
std::string writeThemeJson(const Theme& theme, const Theme* base) {
    std::string out = "{\n  \"colors\": {";
    char buffer[160];
    bool first = true;
    const auto entry = [&](const char* name, const std::string& value) {
        out += first ? "\n    \"" : ",\n    \"";
        out += name;
        out += "\": ";
        out += value;
        first = false;
    };
    for (const char* name : kColourNames) {
        const ThemeKey key = themeKey(std::string("color.") + name);
        if (!theme.has(key) || (base != nullptr && base->has(key) && base->color(key).toRgba8() == theme.color(key).toRgba8())) {
            continue;
        }
        std::snprintf(buffer, sizeof(buffer), "\"#%08x\"", theme.color(key).toRgba8());
        entry(name, buffer);
    }
    out += "\n  },\n  \"metrics\": {";
    first = true;
    for (const char* name : kMetricNames) {
        const ThemeKey key = themeKey(std::string("metric.") + name);
        if (!theme.has(key) || (base != nullptr && base->has(key) && metricText(base->metric(key)) == metricText(theme.metric(key)))) {
            continue;
        }
        entry(name, metricText(theme.metric(key)));
    }
    out += "\n  },\n  \"fonts\": {";
    first = true;
    for (const char* name : kFontNames) {
        const ThemeKey key = themeKey(std::string("font.") + name);
        if (!theme.has(key) || (base != nullptr && base->has(key) && fontText(base->font(key)) == fontText(theme.font(key)))) {
            continue;
        }
        entry(name, fontText(theme.font(key)));
    }
    out += "\n  },\n  \"names\": {";
    first = true;
    for (const char* name : kNameTokens) {
        const std::string_view value = theme.name(themeKey(name));
        if (value.empty() || (base != nullptr && base->name(themeKey(name)) == value)) {
            continue;
        }
        std::string quoted = "\"";
        appendEscaped(quoted, value);
        entry(name, quoted + "\"");
    }
    out += "\n  }\n}\n";
    return out;
}

} // namespace

std::string themeJson(const Theme& theme) { return writeThemeJson(theme, nullptr); }

std::string themeJsonChanges(const Theme& base, const Theme& theme) { return writeThemeJson(theme, &base); }

namespace {

/// A name with its section's prefix, as the key a theme holds it under. Worked out while compiling,
/// where a name too long for the buffer stops the build.
constexpr ThemeKey prefixedKey(std::string_view prefix, std::string_view name) {
    char full[64]{};
    std::size_t n = 0;
    for (const char c : prefix) {
        full[n++] = c;
    }
    for (const char c : name) {
        full[n++] = c;
    }
    return themeKey(std::string_view(full, n));
}

/// Every token themeJson writes, sorted.
constexpr auto kKeelKeys = [] {
    std::array<ThemeKey, kColourNames.size() + kMetricNames.size() + kFontNames.size() + kNameTokens.size()> keys{};
    std::size_t n = 0;
    for (const char* name : kColourNames) {
        keys[n++] = prefixedKey("color.", name);
    }
    for (const char* name : kMetricNames) {
        keys[n++] = prefixedKey("metric.", name);
    }
    for (const char* name : kFontNames) {
        keys[n++] = prefixedKey("font.", name);
    }
    for (const char* name : kNameTokens) {
        keys[n++] = themeKey(name);
    }
    std::sort(keys.begin(), keys.end());
    return keys;
}();

} // namespace

bool isKeelToken(ThemeKey key) noexcept { return std::binary_search(kKeelKeys.begin(), kKeelKeys.end(), key); }

// ---- how far apart the look's colours stand ----------------------------------------------------

namespace {

using detail::ButtonShape;
using detail::Cap;
using detail::DropdownMark;
using detail::Edge;
using detail::FieldShape;
using detail::Indicator;
using detail::ListHeader;
using detail::ListRows;
using detail::LookTokens;
using detail::MenuCheck;
using detail::MenuHighlight;
using detail::MeterStyle;
using detail::PopupFrame;
using detail::Scale;
using detail::ScrollbarStyle;
using detail::TabStyle;
using detail::TooltipShape;
using PanelSurface = detail::Surface; // not visual::Surface, which is the design layer's style
using detail::SwitchShape;
using detail::Thumb;
using detail::Track;

/// `top` laid over the opaque `below`, blended as the renderer blends.
Color over(Color top, Color below) noexcept {
    const float a = std::clamp(top.a, 0.0f, 1.0f);
    return {below.r + (top.r - below.r) * a, below.g + (top.g - below.g) * a, below.b + (top.b - below.b) * a, 1.0f};
}

/// Whose eyes a figure is taken with (docs/VISUAL_SYSTEM.md §13): every colour vision at once, the
/// lowest of them, which is what the rule holds; or one alone (lookContrast(theme, vision)). Which of
/// two colours is the lighter stays typical vision's question, asked of contrast().
struct Eyes {
    std::optional<ColorVision> only;
    /// WCAG 2's contrast ratio between the two.
    [[nodiscard]] double operator()(Color foreground, Color background) const noexcept {
        return only.has_value() ? contrastSeenWith(foreground, background, *only) : leastContrastSeen(foreground, background);
    }
    /// How different two opaque colours look, CIEDE2000.
    [[nodiscard]] double difference(Color first, Color second) const noexcept {
        return only.has_value() ? differenceSeenWith(first, second, *only) : leastDifferenceSeen(first, second);
    }
};
constexpr Eyes kEveryone{};

using detail::panelGround; // the panel as the look draws it, flat

/// The lightest and the darkest the panel is drawn (paintPanel, from the same numbers): a shaded
/// surface's two ends, with its texture's strokes at full strength over them. Words on the panel
/// stand apart from both, since the pixels under them are measured nine tenths at a time (§9). A
/// flat panel's two are its colour; glass is taken over the background alone, since what a
/// product shows through it is the product's own.
struct PanelRange {
    Color light;
    Color dark;
};

/// How far the blur glass frosts with may stray from an exact one, per channel (effects_test.cpp).
constexpr float kBlurError = 3.0f / 255.0f;

/// What glass frosts, toned as the backdrop tones it (ui.hlsl: away from its luma by the
/// saturation, then scaled by the brightness), and `error` more.
Color frosted(Color c, float brightness, float error) noexcept {
    const float luma = 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
    const auto tone = [&](float v) {
        return std::clamp((luma + (v - luma) * detail::panel::kGlassFrostSaturation) * brightness + error, 0.0f, 1.0f);
    };
    return Color(tone(c.r), tone(c.g), tone(c.b), 1.0f);
}

/// A pane of `face` over what it frosts, `behind` anywhere within kGlassScenery of itself, at its
/// lightest and its darkest. Its brightness shows toward the pane's edges and not across its
/// middle: the lightest takes it and the blur's error both, the darkest neither, and there the
/// pane's own shadow lies on what it frosts.
PanelRange glassOver(const LookTokens& k, Color face, Color behind) noexcept {
    namespace ink = detail::panel;
    const Color b = behind.withAlpha(1.0f);
    const Color lightest = over(face, frosted(Color::lerp(b, Color::white(), ink::kGlassScenery), ink::kGlassFrostBrightness, kBlurError));
    Color shaded = Color::lerp(b, Color::black(), ink::kGlassScenery);
    if (k.shadow > 0.0f) {
        shaded = over(k.shadowInk.withAlpha(std::clamp(detail::kCastShadowInk * k.shadow, 0.0f, 1.0f)), shaded);
    }
    return {lightest, over(face, frosted(shaded, 1.0f, -kBlurError))};
}

PanelRange panelRange(const LookTokens& k) noexcept {
    namespace ink = detail::panel;
    const Color g = panelGround(k);
    const float strength = k.texture * 2.0f;
    const auto lift = [](Color c, float t) { return Color::lerp(c, Color::white(), t); };
    const auto shade = [](Color c, float t) { return Color::lerp(c, Color::black(), t); };
    const auto laid = [&](Color colour, float alpha, Color below) { return over(colour.withAlpha(std::clamp(alpha * strength, 0.0f, 1.0f)), below); };
    // A pattern's ink lands on whichever side of the panel it is.
    const auto patterned = [&](float alpha) {
        const Color marked = laid(k.pattern, alpha, g);
        return contrast(marked, Color::black()) > contrast(g, Color::black()) ? PanelRange{marked, g} : PanelRange{g, marked};
    };
    switch (k.surfaceKind) {
    case PanelSurface::Flat:
        return {g, g};
    case PanelSurface::Gradient:
        return {lift(g, ink::kGradientLift), shade(g, ink::kGradientShade)};
    case PanelSurface::Glass: {
        // The pane's colour over the background it frosts (glassOver), and the sheen along its top.
        const PanelRange pane = glassOver(k, k.surface.scaledAlpha(ink::kGlassBody), k.background);
        return {over(Color(1.0f, 1.0f, 1.0f, std::clamp(ink::kGlassSheen * k.sheen, 0.0f, 1.0f)), pane.light), pane.dark};
    }
    case PanelSurface::Brushed:
        return {laid(Color::white(), ink::kBrushedWhite, lift(g, ink::kBrushedLift)), laid(Color::black(), ink::kBrushedBlack, shade(g, ink::kBrushedShade))};
    case PanelSurface::Paper:
        return {g, laid(shade(g, ink::kPaperGrainShade), ink::kPaperGrain, laid(shade(g, ink::kPaperMottleShade), ink::kPaperMottle, g))};
    case PanelSurface::Grid:
        return patterned(ink::kGrid);
    case PanelSurface::Scanlines:
        return {g, laid(Color::black(), ink::kScanlines, g)};
    case PanelSurface::Noise:
        return {laid(lift(g, ink::kNoiseLift), ink::kNoise, g), g};
    case PanelSurface::Cells:
        return patterned(ink::kCells);
    case PanelSurface::Dots:
        return patterned(ink::kDots);
    case PanelSurface::Hatch:
        return patterned(ink::kHatch);
    }
    return {g, g};
}

/// How far `words` stand from what `face` lays over the panel, at the panel's lightest and at its
/// darkest: the worse of the two. A face that covers the panel reads the same at both.
template <typename Face>
double onPanel(Color words, const PanelRange& panel, const Face& face, const Eyes& eyes = kEveryone) {
    return std::min(eyes(words, face(panel.light)), eyes(words, face(panel.dark)));
}

/// The panel itself as a face: words set straight on it.
Color bare(Color ground) noexcept { return ground; }

/// One of the faces below, drawn from tokens `k`, as onPanel takes it.
template <typename Face>
auto faceOf(const LookTokens& k, Face face) {
    return [&k, face](Color ground) { return face(k, ground); };
}

/// What the knob's pointer is drawn on: its cap, or the panel through a cap that is clear or absent.
Color capFace(const LookTokens& k, Color ground) noexcept {
    switch (k.capShape) {
    case Cap::None:
        return ground;
    case Cap::Glass:
        return over(k.cap.withAlpha(std::min(k.cap.a, 1.0f) * 0.32f), ground);
    case Cap::Disc:
        return over(k.lit.withAlpha(0.28f), ground); // translucent, and lit from within
    case Cap::Flat:
    case Cap::Dome:
    case Cap::Machined:
    case Cap::Soft:
    case Cap::Fluted:
    case Cap::Sketch:
    case Cap::Polygon:
        return over(k.cap, ground);
    }
    return ground;
}

/// The lightest and the darkest a button's face is drawn under its label (paintButton, from the same
/// numbers), at rest, hovered and pressed: a flat face's three fills; a raised or pill face's
/// gradient over them; a keycap's lit top; an outline's tint; glass's pane and the gleam across its
/// top. The label is centred, so a gradient's far ends overstate what is under it a little.
PanelRange buttonFaces(const LookTokens& k, Color ground) noexcept {
    namespace b = detail::button;
    const auto lift = [](Color c, float t) { return Color::lerp(c, Color::white().withAlpha(c.a), t); };
    const auto shade = [](Color c, float t) { return Color::lerp(c, Color::black().withAlpha(c.a), t); };
    const Color rest = k.key;
    const Color hovered = lift(rest, b::kHoverLift);
    const Color pressed = shade(rest, b::kPressShade);
    const auto opacity = [](Color c) { return std::min(c.a, 1.0f); };
    std::array<Color, 4> faces{};
    std::size_t count = 0;
    const auto add = [&](Color face) { faces[count++] = over(face, ground); };
    switch (k.button) {
    case ButtonShape::Outline:
        add(k.lit.withAlpha(b::kOutlineRest));
        add(k.lit.withAlpha(b::kOutlinePress));
        break;
    case ButtonShape::Glass:
        add(hovered.withAlpha(opacity(hovered) * b::kGlassRest));
        add(pressed.withAlpha(opacity(pressed) * b::kGlassPress));
        faces[count] = over(Color(1.0f, 1.0f, 1.0f, std::clamp(b::kGlassSheen * k.sheen + b::kGlassGleam, 0.0f, 1.0f)), faces[0]);
        ++count;
        break;
    case ButtonShape::Sketch:
        add(hovered.scaledAlpha(0.9f));
        add(pressed.scaledAlpha(0.9f));
        break;
    case ButtonShape::Raised:
    case ButtonShape::Pill:
        add(lift(hovered, b::kRaisedLift));
        add(shade(rest, b::kRaisedShade));
        add(shade(pressed, b::kPressedShade));
        break;
    case ButtonShape::Key:
        add(lift(hovered, b::kKeyTopLift));
        add(pressed);
        break;
    case ButtonShape::Flat:
    case ButtonShape::Sticker:
        add(hovered);
        add(pressed);
        break;
    }
    PanelRange range{faces[0], faces[0]};
    for (std::size_t i = 1; i < count; ++i) {
        if (contrast(faces[i], Color::black()) > contrast(range.light, Color::black())) {
            range.light = faces[i];
        }
        if (contrast(faces[i], Color::black()) < contrast(range.dark, Color::black())) {
            range.dark = faces[i];
        }
    }
    return range;
}

/// How far a button's `words` stand from its face in every state it shows them, over the panel at
/// its lightest and its darkest: the worst of them.
double onButton(Color words, const LookTokens& k, const PanelRange& panel, const Eyes& eyes = kEveryone) {
    double least = std::numeric_limits<double>::max();
    for (const Color ground : {panel.light, panel.dark}) {
        const PanelRange faces = buttonFaces(k, ground);
        least = std::min({least, eyes(words, faces.light), eyes(words, faces.dark)});
    }
    return least;
}

/// What a text field's or a dropdown's text sits on: its well, or the panel when the field is only
/// an underline.
Color fieldFace(const LookTokens& k, Color ground) noexcept {
    switch (k.field) {
    case FieldShape::Underline:
        return ground;
    case FieldShape::Glass:
        return over(k.well.withAlpha(std::min(k.well.a, 1.0f) * 0.35f), ground);
    case FieldShape::Sketch:
        return over(k.well.scaledAlpha(0.9f), ground);
    case FieldShape::Box:
    case FieldShape::Inset:
    case FieldShape::Pill:
        return over(k.well, ground);
    }
    return ground;
}

/// What the selected tab's title sits on: the panel under an underline, else the tab's face.
Color tabFace(const LookTokens& k, Color ground) noexcept {
    return k.tab == TabStyle::Underline ? ground : over(k.key, ground);
}

/// What an unselected tab's title sits on: a folder tab's shaded face, a segment's well, or the panel.
Color tabIdleFace(const LookTokens& k, Color ground) noexcept {
    switch (k.tab) {
    case TabStyle::Folder:
        return over(Color::lerp(k.key, Color::black().withAlpha(k.key.a), detail::kFolderIdleShade), ground);
    case TabStyle::Segmented:
        return over(k.well, ground);
    case TabStyle::Underline:
    case TabStyle::Pill:
    case TabStyle::Box:
        return ground;
    }
    return ground;
}

/// What a highlighted menu row's text sits on. The menu's own surface is a panel.
Color highlightFace(const LookTokens& k, Color ground) noexcept {
    switch (k.menuHighlight) {
    case MenuHighlight::Fill:
        return over(k.selection, ground);
    case MenuHighlight::Bar:
        return over(k.selection.scaledAlpha(0.5f), ground);
    case MenuHighlight::Outline:
        return over(k.selection.scaledAlpha(0.3f), ground);
    }
    return ground;
}

/// What a tooltip's text sits on, taken over the panel: a tooltip floats over whatever is there.
Color tipFace(const LookTokens& k, Color ground) noexcept {
    return k.tooltip == TooltipShape::Glass ? over(k.tip.withAlpha(std::min(k.tip.a, 1.0f) * 0.55f), ground) : over(k.tip, ground);
}

/// A meter cell that is off: the bar's unlit track, or, for segments and dots, the cell's own colour dimmed.
Color meterUnlit(const LookTokens& k, Color colour, Color ground) noexcept {
    return k.meter == MeterStyle::Bar ? over(k.unlit, ground) : over(colour.scaledAlpha(0.14f), ground);
}

/// A meter cell that is lit, as drawn: a bar's fill covers the track, and so does a segment or a dot
/// darker than the panel; one lighter than it is a light, adding a part of what lies under it
/// (detail::meterGlows). The model once took every cell as covering, and Surreal's dots, lights then,
/// stood 3.8:1 from their ghosts in it and 1.4:1 on their pixels.
Color meterLit(const LookTokens& k, Color colour, Color ground) noexcept {
    const Color c = over(colour, ground);
    if (k.meter == MeterStyle::Bar || !detail::meterGlows(k, colour)) {
        return c;
    }
    const auto add = [](float lit, float below) { return std::min(lit + detail::kMeterEmission * below, 1.0f); };
    return {add(c.r, ground.r), add(c.g, ground.g), add(c.b, ground.b), 1.0f};
}

/// How different the selected tab looks from an idle one, where the look marks it: an underline's
/// lit bar on the panel; a pill's or a box's face, or its edge, on the panel; a folder's face or its
/// outline where it stands taller than its neighbours; a segment's face on the well, or its lit bar
/// on the face.
double tabMarks(const LookTokens& k, Color ground, const Eyes& eyes) {
    if (!eyes.only.has_value()) {
        // For everyone: each kind of eyes by whichever mark it sees best, and the least of those.
        double least = std::numeric_limits<double>::max();
        for (std::size_t v = 0; v < kColorVisionCount; ++v) {
            least = std::min(least, tabMarks(k, ground, Eyes{static_cast<ColorVision>(v)}));
        }
        return least;
    }
    const Color face = over(k.key, ground);
    // An edge is a hairline, and at 100 % a hairline can fall across two pixels, half in each: as a
    // mark it counts at half its strength. At full strength two generated concepts' outlined tabs
    // passed here and showed a deuteranope 4 and 7 square dips of difference on their pixels.
    const Color hairline = over(k.edge.scaledAlpha(0.5f), ground);
    switch (k.tab) {
    case TabStyle::Underline:
        return eyes.difference(over(k.lit, ground), ground);
    case TabStyle::Pill:
    case TabStyle::Box:
    case TabStyle::Folder:
        return std::max(eyes.difference(face, ground), eyes.difference(hairline, ground));
    case TabStyle::Segmented:
        return std::max(eyes.difference(face, over(k.well, ground)), eyes.difference(over(k.lit, face), face));
    }
    return 0.0;
}

/// What a selected tab and a highlighted row are marked against. Glass shows whatever lies behind
/// it, so they are taken at its lightest and its darkest: Surreal's lilac highlight, on its own
/// frosted card, was a hue alone to a tritanope. An opaque panel's texture runs beside a mark but not
/// through it, so there they stand on the panel's colour.
PanelRange marksOn(const LookTokens& k, const PanelRange& panel, Color ground) noexcept {
    return k.surfaceKind == PanelSurface::Glass ? panel : PanelRange{ground, ground};
}

/// How different a menu's highlighted row looks from the rows around it: its fill, or its lit bar or
/// outline, against the menu's surface.
double highlightMarks(const LookTokens& k, Color ground, const Eyes& eyes) {
    if (!eyes.only.has_value()) {
        double least = std::numeric_limits<double>::max();
        for (std::size_t v = 0; v < kColorVisionCount; ++v) {
            least = std::min(least, highlightMarks(k, ground, Eyes{static_cast<ColorVision>(v)}));
        }
        return least;
    }
    const double fill = eyes.difference(highlightFace(k, ground), ground);
    if (k.menuHighlight == MenuHighlight::Fill) {
        return fill;
    }
    return std::max(fill, eyes.difference(over(k.lit, ground), ground));
}

/// What a menu's rows sit on: the face of the popup it opens in, at its lightest and its darkest. A
/// panel frame is a panel, and the editor's panel range is its; glass frosts the editor under it,
/// taken as the panel within kGlassScenery of itself; the others lay their face over the panel.
PanelRange popupFaces(const LookTokens& k, const PanelRange& panel) noexcept {
    switch (k.popupFrame) {
    case PopupFrame::Panel:
        return panel;
    case PopupFrame::Glass:
        return glassOver(k, k.popup.withAlpha(std::min(k.popup.a, 1.0f) * detail::list::kGlassFace), panelGround(k));
    case PopupFrame::Card:
    case PopupFrame::Outline:
    case PopupFrame::Sketch:
        return {over(k.popup, panel.light), over(k.popup, panel.dark)};
    }
    return panel;
}

/// Every other row of a striped list: the text's colour laid thinly over its well.
Color stripeFace(const LookTokens& k, Color ground) noexcept {
    return over(k.text.withAlpha(detail::list::kStripe), fieldFace(k, ground));
}

/// A list's titles on a band of their own.
Color bandFace(const LookTokens& k, Color ground) noexcept { return over(k.text.withAlpha(detail::list::kBand), fieldFace(k, ground)); }

/// A handful of colours, gathered without allocating: the generator measures these thousands of times.
struct Grounds {
    std::array<Color, 8> at{};
    std::size_t count = 0;
    void add(Color c) noexcept {
        if (count < at.size()) {
            at[count++] = c;
        }
    }
    [[nodiscard]] const Color* begin() const noexcept { return at.data(); }
    [[nodiscard]] const Color* end() const noexcept { return at.data() + count; }
};

/// Where a highlighted or selected row is drawn: a menu's popup at its lightest and darkest, and a
/// list's well and, striped, the shade of every other row, each over the panel where a mark stands
/// on it (marksOn). A panel frame is the panel, marked as a panel is.
Grounds rowGrounds(const LookTokens& k, const PanelRange& panel, Color ground) noexcept {
    Grounds g;
    const PanelRange under = marksOn(k, panel, ground);
    const PanelRange menu = k.popupFrame == PopupFrame::Panel ? under : popupFaces(k, panel);
    g.add(menu.light);
    g.add(menu.dark);
    for (const Color c : {under.light, under.dark}) {
        g.add(fieldFace(k, c));
        if (k.rows == ListRows::Stripes) {
            g.add(stripeFace(k, c));
        }
    }
    return g;
}

/// Where a scroll bar is drawn: over the panel, at its lightest and its darkest, where a view
/// scrolls; over a list's well, or a text area's; and over a menu's popup.
Grounds scrollGrounds(const LookTokens& k, const PanelRange& panel) noexcept {
    Grounds g;
    const PanelRange menu = popupFaces(k, panel);
    for (const Color c : {panel.light, panel.dark, fieldFace(k, panel.light), fieldFace(k, panel.dark), menu.light, menu.dark}) {
        g.add(c);
    }
    return g;
}

/// How far a scroll bar's thumb stands from what it lies on, as drawn (paintScrollbar): a floating
/// thumb part transparent over `ground`, a lit one in its groove, or a solid one on `ground`.
double thumbOn(const LookTokens& k, Color ground, const Eyes& eyes) {
    switch (k.scrollbar) {
    case ScrollbarStyle::Overlay:
        return eyes(over(k.scrollThumb.scaledAlpha(detail::list::kOverlayRest), ground), ground);
    case ScrollbarStyle::Groove: {
        const Color groove = detail::scrollGroove(k);
        return eyes(over(k.scrollThumb, groove), groove);
    }
    case ScrollbarStyle::Glow:
    case ScrollbarStyle::Rail:
    case ScrollbarStyle::Sketch:
        return eyes(over(k.scrollThumb, ground), ground);
    }
    return 0.0;
}

/// The least of thumbOn over every ground a scroll bar is drawn on.
double scrollFigure(const LookTokens& k, const PanelRange& panel, const Eyes& eyes) {
    double least = std::numeric_limits<double>::max();
    for (const Color g : scrollGrounds(k, panel)) {
        least = std::min(least, thumbOn(k, g, eyes));
    }
    return least;
}

/// Whether the knob's scale shows the value with no pointer: lit up to it, or, printed, lit where it points.
bool scaleShowsValue(const LookTokens& k) noexcept {
    switch (k.scale) {
    case Scale::Arc:
    case Scale::Segments:
    case Scale::Dots:
    case Scale::Ring:
        return true;
    case Scale::Ticks:
        return k.light > 0.0f;
    case Scale::None:
        return false;
    }
    return false;
}

LookContrast measure(const LookTokens& k, Color muted, const Eyes& eyes) {
    const Color ground = panelGround(k);
    // Words on the panel, or on a face the panel shows through, are taken at the panel's lightest and
    // darkest; graphics, and the rows of a menu on its own surface, on its colour.
    const PanelRange panel = panelRange(k);
    LookContrast c;
    c.text = onPanel(k.text, panel, bare, eyes);
    c.muted = onPanel(muted, panel, bare, eyes);
    c.lit = eyes(k.lit, ground);
    c.value = eyes(k.lit, over(k.unlit, ground));
    if (k.switchShape == SwitchShape::Lamp) {
        // A lamp's lens lies in its key, not on the panel.
        c.value = std::min(c.value, eyes(k.lit, over(k.unlit, over(k.cap, ground))));
    }
    c.pointer = k.indicator != Indicator::None;
    c.indicator = c.pointer ? eyes(k.pointer, capFace(k, ground)) : 0.0;
    c.button = onButton(k.text, k, panel, eyes);
    c.meter = std::numeric_limits<double>::max();
    for (const Color colour : {k.meterLow, k.meterHigh, k.meterPeak}) {
        c.meter = std::min(c.meter, eyes(meterLit(k, colour, ground), meterUnlit(k, colour, ground)));
    }
    c.showsValue = c.pointer || scaleShowsValue(k);
    c.field = onPanel(k.text, panel, faceOf(k, fieldFace), eyes);
    c.placeholder = onPanel(muted, panel, faceOf(k, fieldFace), eyes);
    c.tab = onPanel(k.text, panel, faceOf(k, tabFace), eyes);
    c.tabIdle = onPanel(muted, panel, faceOf(k, tabIdleFace), eyes);
    c.tooltip = onPanel(k.text, panel, faceOf(k, tipFace), eyes);
    const PanelRange marks = marksOn(k, panel, ground);
    c.tabShows = std::min(tabMarks(k, marks.light, eyes), tabMarks(k, marks.dark, eyes));
    // A highlighted menu row and a selected list row: the same marks, on every ground they are drawn on.
    c.highlight = std::numeric_limits<double>::max();
    c.highlightShows = std::numeric_limits<double>::max();
    for (const Color g : rowGrounds(k, panel, ground)) {
        c.highlight = std::min(c.highlight, eyes(k.text, highlightFace(k, g)));
        c.highlightShows = std::min(c.highlightShows, highlightMarks(k, g, eyes));
    }
    // A menu's words on its popup, and a list's on its rows: the well, every other row's shade of
    // it, and the band its titles sit on.
    const PanelRange menu = popupFaces(k, panel);
    c.popup = std::min(eyes(k.text, menu.light), eyes(k.text, menu.dark));
    c.popupMuted = std::min(eyes(muted, menu.light), eyes(muted, menu.dark));
    c.row = onPanel(k.text, panel, faceOf(k, fieldFace), eyes);
    c.rowMuted = onPanel(muted, panel, faceOf(k, fieldFace), eyes);
    if (k.rows == ListRows::Stripes) {
        c.row = std::min(c.row, onPanel(k.text, panel, faceOf(k, stripeFace), eyes));
        c.rowMuted = std::min(c.rowMuted, onPanel(muted, panel, faceOf(k, stripeFace), eyes));
    }
    if (k.header == ListHeader::Band) {
        c.rowMuted = std::min(c.rowMuted, onPanel(muted, panel, faceOf(k, bandFace), eyes));
    }
    c.scrollbar = scrollFigure(k, panel, eyes);
    return c;
}

} // namespace

LookContrast lookContrast(const Theme& t) { return measure(detail::readTokens(t), t.color(theme::kColorTextMuted), kEveryone); }

LookContrast lookContrast(const Theme& t, ColorVision vision) {
    return measure(detail::readTokens(t), t.color(theme::kColorTextMuted), Eyes{vision});
}

bool meets(const LookContrast& c, const ReadabilityRule& rule) noexcept {
    return c.text >= rule.text && c.muted >= rule.muted && c.button >= rule.button && c.lit >= rule.graphics &&
           c.value >= rule.graphics && (!c.pointer || c.indicator >= rule.graphics) && c.meter >= rule.graphics &&
           c.showsValue && c.field >= rule.button && c.placeholder >= rule.muted && c.tab >= rule.button &&
           c.tabIdle >= rule.muted && c.highlight >= rule.button && c.tooltip >= rule.button && c.tabShows >= rule.shows &&
           c.highlightShows >= rule.shows && c.popup >= rule.button && c.popupMuted >= rule.muted && c.row >= rule.button &&
           c.rowMuted >= rule.muted && c.scrollbar >= rule.graphics;
}

// ---- generated systems ---------------------------------------------------------------------------

namespace {

using namespace build;

/// An integer generator: the same seed draws the same choices on every machine and compiler.
struct Rng {
    std::uint32_t state;
    explicit Rng(std::uint32_t seed) : state(seed * 0x9e3779b9u + 0x7f4a7c15u) {
        if (state == 0) {
            state = 0x6d2b79f5u;
        }
    }
    float next() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<float>(state >> 8) * (1.0f / 16777216.0f);
    }
    float in(float lo, float hi) { return lo + (hi - lo) * next(); }
    /// 0 to n - 1.
    std::size_t below(std::size_t n) { return std::min(static_cast<std::size_t>(next() * static_cast<float>(n)), n - 1); }
};

Color hsl(float hue, float saturation, float lightness, float alpha = 1.0f) {
    const float h = std::fmod(std::fmod(hue, 360.0f) + 360.0f, 360.0f) / 60.0f;
    const float s = std::clamp(saturation, 0.0f, 1.0f);
    const float l = std::clamp(lightness, 0.0f, 1.0f);
    const float c = (1.0f - std::abs(2.0f * l - 1.0f)) * s;
    const float x = c * (1.0f - std::abs(std::fmod(h, 2.0f) - 1.0f));
    const float m = l - 0.5f * c;
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    switch (static_cast<int>(h)) {
    case 0: r = c; g = x; break;
    case 1: r = x; g = c; break;
    case 2: g = c; b = x; break;
    case 3: g = x; b = c; break;
    case 4: r = x; b = c; break;
    default: r = c; b = x; break;
    }
    return {r + m, g + m, b + m, alpha};
}

const char* hueName(float hue) {
    struct Band {
        float upTo;
        const char* name;
    };
    constexpr std::array<Band, 18> kBands{{{10, "red"},     {25, "vermilion"}, {38, "orange"},   {48, "amber"},   {60, "yellow"},
                                           {82, "chartreuse"}, {115, "green"}, {150, "emerald"}, {172, "teal"},   {192, "cyan"},
                                           {212, "azure"},  {232, "cobalt"},   {252, "indigo"},  {275, "violet"}, {295, "purple"},
                                           {320, "magenta"}, {343, "rose"},    {360, "crimson"}}};
    const float h = std::fmod(std::fmod(hue, 360.0f) + 360.0f, 360.0f);
    for (const Band& b : kBands) {
        if (h < b.upTo) {
            return b.name;
        }
    }
    return "red";
}

struct Walk {
    Color colour;
    double score;
    int steps;
};

/// Moves `ink` toward `pole` until `measure` scores it at `ratio`, each step closing an eighth of
/// the distance that remains and keeping alpha; at most forty steps. A walk that never reaches lands
/// on the pole itself, so that asking again gives the same answer: one that stopped all but there
/// crept on at every asking, and a high-contrast theme whose accent no text could read on for every
/// eye never settled.
template <typename Measure>
Walk towards(Color ink, Color pole, double ratio, const Measure& measure) {
    Walk w{ink, measure(ink), 0};
    for (int step = 1; step <= 40 && w.score < ratio; ++step) {
        w.colour = Color::lerp(w.colour, pole.withAlpha(ink.a), 0.12f);
        w.score = measure(w.colour);
        w.steps = step;
    }
    if (w.score < ratio) {
        w.colour = pole.withAlpha(ink.a);
        w.score = measure(w.colour);
    }
    return w;
}

/// towards(), with its last step halved back to where `measure` first reaches `ratio`: no further
/// than it must, for an ink that has a narrow window to land in.
template <typename Measure>
Color towardsJust(Color ink, Color pole, double ratio, const Measure& measure) {
    Color short_ = ink;
    Color reaches = ink;
    for (int step = 1; step <= 40 && measure(reaches) < ratio; ++step) {
        short_ = reaches;
        reaches = Color::lerp(reaches, pole.withAlpha(ink.a), 0.12f);
    }
    if (measure(reaches) < ratio) {
        return pole.withAlpha(ink.a);
    }
    for (int halving = 0; halving < 12 && short_ != reaches; ++halving) {
        const Color middle = Color::lerp(short_, reaches, 0.5f);
        (measure(middle) >= ratio ? reaches : short_) = middle;
    }
    return reaches;
}

/// Moves `ink` toward white or toward black, whichever reaches `ratio` in fewer steps as `measure`
/// scores it, and returns `ink` unchanged when it already reaches. When neither pole can, it returns
/// the one that scores higher.
template <typename Measure>
Color apart(Color ink, double ratio, const Measure& measure) {
    if (measure(ink) >= ratio) {
        return ink;
    }
    const Walk up = towards(ink, Color::white(), ratio, measure);
    const Walk down = towards(ink, Color::black(), ratio, measure);
    const bool upReaches = up.score >= ratio;
    const bool downReaches = down.score >= ratio;
    if (upReaches != downReaches) {
        return upReaches ? up.colour : down.colour;
    }
    if (upReaches) {
        return up.steps <= down.steps ? up.colour : down.colour;
    }
    return up.score >= down.score ? up.colour : down.colour;
}

/// apart(), and for a translucent ink that cannot reach `ratio` at its own opacity, the same ink laid
/// on fully: a tint too faint to show, however light or dark it goes. Whichever scores higher.
template <typename Measure>
Color apartOrOpaque(Color ink, double ratio, const Measure& measure) {
    const Color moved = apart(ink, ratio, measure);
    if (ink.a >= 1.0f || measure(moved) >= ratio) {
        return moved;
    }
    const Color opaque = apart(ink.withAlpha(1.0f), ratio, measure);
    return measure(opaque) > measure(moved) ? opaque : moved;
}

/// A colour's contrast against `ground` for everyone, as apart() scores it.
auto against(Color ground) {
    return [ground](Color colour) { return kEveryone(colour, ground); };
}

/// The generator holds the accent to 4.5:1 on the panel rather than the rule's 3:1, so that an
/// unlit track fits between the two at 3:1 from the lit colour and still shows against the panel.
constexpr double kLitOnPanel = 4.5;

/// An unlit track this far from the panel still shows the knob's range.
constexpr double kTrackShows = 1.2;

/// How far past the rule a generated system holds its words (generateSystem). A colour that meets a
/// ratio exactly can miss it by a hundredth once drawn to 8 bits; this keeps a tenth in hand.
constexpr double kRenderMargin = 0.1;

/// How far past the rule a generated system holds what marks a state, as a colour difference. Two
/// concepts whose tabs stood exactly 10 apart in the model showed a deuteranope 4 and 7 square dips
/// of it on their pixels: an 8-bit step moves a difference by up to half a unit.
constexpr double kMarkMargin = 1.0;

/// How far a ground must leave white or black from itself, whichever the words are nearest: the
/// rule and a little more, so the words can reach it before they reach the pole; and room between
/// for secondary text held `mutedApart` from the text (highContrast()).
double poleRoom(const ReadabilityRule& rule, double mutedApart) noexcept {
    return std::max(rule.text, rule.muted * mutedApart) + 0.25;
}

/// Moves the colours of `t` that fall short of `rule`, each toward white or black, and sets only
/// those (readable(), docs/VISUAL_SYSTEM.md §9). The order matters: the panel first, if it leaves
/// the text no room; then what is drawn on the panel; then what is drawn on something the earlier
/// steps may have moved.
void keepReadable(Theme& t, const ReadabilityRule& rule, double litOnPanel, double mutedApart = 1.0) {
    const auto set = [&t](ThemeKey key, Color was, Color now) {
        if (now != was) {
            t.setColor(key, now);
        }
    };
    LookTokens k = detail::readTokens(t);
    // The text keeps its side, light or dark. A panel that cannot hold it at the rule even in
    // white or black moves away from that side, a little past the rule. An outline button's face is
    // the panel itself, tinted with the lit colour, and its words need that room there too: only
    // the panel can give it once the words are white or black.
    const Color pole = contrast(Color::white(), k.text) < contrast(Color::black(), k.text) ? Color::white() : Color::black();
    const double room = poleRoom(rule, mutedApart);
    const auto roomOn = [&](const LookTokens& moved) {
        const PanelRange range = panelRange(moved);
        double least = onPanel(pole, range, bare) / room;
        if (moved.button == ButtonShape::Outline) {
            least = std::min(least, onButton(pole, moved, range) / (rule.button + 0.25));
        }
        return least;
    };
    set(theme::kColorSurface, k.surface, apart(k.surface, 1.0, [&](Color surface) {
            LookTokens moved = k;
            moved.surface = surface;
            return roomOn(moved);
        }));
    k = detail::readTokens(t);
    // Glass lets what is behind it through: a pane at its darkest or palest over a ground that
    // leaves the text no room moves the ground as well.
    if (k.surfaceKind == PanelSurface::Glass && roomOn(k) < 1.0) {
        set(theme::kColorBackground, k.background, apart(k.background, 1.0, [&](Color background) {
                LookTokens moved = k;
                moved.background = background;
                return roomOn(moved);
            }));
        k = detail::readTokens(t);
    }
    const Color ground = panelGround(k);
    PanelRange panel = panelRange(k);
    // Words set on the panel stand apart from its lightest and its darkest (panelRange).
    const auto onBare = [&panel](Color words) { return onPanel(words, panel, bare); };
    set(theme::kColorText, k.text, apart(k.text, rule.text, onBare));
    const Color muted = t.color(theme::kColorTextMuted);
    set(theme::kColorTextMuted, muted, apart(muted, rule.muted, onBare));
    set(look::ink::kLit, k.lit, apart(k.lit, litOnPanel, against(ground)));
    k = detail::readTokens(t);
    // The lit part against the unlit: a value arc on its track, a fill in its groove, a switch that
    // is on. The track moves toward the panel's side, but only while it still shows against the
    // panel, or the knob's range would vanish. If that is not far enough, the lit colour moves away
    // from the panel, which only raises its contrast there, and the track, now on the panel's side
    // of it, falls further behind.
    const auto litOnTrack = [&](Color lit, Color unlit) {
        const double onPanel = kEveryone(lit, over(unlit, ground));
        // A lamp's lens lies in its key.
        return k.switchShape == SwitchShape::Lamp ? std::min(onPanel, kEveryone(lit, over(unlit, over(k.cap, ground)))) : onPanel;
    };
    if (litOnTrack(k.lit, k.unlit) < rule.graphics) {
        const bool panelPaler = contrast(ground, Color::black()) > contrast(k.lit, Color::black());
        const Color side = panelPaler ? Color::white() : Color::black();
        Color unlit = k.unlit;
        for (int step = 0; step < 40 && litOnTrack(k.lit, unlit) < rule.graphics; ++step) {
            const Color next = Color::lerp(unlit, side.withAlpha(unlit.a), 0.12f);
            if (kEveryone(over(next, ground), ground) < kTrackShows) {
                break;
            }
            unlit = next;
        }
        set(look::ink::kUnlit, k.unlit, unlit);
        if (litOnTrack(k.lit, unlit) < rule.graphics) {
            set(look::ink::kLit, k.lit,
                towards(k.lit, panelPaler ? Color::black() : Color::white(), rule.graphics, [&](Color lit) { return litOnTrack(lit, unlit); })
                    .colour);
        }
    }
    k = detail::readTokens(t);
    // The pointer on its cap, after the lit colour has settled. One that has no colour of its own
    // takes the lit colour or the mark's (readTokens), and is given its own only if that falls short.
    if (k.indicator != Indicator::None) {
        set(look::ink::kPointer, k.pointer, apart(k.pointer, rule.graphics, against(capFace(k, ground))));
        k = detail::readTokens(t);
        // A cap can leave its pointer no room for every eye at once: a red cap is light to typical
        // eyes and dark to a protanope's, and no pointer stands far enough from it for both. Then the
        // cap moves away from the pointer's side, and the pointer follows if it must.
        const bool solidCap = k.capShape != Cap::None && k.capShape != Cap::Glass && k.capShape != Cap::Disc;
        if (solidCap && kEveryone(k.pointer, capFace(k, ground)) < rule.graphics) {
            const bool pointerLight = contrast(k.pointer, Color::black()) > contrast(k.pointer, Color::white());
            set(look::ink::kCap, k.cap, towards(k.cap, pointerLight ? Color::black() : Color::white(), rule.graphics, [&](Color cap) {
                    LookTokens moved = k;
                    moved.cap = cap;
                    return kEveryone(k.pointer, capFace(moved, ground));
                }).colour);
            k = detail::readTokens(t);
            set(look::ink::kPointer, k.pointer, apart(k.pointer, rule.graphics, against(capFace(k, ground))));
            k = detail::readTokens(t);
        }
    }
    // A button's face, a selected tab's and a shaded folder tab's are the same ink: the words on
    // each must read, each to its own figure. Where the key is what marks the selected tab - a pill,
    // a box, a folder, a segment - it also looks plainly unlike what an idle tab sits on.
    const Color placeholder = t.color(theme::kColorTextMuted);
    const bool keyMarksTab = k.tab != TabStyle::Underline;
    const auto keyScore = [&](Color face, bool withMarks) {
        LookTokens moved = k;
        moved.key = face;
        const PanelRange on = marksOn(moved, panel, ground);
        const double marks = withMarks ? std::min(tabMarks(moved, on.light, kEveryone), tabMarks(moved, on.dark, kEveryone)) / rule.shows : 2.0;
        return std::min({onButton(k.text, moved, panel) / rule.button, onPanel(k.text, panel, faceOf(moved, tabFace)) / rule.button,
                         onPanel(placeholder, panel, faceOf(moved, tabIdleFace)) / rule.muted, marks});
    };
    Color keyInk = apart(k.key, 1.0, [&](Color c) { return keyScore(c, keyMarksTab); });
    // A pill's, a box's or a folder's edge marks the selected tab where its face cannot (the step
    // below). A key asked for both, and able to give neither in full, once went to black for the
    // mark's sake: the tab's title stood 1.4:1 on it, and secondary text went to white to read on
    // the idle tabs and stood 1.1:1 on the pale panel. Three seeds of 20,000 did that (§14). The
    // words come first, and the edge marks the tab.
    if (keyMarksTab && k.tab != TabStyle::Segmented && keyScore(keyInk, true) < 1.0) {
        keyInk = apart(k.key, 1.0, [&](Color c) { return keyScore(c, false); });
    }
    set(look::ink::kKey, k.key, keyInk);
    // Where a pill's, a box's or a folder's face cannot stand apart from what idle tabs sit on - a
    // white key on a pale panel, held there by the words on it - its edge marks it instead.
    k = detail::readTokens(t);
    if (k.tab == TabStyle::Pill || k.tab == TabStyle::Box || k.tab == TabStyle::Folder) {
        const PanelRange on = marksOn(k, panel, ground);
        const auto marks = [&](const LookTokens& m) { return std::min(tabMarks(m, on.light, kEveryone), tabMarks(m, on.dark, kEveryone)); };
        if (marks(k) < rule.shows) {
            set(look::ink::kEdge, k.edge, apartOrOpaque(k.edge, rule.shows, [&](Color edge) {
                    LookTokens moved = k;
                    moved.edge = edge;
                    return marks(moved);
                }));
        }
    }
    // A popup that is not a panel has a face of its own, which a menu's words and its secondary text
    // read on.
    k = detail::readTokens(t);
    if (k.popupFrame != PopupFrame::Panel) {
        set(look::ink::kPopup, k.popup, apart(k.popup, 1.0, [&](Color face) {
                LookTokens moved = k;
                moved.popup = face;
                const PanelRange menu = popupFaces(moved, panel);
                return std::min({kEveryone(k.text, menu.light) / rule.button, kEveryone(k.text, menu.dark) / rule.button,
                                 kEveryone(placeholder, menu.light) / rule.muted, kEveryone(placeholder, menu.dark) / rule.muted});
            }));
    }
    // A list's text on its well and on every other row's shade of it, which is laid in the text's
    // own colour (list::kStripe).
    const auto onRows = [&](const LookTokens& m, Color words) {
        double least = onPanel(words, panel, faceOf(m, fieldFace));
        if (m.rows == ListRows::Stripes) {
            least = std::min(least, onPanel(words, panel, faceOf(m, stripeFace)));
        }
        return least;
    };
    // A button whose face is the panel's own - an outline, tinted faintly with the lit colour - or a
    // pane of glass over it has a key that cannot carry it: its words move instead. Only for those:
    // a popup's face and a list's well have steps of their own, before this one and after it, and
    // asked of the words here they once took a generated concept's text to the other pole, 2.5:1 on
    // its panel, for the sake of a pale well the step after would have deepened (§14).
    k = detail::readTokens(t);
    set(theme::kColorText, k.text, apart(k.text, rule.button, [&](Color text) { return onButton(text, k, panel); }));
    k = detail::readTokens(t);
    // A field's well holds its text and its placeholder, and is a segmented strip's idle face, which
    // the selected segment must look plainly unlike. A list's is the same well, its rows' shade of it
    // and the band its titles sit on.
    set(look::ink::kWell, k.well, apart(k.well, 1.0, [&](Color well) {
            LookTokens moved = k;
            moved.well = well;
            const PanelRange on = marksOn(moved, panel, ground);
            const double marks =
                k.tab == TabStyle::Segmented ? std::min(tabMarks(moved, on.light, kEveryone), tabMarks(moved, on.dark, kEveryone)) / rule.shows : 2.0;
            double rows = std::min(onRows(moved, k.text) / rule.button, onRows(moved, placeholder) / rule.muted);
            if (k.header == ListHeader::Band) {
                rows = std::min(rows, onPanel(placeholder, panel, faceOf(moved, bandFace)) / rule.muted);
            }
            return std::min({onPanel(k.text, panel, faceOf(moved, fieldFace)) / rule.button,
                             onPanel(placeholder, panel, faceOf(moved, fieldFace)) / rule.muted,
                             onPanel(placeholder, panel, faceOf(moved, tabIdleFace)) / rule.muted, marks, rows});
        }));
    // Secondary text sits on the panel, in a field's well, on an idle tab, on a popup and in a
    // list. A face already as far as it can go - a white key shaded for an idle folder tab - leaves
    // the text to move instead, away from all of them at once.
    k = detail::readTokens(t);
    panel = panelRange(k);
    const Color secondary = t.color(theme::kColorTextMuted);
    set(theme::kColorTextMuted, secondary, apart(secondary, rule.muted, [&](Color m) {
            const PanelRange menu = popupFaces(k, panel);
            double least = std::min({onPanel(m, panel, bare), onPanel(m, panel, faceOf(k, fieldFace)), onPanel(m, panel, faceOf(k, tabIdleFace)),
                                     kEveryone(m, menu.light), kEveryone(m, menu.dark), onRows(k, m)});
            if (k.header == ListHeader::Band) {
                least = std::min(least, onPanel(m, panel, faceOf(k, bandFace)));
            }
            return least;
        }));
    // A menu's highlight, and a list's selection, carries its row's words and looks plainly unlike
    // the rows around it on every ground it is drawn on; a tint too faint to do both at its opacity
    // is laid on fully.
    set(look::ink::kHighlight, k.selection, apartOrOpaque(k.selection, 1.0, [&](Color selection) {
            LookTokens moved = k;
            moved.selection = selection;
            double least = std::numeric_limits<double>::max();
            for (const Color g : rowGrounds(moved, panel, ground)) {
                least = std::min({least, kEveryone(k.text, highlightFace(moved, g)) / rule.button, highlightMarks(moved, g, kEveryone) / rule.shows});
            }
            return least;
        }));
    set(look::ink::kTip, k.tip, apart(k.tip, rule.button, [&](Color tip) {
            LookTokens moved = k;
            moved.tip = tip;
            return onPanel(k.text, panel, faceOf(moved, tipFace));
        }));
    const std::array<std::pair<ThemeKey, Color>, 3> meters{
        {{theme::kColorMeterLow, k.meterLow}, {theme::kColorMeterHigh, k.meterHigh}, {theme::kColorMeterPeak, k.meterPeak}}};
    for (const auto& [key, colour] : meters) {
        set(key, colour, apart(colour, rule.graphics, [&](Color c) { return kEveryone(meterLit(k, c, ground), meterUnlit(k, c, ground)); }));
    }
    // A scroll bar's thumb, last, on everything the steps above have settled. It is given an ink of
    // its own only when the one it takes falls short, so moving it moves nothing else.
    k = detail::readTokens(t);
    panel = panelRange(k);
    set(look::ink::kThumb, k.scrollThumb, apart(k.scrollThumb, rule.graphics, [&](Color thumb) {
            LookTokens moved = k;
            moved.scrollThumb = thumb;
            return scrollFigure(moved, panel, kEveryone);
        }));
}

enum class Mood : std::uint8_t { Dark, Light, Vivid };
enum class Family : std::uint8_t { Luminous, Machined, Printed, Soft, Glass, Hand, Count };
constexpr std::size_t kFamilies = static_cast<std::size_t>(Family::Count);

template <typename T>
using Three = std::array<T, 3>;

/// One coherent material family: the choices it draws its parts from, and how it lights and sets type.
struct FamilySpec {
    std::array<const char*, 6> noun;
    std::array<const char*, 6> adjective;
    const char* material;
    Three<Cap> caps;
    Three<Indicator> indicators;
    Three<Scale> scales;
    Three<Track> tracks;
    Three<Thumb> thumbs;
    Three<SwitchShape> switches;
    Three<ButtonShape> buttons;
    Three<PanelSurface> surfaces;
    Three<Edge> edges;
    Three<MeterStyle> meters;
    Three<FieldShape> fields;
    Three<DropdownMark> marks;
    Three<TabStyle> tabs;
    Three<MenuHighlight> highlights;
    Three<MenuCheck> checks;
    Three<TooltipShape> tips;
    Three<PopupFrame> frames;
    Three<ListRows> rows;
    Three<ListHeader> headers;
    Three<ScrollbarStyle> bars;
    float lightLo, lightHi, shadowLo, shadowHi;
    bool upper;
    float trackingLo, trackingHi;
    float titleWeight, labelWeight;
    const char* typography;
};

const FamilySpec& spec(Family f) {
    using B = ButtonShape;
    using S = SwitchShape;
    using F = FieldShape;
    using M = DropdownMark;
    using T = TabStyle;
    using H = MenuHighlight;
    using C = MenuCheck;
    using P = TooltipShape;
    using Fr = PopupFrame;
    using R = ListRows;
    using Hd = ListHeader;
    using Sb = ScrollbarStyle;
    static const std::array<FamilySpec, kFamilies> kSpecs{{
        {{"Arcade", "Reactor", "Signal", "Circuit", "Nightclub", "Beacon"},
         {"Radioactive", "Midnight", "Electric", "Phosphor", "Ultraviolet", "Voltage"},
         "matte polymer lit from within",
         {Cap::None, Cap::Disc, Cap::Flat}, {Indicator::Glow, Indicator::Dot, Indicator::Glow}, {Scale::Arc, Scale::Segments, Scale::Dots},
         {Track::Line, Track::Fill, Track::Segments}, {Thumb::Glow, Thumb::None, Thumb::Glow}, {S::Pill, S::Lamp, S::Lamp},
         {B::Outline, B::Outline, B::Outline}, {PanelSurface::Flat, PanelSurface::Grid, PanelSurface::Scanlines}, {Edge::Glow, Edge::Glow, Edge::Line},
         {MeterStyle::Segments, MeterStyle::Dots, MeterStyle::Segments},
         {F::Underline, F::Pill, F::Underline}, {M::Triangle, M::Chevron, M::Triangle}, {T::Underline, T::Pill, T::Segmented},
         {H::Bar, H::Fill, H::Bar}, {C::Dot, C::Bar, C::Dot}, {P::Box, P::Pill, P::Box},
         {Fr::Outline, Fr::Outline, Fr::Card}, {R::Plain, R::Rules, R::Plain}, {Hd::Rule, Hd::Plain, Hd::Rule}, {Sb::Glow, Sb::Glow, Sb::Overlay},
         0.6f, 1.0f, 0.0f, 0.0f, true, 0.1f, 0.2f, 700.0f, 600.0f, "condensed technical capitals, glowing"},
        {{"Foundry", "Instrument", "Workshop", "Console", "Engine", "Mill"},
         {"Brushed", "Tempered", "Steel", "Titanium", "Gilded", "Precision"},
         "machined metal",
         {Cap::Machined, Cap::Polygon, Cap::Machined}, {Indicator::Notch, Indicator::Line, Indicator::Notch}, {Scale::Ticks, Scale::Arc, Scale::Ring},
         {Track::Groove, Track::Line, Track::Rail}, {Thumb::Cap, Thumb::Bar, Thumb::Cap}, {S::Lever, S::Rocker, S::Slide},
         {B::Raised, B::Outline, B::Key}, {PanelSurface::Brushed, PanelSurface::Gradient, PanelSurface::Brushed}, {Edge::Bevel, Edge::Line, Edge::Bevel},
         {MeterStyle::Bar, MeterStyle::Segments, MeterStyle::Bar},
         {F::Inset, F::Box, F::Inset}, {M::Triangle, M::Arrows, M::Triangle}, {T::Box, T::Segmented, T::Box},
         {H::Bar, H::Outline, H::Fill}, {C::Bar, C::Tick, C::Tick}, {P::Box, P::Card, P::Box},
         {Fr::Panel, Fr::Card, Fr::Panel}, {R::Stripes, R::Rules, R::Stripes}, {Hd::Band, Hd::Rule, Hd::Band}, {Sb::Groove, Sb::Rail, Sb::Groove},
         0.0f, 0.2f, 0.4f, 0.7f, true, 0.12f, 0.3f, 600.0f, 600.0f, "engraved capitals, tracked wide"},
        {{"Laboratory", "Observatory", "Archive", "Survey", "Atlas", "Almanac"},
         {"Paper", "Ink", "Chart", "Field", "Specimen", "Instrument"},
         "printed card and bakelite",
         {Cap::Fluted, Cap::Flat, Cap::None}, {Indicator::Line, Indicator::Needle, Indicator::Line}, {Scale::Ticks, Scale::Ticks, Scale::Ticks},
         {Track::Rail, Track::Rail, Track::Line}, {Thumb::Cap, Thumb::Bar, Thumb::Cap}, {S::Lever, S::Slide, S::Rocker},
         {B::Key, B::Outline, B::Key}, {PanelSurface::Paper, PanelSurface::Grid, PanelSurface::Dots}, {Edge::Double, Edge::Line, Edge::Double},
         {MeterStyle::Segments, MeterStyle::Bar, MeterStyle::Segments},
         {F::Inset, F::Underline, F::Box}, {M::Triangle, M::Chevron, M::Arrows}, {T::Folder, T::Underline, T::Box},
         {H::Outline, H::Fill, H::Outline}, {C::Tick, C::Tick, C::Dot}, {P::Card, P::Box, P::Card},
         {Fr::Panel, Fr::Card, Fr::Outline}, {R::Rules, R::Rules, R::Stripes}, {Hd::Rule, Hd::Band, Hd::Rule}, {Sb::Rail, Sb::Rail, Sb::Groove},
         0.0f, 0.0f, 0.2f, 0.4f, true, 0.12f, 0.2f, 700.0f, 650.0f, "printed capitals, like a panel's legends"},
        {{"Playroom", "Greenhouse", "Garden", "Aquarium", "Nursery", "Orchard"},
         {"Rubber", "Candy", "Moss", "Coral", "Sunny", "Bubble"},
         "soft rubber and moulded plastic",
         {Cap::Soft, Cap::Dome, Cap::Soft}, {Indicator::Dot, Indicator::Dot, Indicator::Dot}, {Scale::None, Scale::Dots, Scale::Arc},
         {Track::Fill, Track::Groove, Track::Fill}, {Thumb::Disc, Thumb::Glow, Thumb::Disc}, {S::Pill, S::Slide, S::Pill},
         {B::Pill, B::Raised, B::Pill}, {PanelSurface::Flat, PanelSurface::Cells, PanelSurface::Noise}, {Edge::None, Edge::Glow, Edge::None},
         {MeterStyle::Dots, MeterStyle::Segments, MeterStyle::Dots},
         {F::Pill, F::Pill, F::Box}, {M::Chevron, M::Chevron, M::Triangle}, {T::Pill, T::Segmented, T::Pill},
         {H::Fill, H::Fill, H::Outline}, {C::Dot, C::Dot, C::Tick}, {P::Pill, P::Card, P::Pill},
         {Fr::Card, Fr::Card, Fr::Panel}, {R::Stripes, R::Plain, R::Stripes}, {Hd::Plain, Hd::Band, Hd::Plain}, {Sb::Groove, Sb::Overlay, Sb::Groove},
         0.0f, 0.5f, 0.3f, 0.6f, false, 0.0f, 0.04f, 900.0f, 800.0f, "heavy rounded type"},
        {{"Atrium", "Mirage", "Prism", "Lagoon", "Aurora", "Pavilion"},
         {"Frosted", "Crystal", "Iridescent", "Misty", "Opal", "Dawn"},
         "frosted glass over colour",
         {Cap::Glass, Cap::Dome, Cap::Glass}, {Indicator::Dot, Indicator::Dot, Indicator::Dot}, {Scale::Ring, Scale::Segments, Scale::Ring},
         {Track::Groove, Track::Line, Track::Groove}, {Thumb::Glow, Thumb::Disc, Thumb::Glow}, {S::Pill, S::Lamp, S::Pill},
         {B::Glass, B::Glass, B::Glass}, {PanelSurface::Glass, PanelSurface::Glass, PanelSurface::Glass}, {Edge::Bevel, Edge::Glow, Edge::None},
         {MeterStyle::Bar, MeterStyle::Segments, MeterStyle::Bar},
         {F::Glass, F::Glass, F::Pill}, {M::Chevron, M::Arrows, M::Chevron}, {T::Pill, T::Segmented, T::Underline},
         {H::Fill, H::Fill, H::Outline}, {C::Tick, C::Dot, C::Tick}, {P::Glass, P::Glass, P::Card},
         {Fr::Glass, Fr::Glass, Fr::Card}, {R::Plain, R::Plain, R::Stripes}, {Hd::Plain, Hd::Rule, Hd::Plain}, {Sb::Overlay, Sb::Glow, Sb::Overlay},
         0.3f, 0.6f, 0.2f, 0.5f, false, 0.0f, 0.1f, 400.0f, 500.0f, "light, airy type"},
        {{"Studio", "Wall", "Scrapbook", "Alley", "Zine", "Poster"},
         {"Raw", "Scrawled", "Painted", "Crude", "Sprayed", "Torn"},
         "paint and ink laid on by hand",
         {Cap::Sketch, Cap::Soft, Cap::Sketch}, {Indicator::Line, Indicator::Line, Indicator::Line}, {Scale::None, Scale::Arc, Scale::None},
         {Track::Fill, Track::Fill, Track::Fill}, {Thumb::Bar, Thumb::None, Thumb::Bar}, {S::Slide, S::Rocker, S::Slide},
         {B::Sketch, B::Sticker, B::Sketch}, {PanelSurface::Paper, PanelSurface::Noise, PanelSurface::Paper}, {Edge::Rough, Edge::None, Edge::Rough},
         {MeterStyle::Bar, MeterStyle::Bar, MeterStyle::Segments},
         {F::Sketch, F::Sketch, F::Underline}, {M::Chevron, M::Triangle, M::Chevron}, {T::Underline, T::Folder, T::Underline},
         {H::Outline, H::Fill, H::Outline}, {C::Tick, C::Tick, C::Dot}, {P::Sketch, P::Sketch, P::Card},
         {Fr::Sketch, Fr::Sketch, Fr::Panel}, {R::Rules, R::Plain, R::Rules}, {Hd::Rule, Hd::Plain, Hd::Rule}, {Sb::Sketch, Sb::Sketch, Sb::Overlay},
         0.0f, 0.0f, 0.0f, 0.5f, false, -0.02f, 0.04f, 900.0f, 800.0f, "heavy, crude type"},
    }};
    return kSpecs[static_cast<std::size_t>(f)];
}

// ---- the pitch: each choice as a designer would write it ----

const char* words(Cap c) noexcept {
    switch (c) {
    case Cap::Flat: return "flat caps";
    case Cap::Dome: return "domed caps";
    case Cap::Machined: return "knurled metal caps";
    case Cap::Soft: return "soft rubber caps";
    case Cap::Glass: return "glass lenses";
    case Cap::Disc: return "translucent discs";
    case Cap::Fluted: return "fluted bakelite caps";
    case Cap::Sketch: return "hand-drawn caps";
    case Cap::Polygon: return "hex-nut caps";
    case Cap::None: return "bare dials";
    }
    return "";
}

const char* words(Scale s) noexcept {
    switch (s) {
    case Scale::Arc: return "over a lit arc";
    case Scale::Segments: return "inside an LED ring";
    case Scale::Dots: return "inside a ring of dots";
    case Scale::Ticks: return "over printed ticks";
    case Scale::Ring: return "inside a thin ring";
    case Scale::None: return "with no scale";
    }
    return "";
}

const char* words(Indicator i) noexcept {
    switch (i) {
    case Indicator::Line: return "marked with a line";
    case Indicator::Dot: return "marked with a dot";
    case Indicator::Notch: return "marked with a notch";
    case Indicator::Needle: return "marked with a needle";
    case Indicator::Glow: return "marked with a glowing line";
    case Indicator::None: return "with no pointer";
    }
    return "";
}

const char* words(Track t) noexcept {
    switch (t) {
    case Track::Line: return "a hairline track";
    case Track::Groove: return "a groove";
    case Track::Rail: return "twin rails";
    case Track::Segments: return "a row of LED segments";
    case Track::Fill: return "a filling bar";
    }
    return "";
}

const char* words(Thumb t) noexcept {
    switch (t) {
    case Thumb::Disc: return "with a disc thumb";
    case Thumb::Cap: return "with a fader cap";
    case Thumb::Bar: return "with a bar thumb";
    case Thumb::Glow: return "with a glowing bead";
    case Thumb::None: return "with no thumb";
    }
    return "";
}

const char* words(SwitchShape s) noexcept {
    switch (s) {
    case SwitchShape::Pill: return "pill switches";
    case SwitchShape::Rocker: return "rocker switches";
    case SwitchShape::Lever: return "bat levers";
    case SwitchShape::Lamp: return "lamp switches";
    case SwitchShape::Slide: return "slide switches";
    }
    return "";
}

const char* words(ButtonShape b) noexcept {
    switch (b) {
    case ButtonShape::Flat: return "flat buttons";
    case ButtonShape::Raised: return "raised buttons";
    case ButtonShape::Pill: return "pill buttons";
    case ButtonShape::Outline: return "outlined buttons";
    case ButtonShape::Glass: return "glass buttons";
    case ButtonShape::Key: return "keycaps";
    case ButtonShape::Sticker: return "sticker buttons";
    case ButtonShape::Sketch: return "hand-drawn buttons";
    }
    return "";
}

const char* words(PanelSurface s) noexcept {
    switch (s) {
    case PanelSurface::Flat: return "flat colour";
    case PanelSurface::Gradient: return "a soft gradient";
    case PanelSurface::Glass: return "frosted glass";
    case PanelSurface::Brushed: return "brushed metal";
    case PanelSurface::Paper: return "paper";
    case PanelSurface::Grid: return "a printed grid";
    case PanelSurface::Scanlines: return "scanlines";
    case PanelSurface::Noise: return "mottled noise";
    case PanelSurface::Cells: return "a cellular membrane";
    case PanelSurface::Dots: return "a dot screen";
    case PanelSurface::Hatch: return "hatching";
    }
    return "";
}

const char* words(Edge e) noexcept {
    switch (e) {
    case Edge::Line: return "a hairline edge";
    case Edge::Double: return "a double printed frame";
    case Edge::Bevel: return "a bevelled edge";
    case Edge::Glow: return "a glowing edge";
    case Edge::Rough: return "a frame drawn by hand";
    case Edge::None: return "no edge";
    }
    return "";
}

const char* words(TabStyle t) noexcept {
    switch (t) {
    case TabStyle::Underline: return "underlined tabs";
    case TabStyle::Pill: return "pill tabs";
    case TabStyle::Box: return "boxed tabs";
    case TabStyle::Folder: return "folder tabs";
    case TabStyle::Segmented: return "a segmented tab strip";
    }
    return "";
}

const char* words(FieldShape f) noexcept {
    switch (f) {
    case FieldShape::Box: return "boxed fields";
    case FieldShape::Underline: return "underlined fields";
    case FieldShape::Inset: return "inset fields";
    case FieldShape::Pill: return "pill fields";
    case FieldShape::Glass: return "glass fields";
    case FieldShape::Sketch: return "hand-drawn fields";
    }
    return "";
}

const char* words(DropdownMark m) noexcept {
    switch (m) {
    case DropdownMark::Chevron: return "opening with a chevron";
    case DropdownMark::Triangle: return "opening with a triangle";
    case DropdownMark::Arrows: return "opening with up-and-down arrows";
    }
    return "";
}

const char* words(MenuHighlight h) noexcept {
    switch (h) {
    case MenuHighlight::Fill: return "menus highlighted in a band";
    case MenuHighlight::Bar: return "menus marked with a lit bar";
    case MenuHighlight::Outline: return "menus outlined where the pointer is";
    }
    return "";
}

const char* words(TooltipShape s) noexcept {
    switch (s) {
    case TooltipShape::Box: return "boxed tooltips";
    case TooltipShape::Pill: return "pill tooltips";
    case TooltipShape::Glass: return "glass tooltips";
    case TooltipShape::Sketch: return "hand-drawn tooltips";
    case TooltipShape::Card: return "tooltips on lifted cards";
    }
    return "";
}

const char* words(MeterStyle m) noexcept {
    switch (m) {
    case MeterStyle::Bar: return "solid bars";
    case MeterStyle::Segments: return "LED segments";
    case MeterStyle::Dots: return "LED dots";
    }
    return "";
}

const char* words(PopupFrame f) noexcept {
    switch (f) {
    case PopupFrame::Panel: return "popups on panels";
    case PopupFrame::Card: return "popups on lifted cards";
    case PopupFrame::Glass: return "glass popups";
    case PopupFrame::Outline: return "popups outlined in the accent";
    case PopupFrame::Sketch: return "hand-drawn popups";
    }
    return "";
}

const char* words(ListRows r) noexcept {
    switch (r) {
    case ListRows::Plain: return "plain rows";
    case ListRows::Stripes: return "striped rows";
    case ListRows::Rules: return "ruled rows";
    }
    return "";
}

const char* words(ListHeader h) noexcept {
    switch (h) {
    case ListHeader::Rule: return "titles over a rule";
    case ListHeader::Band: return "titles on a band";
    case ListHeader::Plain: return "plain titles";
    }
    return "";
}

const char* words(ScrollbarStyle s) noexcept {
    switch (s) {
    case ScrollbarStyle::Overlay: return "floating scroll bars";
    case ScrollbarStyle::Groove: return "scroll bars in a groove";
    case ScrollbarStyle::Glow: return "glowing scroll bars";
    case ScrollbarStyle::Rail: return "scroll bars on a rail";
    case ScrollbarStyle::Sketch: return "hand-drawn scroll bars";
    }
    return "";
}

/// A colour's hue in degrees, as hsl() takes it.
float hueOf(Color c) noexcept {
    const float hi = std::max({c.r, c.g, c.b});
    const float lo = std::min({c.r, c.g, c.b});
    const float d = hi - lo;
    if (d <= 1.0e-6f) {
        return 0.0f;
    }
    float h = 0.0f;
    if (hi == c.r) {
        h = (c.g - c.b) / d + (c.g < c.b ? 6.0f : 0.0f);
    } else if (hi == c.g) {
        h = (c.b - c.r) / d + 2.0f;
    } else {
        h = (c.r - c.g) / d + 4.0f;
    }
    return h * 60.0f;
}

/// A highlight the walks toward white and black could not settle (keepReadable), sought along the
/// colour wheel for a generated system: a menu's popup and a list's well can lie on either side of
/// a fill in light, and then only another hue stands from both while it carries its row's words
/// (§14). From the lit colour's hue outward, fifteen degrees at a time, opaque, at the lightness
/// words want under them first - dark under light words, pale under dark ones - and further from
/// it after. The first that holds is set; false when none does. readable() keeps to its own
/// promise, colours moved toward white or black; this is the generator's, which designs.
bool settleHighlight(Theme& t, const ReadabilityRule& rule) {
    const LookTokens k = detail::readTokens(t);
    const PanelRange panel = panelRange(k);
    const Color ground = panelGround(k);
    const auto score = [&](Color selection) {
        LookTokens moved = k;
        moved.selection = selection;
        double least = std::numeric_limits<double>::max();
        for (const Color g : rowGrounds(moved, panel, ground)) {
            least = std::min({least, kEveryone(k.text, highlightFace(moved, g)) / rule.button, highlightMarks(moved, g, kEveryone) / rule.shows});
        }
        return least;
    };
    if (score(k.selection) >= 1.0) {
        return true;
    }
    const float hue = hueOf(k.lit);
    const bool lightWords = contrast(k.text, Color::black()) > contrast(k.text, Color::white());
    const float wanted = lightWords ? 0.25f : 0.8f;
    for (int ring = 0; ring <= 12; ++ring) {
        for (const int side : {1, -1}) {
            if ((ring == 0 || ring == 12) && side < 0) {
                continue; // the first hue and the opposite one, once each
            }
            for (int step = 0; step <= 18; ++step) {
                const float lightness = wanted + 0.05f * static_cast<float>((step + 1) / 2) * (step % 2 == 0 ? 1.0f : -1.0f);
                if (lightness < 0.08f || lightness > 0.92f) {
                    continue;
                }
                const Color candidate = hsl(hue + static_cast<float>(side * ring) * 15.0f, 0.7f, lightness);
                if (score(candidate) >= 1.0) {
                    t.setColor(look::ink::kHighlight, candidate);
                    return true;
                }
            }
        }
    }
    return false;
}

} // namespace

Theme readable(Theme theme, const ReadabilityRule& rule) {
    keepReadable(theme, rule, rule.graphics);
    return theme;
}

Color readableInk(Color ink, const Theme& theme, double ratio) {
    // The grounds a product's colour lies on: the editor's ground - its background, under the veil a
    // system lays over its scenery - and its panels' face.
    const Color background = theme.color(theme::kColorBackground).withAlpha(1.0f);
    Color ground = background;
    if (!theme.name(look::kGround).empty()) {
        const float amount = std::clamp(theme.metric(kVeilAmount, 0.0f), 0.0f, 1.0f);
        ground = over(theme.color(kVeil, background).withAlpha(amount), background);
    }
    const Color surface = over(theme.color(theme::kColorSurface, background), background);
    const Color text = theme.color(theme::kColorText).withAlpha(ink.a);
    const auto holds = [&](Color c) {
        return leastContrastSeen(over(c, ground), ground) >= ratio && leastContrastSeen(over(c, surface), surface) >= ratio;
    };
    // Toward the theme's text, a hundredth at a time: no further than it must, so a tint stays one.
    for (int step = 0; step <= 100; ++step) {
        const Color c = Color::lerp(ink, text, static_cast<float>(step) / 100.0f);
        if (holds(c)) {
            return c;
        }
    }
    return text;
}

namespace {

/// The grounds words sit on when Keel's widgets draw themselves: the window, a panel, a raised
/// face (a button, a dropdown's box, a selected tab), a field's fill.
constexpr std::array<ThemeKey, 4> kGrounds{theme::kColorBackground, theme::kColorSurface, theme::kColorSurfaceRaised, theme::kColorTrack};

/// The pairs Keel's widgets draw when no look draws them, held to `rule`, in the tokens they read:
/// words on every ground, the accent against every ground (the lit part of a scale against its
/// track among them), outlines at 3:1 and the focus ring at the graphics figure, a meter's colours
/// on its track, and words on a selection. Each colour moves only as far as it must. The grounds
/// leave room for secondary text `mutedApart` from the text (poleRoom()).
void holdClassic(Theme& t, const ReadabilityRule& rule, double mutedApart) {
    const auto set = [&t](ThemeKey key, Color now) {
        if (now != t.color(key)) {
            t.setColor(key, now);
        }
    };
    // A ground as words meet it: as it is, and under the hover and the pressed overlays a button, a
    // dropdown or a tab lays on it.
    const auto states = [&t](Color ground) {
        return std::array<Color, 3>{ground, over(t.color(theme::kColorHover, Color::transparent()), ground),
                                    over(t.color(theme::kColorPressed, Color::transparent()), ground)};
    };
    const auto worst = [&t, &states](Color ink) {
        double least = std::numeric_limits<double>::max();
        for (const ThemeKey key : kGrounds) {
            for (const Color face : states(t.color(key))) {
                least = std::min(least, kEveryone(ink, face));
            }
        }
        return least;
    };
    // Every ground leaves the words' own side room for the rule and a little more, as a panel does
    // in readable(), in every state: the words keep their side, light or dark.
    const Color text = t.color(theme::kColorText);
    const Color pole = contrast(Color::white(), text) < contrast(Color::black(), text) ? Color::white() : Color::black();
    for (const ThemeKey key : kGrounds) {
        set(key, apart(t.color(key), poleRoom(rule, mutedApart), [&](Color ground) {
                double least = std::numeric_limits<double>::max();
                for (const Color face : states(ground)) {
                    least = std::min(least, kEveryone(pole, face));
                }
                return least;
            }));
    }
    set(theme::kColorText, apart(t.color(theme::kColorText), rule.text, worst));
    set(theme::kColorTextMuted, apart(t.color(theme::kColorTextMuted), rule.muted, worst));
    set(theme::kColorAccent, apart(t.color(theme::kColorAccent), rule.graphics, worst));
    if (t.has(theme::kColorAccentText)) {
        const Color accent = t.color(theme::kColorAccent);
        set(theme::kColorAccentText, apart(t.color(theme::kColorAccentText), rule.text, against(accent)));
    }
    set(theme::kColorBorder, apart(t.color(theme::kColorBorder), 3.0, worst));
    set(theme::kColorFocus, apart(t.color(theme::kColorFocus), rule.graphics, worst));
    const Color track = t.color(theme::kColorTrack);
    for (const ThemeKey key : {theme::kColorMeterLow, theme::kColorMeterHigh, theme::kColorMeterPeak}) {
        set(key, apart(t.color(key), rule.graphics, against(track)));
    }
    // A selection lies over a face with words on it.
    const Color words = t.color(theme::kColorText);
    const Color selection = t.color(theme::kColorSelection, t.color(theme::kColorAccent).withAlpha(0.35f));
    set(theme::kColorSelection, apart(selection, rule.text, [&](Color s) {
            double least = std::numeric_limits<double>::max();
            for (const ThemeKey key : kGrounds) {
                least = std::min(least, kEveryone(words, over(s, t.color(key))));
            }
            return least;
        }));
}

} // namespace

Theme highContrast(Theme t) {
    t.setMetric(artwork::kEnabled, 0.0f);
    // Held a tenth past kHighContrast on every word, as a generated system is, so that it reads as
    // rendered: colours land on 8-bit steps, which can take a hair off a ratio.
    ReadabilityRule rule = kHighContrast;
    rule.text += kRenderMargin;
    rule.muted += kRenderMargin;
    rule.button += kRenderMargin;
    rule.shows += kMarkMargin;
    // What stands behind words and cannot be read flat goes: a textured or glass panel becomes a
    // plain one, glows go out, and so do the sheen, cast shadows, the depth Keel's own widgets can
    // be drawn with, and every other pane of glass. The parts keep their shapes: the product's knob
    // is still its knob. The editor's ground goes back to a plain panel: no scenery, however veiled
    // (§16).
    t.setName(look::kGround, "");
    t.setName(look::part::kPanelSurface, "flat");
    t.setMetric(look::metric::kTexture, 0.0f);
    t.setMetric(look::metric::kLight, 0.0f);
    t.setMetric(look::metric::kSheen, 0.0f);
    t.setMetric(look::metric::kShadow, 0.0f);
    t.setMetric(theme::kMetricDepth, 0.0f);
    const auto plain = [&t](ThemeKey part, std::string_view clear, std::string_view instead) {
        if (t.nameKey(part) == themeKey(clear)) {
            t.setName(part, instead);
        }
    };
    plain(look::part::kFieldShape, "glass", "box");
    plain(look::part::kButtonShape, "glass", "flat");
    plain(look::part::kTooltipShape, "glass", "box");
    plain(look::part::kKnobCap, "glass", "flat");
    plain(look::part::kKnobCap, "disc", "flat"); // a disc is a translucent body lit from within
    // A popup stands off the editor by an outline it is drawn round with, not by glass or by a
    // shadow, which has gone; and a scroll bar's thumb is solid: one laid on part transparent stands
    // from what it lies on only as far as its strength lets it.
    plain(look::part::kPopupFrame, "glass", "outline");
    plain(look::part::kPopupFrame, "card", "outline");
    plain(look::part::kScrollbarStyle, "overlay", "rail");
    if (t.nameKey(look::part::kScrollbarStyle) == 0 && (t.nameKey(look::kAll) != 0 || t.nameKey(look::kScrollbar) != 0)) {
        t.setName(look::part::kScrollbarStyle, "rail"); // a look's own scroll bar floats when none is named
    }
    // Every ground opaque, as it is drawn over the window, and so are the outlines and the focus
    // ring: a translucent line cannot stand far from what it is drawn on, however it moves.
    const Color window = t.color(theme::kColorBackground).withAlpha(1.0f);
    t.setColor(theme::kColorBackground, window);
    for (const ThemeKey key : {theme::kColorSurface, theme::kColorSurfaceRaised, theme::kColorTrack}) {
        t.setColor(key, over(t.color(key), window));
    }
    const Color panel = t.color(theme::kColorSurface);
    for (const ThemeKey key : {theme::kColorBorder, theme::kColorFocus}) {
        t.setColor(key, over(t.color(key), panel));
    }
    // The text as far as it goes on its own side, white or black: that leaves secondary text room
    // between it and the grounds.
    const Color text = t.color(theme::kColorText);
    const bool lightText = contrast(Color::white(), text) < contrast(Color::black(), text);
    t.setColor(theme::kColorText, lightText ? Color::white() : Color::black());
    // The pairs Keel's widgets draw with and without a look, until nothing moves: each step can move
    // a colour another reads. Secondary text lies between the grounds and the text: at the rule from
    // every ground it sits on, and kHighContrastApart from the text, which is what keeps a disabled
    // control's words and a placeholder from passing for the real thing. Every ground leaves room
    // for both. Held for every kind of eyes (§13), the 120 themes of the high-contrast test settle in
    // two passes to six, most in two or three; eight is the bound.
    for (int pass = 0; pass < 8; ++pass) {
        const std::uint64_t before = t.generation();
        holdClassic(t, rule, kHighContrastApart);
        keepReadable(t, rule, rule.graphics, kHighContrastApart);
        // Secondary text's window is narrow: 7:1 from every ground and 2:1 from the text leave it a
        // fiftieth of the way. A whole step back from the text could carry it clean over to the
        // grounds' side, and the step to the grounds then carried it back at every pass, so this one
        // goes no further than it must.
        const Color words = t.color(theme::kColorText);
        const Color muted = t.color(theme::kColorTextMuted);
        if (kEveryone(muted, words) < kHighContrastApart) {
            t.setColor(theme::kColorTextMuted, towardsJust(muted, lightText ? Color::black() : Color::white(), kHighContrastApart,
                                                           [&](Color m) { return kEveryone(m, words); }));
        }
        if (t.generation() == before) {
            break;
        }
    }
    // Outlines and the focus ring drawn so they are seen, not only told apart. A knob's or a
    // slider's track is a ground as deep as the panel it lies on, so it is outlined too.
    t.setMetric(theme::kMetricFocusRing, std::max(t.metric(theme::kMetricFocusRing, 2.0f), 3.0f));
    t.setMetric(theme::kMetricBorder, std::max(t.metric(theme::kMetricBorder, 1.0f), 1.5f));
    t.setMetric(theme::kMetricTrackOutline, std::max(t.metric(theme::kMetricTrackOutline, 0.0f), t.metric(theme::kMetricBorder)));
    return t;
}

Concept generateSystem(std::uint32_t seed) {
    Rng rng(seed);
    const auto family = static_cast<Family>(rng.below(kFamilies));
    const FamilySpec& f = spec(family);
    // Light belongs to the dark: luminous families never take a light ground.
    Mood mood = rng.next() < 0.5f ? Mood::Dark : (rng.next() < 0.6f ? Mood::Light : Mood::Vivid);
    if (family == Family::Luminous) {
        mood = Mood::Dark;
    }
    const bool dark = mood != Mood::Light;
    // A colour scheme around the base hue: complementary, triadic, analogous or split complementary.
    const float h0 = rng.in(0.0f, 360.0f);
    const std::size_t scheme = rng.below(4);
    const float h1 = h0 + (scheme == 0 ? 180.0f : scheme == 1 ? 120.0f : scheme == 2 ? 35.0f : 150.0f);
    const float h2 = h0 + (scheme == 0 ? 150.0f : scheme == 1 ? 240.0f : scheme == 2 ? -35.0f : 210.0f);

    // One of each part from the family, and now and then a cap borrowed from another family: a
    // surprise, never a jumble.
    const auto choose = [&rng](const auto& from) { return from[rng.below(3)]; };
    Cap cap = choose(f.caps);
    const Indicator indicator = choose(f.indicators);
    const Scale scale = choose(f.scales);
    const Track track = choose(f.tracks);
    const Thumb thumb = choose(f.thumbs);
    const SwitchShape toggle = choose(f.switches);
    const ButtonShape button = choose(f.buttons);
    const PanelSurface surface = choose(f.surfaces);
    const Edge edge = choose(f.edges);
    const MeterStyle meter = choose(f.meters);
    const FieldShape field = choose(f.fields);
    const DropdownMark mark = choose(f.marks);
    const TabStyle tab = choose(f.tabs);
    const MenuHighlight highlight = choose(f.highlights);
    const MenuCheck check = choose(f.checks);
    const TooltipShape tip = choose(f.tips);
    if (rng.next() < 0.25f) {
        cap = spec(static_cast<Family>((static_cast<std::size_t>(family) + 1 + rng.below(4)) % kFamilies)).caps[0];
    }
    const float light = dark ? rng.in(f.lightLo, f.lightHi) : 0.0f;
    const float shadow = rng.in(f.shadowLo, f.shadowHi) * (dark ? 0.8f : 1.0f);

    Anchors a{};
    switch (mood) {
    case Mood::Dark: {
        const float l = rng.in(0.04f, 0.09f);
        const float s = rng.in(0.1f, 0.45f);
        a.background = hsl(h0, s, l);
        a.panel = hsl(h0, s, l + 0.035f);
        a.raised = hsl(h0, s, l + 0.08f);
        a.text = hsl(h0, 0.2f, 0.94f);
        a.muted = hsl(h0, 0.18f, 0.68f);
        a.accent = hsl(h1, rng.in(0.85f, 1.0f), rng.in(0.55f, 0.62f));
        a.secondary = hsl(h2, 0.85f, 0.6f);
        a.tertiary = hsl(h1 + 60.0f, 0.8f, 0.62f);
        a.border = hsl(h0, s, l + 0.15f);
        break;
    }
    case Mood::Light: {
        const float l = rng.in(0.91f, 0.96f);
        a.background = hsl(h0, rng.in(0.08f, 0.3f), l);
        a.panel = hsl(h0, 0.25f, std::min(l + 0.035f, 0.99f));
        a.raised = hsl(h0, 0.15f, 0.99f);
        a.text = hsl(h0, 0.35f, 0.12f);
        a.muted = hsl(h0, 0.15f, 0.38f);
        a.accent = hsl(h1, rng.in(0.7f, 0.9f), rng.in(0.42f, 0.5f));
        a.secondary = hsl(h2, 0.7f, 0.5f);
        a.tertiary = hsl(h1 + 60.0f, 0.7f, 0.45f);
        a.border = hsl(h0, 0.15f, 0.82f);
        break;
    }
    case Mood::Vivid: {
        a.background = hsl(h0, rng.in(0.55f, 0.8f), rng.in(0.38f, 0.48f));
        a.panel = hsl(h0, 0.6f, 0.3f);
        a.raised = hsl(h2, 0.85f, 0.62f);
        a.text = hsl(h0, 0.2f, 0.97f);
        a.muted = hsl(h0, 0.35f, 0.84f);
        a.accent = hsl(h1, 0.95f, 0.6f);
        a.secondary = hsl(h2, 0.9f, 0.6f);
        a.tertiary = hsl(h1 + 60.0f, 0.9f, 0.6f);
        a.border = hsl(h0, 0.5f, 0.2f);
        break;
    }
    }
    // Readability first (§9). The panel as drawn, which glass lets the background through, must
    // leave room for text beyond the rule: a saturated yellow at the lightness that suits a blue is
    // too light for white text at 7:1, so it deepens. Then text, muted text and the accent are
    // moved until they reach the rule on it.
    const ReadabilityRule rule;
    const float opacity = surface == PanelSurface::Glass ? 0.55f : 1.0f;
    const auto groundOf = [&](Color panel) { return over(panel.scaledAlpha(opacity), a.background); };
    const Color textPole = dark ? Color::white() : Color::black();
    a.panel = apart(a.panel, rule.text + 0.5, [&](Color panel) { return kEveryone(textPole, groundOf(panel)); });
    const Color ground = groundOf(a.panel);
    a.text = apart(a.text, rule.text, against(ground));
    a.muted = apart(a.muted, rule.muted, against(ground));
    a.accent = apart(a.accent, kLitOnPanel, against(ground));

    const float titleSize = rng.in(16.0f, 22.0f);
    const float tracking = rng.in(f.trackingLo, f.trackingHi);
    const float radius = family == Family::Machined || family == Family::Printed ? rng.in(1.0f, 5.0f) : rng.in(6.0f, 22.0f);
    Builder b(a, radius, family == Family::Hand ? 2.0f : 1.0f, font(titleSize, f.titleWeight, tracking, f.upper, light > 0.5f ? 3.0f : 0.0f),
              font(rng.in(10.0f, 11.5f), f.labelWeight, tracking * 0.8f, f.upper), font(12.0f, f.labelWeight));
    b.part(look::part::kKnobCap, detail::partName(cap)).part(look::part::kKnobIndicator, detail::partName(indicator));
    b.part(look::part::kKnobScale, detail::partName(scale)).part(look::part::kSliderTrack, detail::partName(track));
    b.part(look::part::kSliderThumb, detail::partName(thumb)).part(look::part::kToggleShape, detail::partName(toggle));
    b.part(look::part::kButtonShape, detail::partName(button)).part(look::part::kPanelSurface, detail::partName(surface));
    b.part(look::part::kPanelEdge, detail::partName(edge)).part(look::part::kMeterStyle, detail::partName(meter));
    b.part(look::part::kFieldShape, detail::partName(field)).part(look::part::kDropdownMark, detail::partName(mark));
    b.part(look::part::kTabStyle, detail::partName(tab)).part(look::part::kMenuHighlight, detail::partName(highlight));
    b.part(look::part::kMenuCheck, detail::partName(check)).part(look::part::kTooltipShape, detail::partName(tip));
    b.metric(look::metric::kLight, light).metric(look::metric::kShadow, shadow).metric(look::metric::kGlowRadius, rng.in(3.5f, 6.0f));
    b.metric(look::metric::kShadowRadius, rng.in(2.0f, 10.0f)).metric(look::metric::kShadowOffset, rng.in(1.5f, 6.0f));
    b.metric(look::metric::kSheen, rng.in(0.3f, 0.8f)).metric(look::metric::kCapSize, rng.in(0.58f, 0.82f));
    b.metric(look::metric::kScaleWidth, rng.in(2.5f, 5.0f)).metric(look::metric::kSegments, std::round(rng.in(11.0f, 31.0f)));
    b.metric(look::metric::kTexture, rng.in(0.25f, 0.6f)).metric(look::metric::kRoughness, rng.in(0.6f, 1.0f));
    b.metric(look::metric::kFrost, rng.in(10.0f, 18.0f));
    // The caps a family is known by keep their own material.
    switch (cap) {
    case Cap::Machined:
    case Cap::Polygon:
        b.ink(look::ink::kCap, hsl(h0, 0.06f, dark ? 0.62f : 0.72f));
        break;
    case Cap::Fluted:
        b.ink(look::ink::kCap, hsl(h0, 0.1f, 0.12f)).ink(look::ink::kPointer, hsl(h0, 0.2f, 0.92f));
        break;
    case Cap::Soft:
    case Cap::Sketch:
    case Cap::Dome:
        b.ink(look::ink::kCap, hsl(h2, 0.8f, 0.6f)).ink(look::ink::kPointer, hsl(h0, 0.3f, 0.12f));
        break;
    case Cap::Glass:
        b.ink(look::ink::kCap, Color(1.0f, 1.0f, 1.0f, 0.35f));
        break;
    case Cap::Flat:
    case Cap::Disc:
    case Cap::None:
        break;
    }
    if (mood == Mood::Vivid) {
        // A saturated raised colour is for parts, not for words: buttons and popups take the panel's.
        b.ink(look::ink::kKey, a.panel).ink(look::ink::kPopup, a.panel);
    }

    // The name, drawn here where it always was among the choices, so that a seed names the concept
    // it always named.
    Concept c;
    c.name = rng.next() < 0.3f ? hueName(h1) : f.adjective[rng.below(6)];
    if (!c.name.empty() && c.name[0] >= 'a' && c.name[0] <= 'z') {
        c.name[0] = static_cast<char>(c.name[0] - 'a' + 'A');
    }
    c.name += " ";
    c.name += f.noun[rng.below(6)];
    // Popups, lists and scroll bars came later (docs/VISUAL_SYSTEM.md §14): drawn after everything
    // that was, they leave every earlier choice as it was.
    const PopupFrame frame = choose(f.frames);
    const ListRows rows = choose(f.rows);
    const ListHeader header = choose(f.headers);
    const ScrollbarStyle bar = choose(f.bars);
    b.part(look::part::kPopupFrame, detail::partName(frame)).part(look::part::kListRows, detail::partName(rows));
    b.part(look::part::kListHeader, detail::partName(header)).part(look::part::kScrollbarStyle, detail::partName(bar));

    // Held a little past the rule on everything read as words, so that it reads as rendered and not
    // only as specified: colours land on 8-bit steps, which can take a hair off a ratio.
    ReadabilityRule held = rule;
    held.text += kRenderMargin;
    held.muted += kRenderMargin;
    held.button += kRenderMargin;
    held.shows += kMarkMargin;
    keepReadable(b.theme, held, kLitOnPanel);
    // A highlight no walk toward white or black could settle is sought round the colour wheel (§14).
    static_cast<void>(settleHighlight(b.theme, held));

    // The pitch: one line for each aspect, as a designer would write it up.
    const bool black = mood == Mood::Dark && a.background.r + a.background.g + a.background.b < 0.2f;
    const char* tone = mood == Mood::Dark ? (black ? "black" : "deep") : mood == Mood::Light ? "pale" : "saturated";
    const std::string palette = std::string(tone) + (black ? "" : std::string(" ") + hueName(h0)) + " + " +
                                (light > 0.5f ? "fluorescent " : "") + hueName(h1) + " + " + hueName(h2);
    const char* groundWord = mood == Mood::Dark ? "dark" : mood == Mood::Light ? "pale" : "saturated";
    c.description = "Palette: " + palette + "\nMaterial: " + f.material + "\nKnobs: " + words(cap) + " " + words(scale) + ", " +
                    words(indicator) + "\nFaders: " + words(track) + " " + words(thumb) + "\nSwitches and buttons: " + words(toggle) +
                    " and " + words(button) + "\nTabs, fields and menus: " + words(tab) + ", " + words(field) + " " + words(mark) +
                    ", " + words(highlight) + ", " + words(frame) + ", " + words(tip) + "\nLists: " + words(rows) + " under " +
                    words(header) + ", " + words(bar) + "\nMeters: " + words(meter) + (light > 0.0f ? ", glowing" : "") +
                    "\nPanel: " + words(surface) + " on a " + groundWord + " ground, with " + words(edge) + "\nType: " + f.typography;
    c.theme = std::move(b.theme);
    return c;
}

} // namespace keel::ui::visual
