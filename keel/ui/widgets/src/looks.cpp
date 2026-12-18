#include <keel/ui/widgets/looks.hpp>
#include <keel/ui/widgets/visual_systems.hpp>

#include "parametric_look.hpp"
#include "widget_paint.hpp"

#include <keel/ui/core/scene.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace keel::ui {

const Look* builtinLook(ThemeKey name) noexcept {
    // Keel's own looks are also where the scene finds them for the ink it draws itself, a tooltip
    // (look::builtin): registered once, the first time any widget asks for one.
    static const bool registered = [] {
        look::registerBuiltin(themeKey(look::kParametric), &detail::parametricLook());
        look::registerBuiltin(themeKey(visual::kSceneryLook), &detail::sceneryLook());
        return true;
    }();
    static_cast<void>(registered);
    return look::builtin(name);
}

const Look* resolveLook(const Element& element, LookPart part) noexcept {
    const Theme& theme = element.theme();
    const Scene* scene = element.scene();
    const auto find = [&](ThemeKey name) -> const Look* {
        if (name == 0) {
            return nullptr;
        }
        const Look* found = scene != nullptr ? scene->looks().find(name) : nullptr;
        if (found == nullptr) {
            found = builtinLook(name);
        }
        return found != nullptr && found->paints(part) ? found : nullptr;
    };
    if (part == LookPart::Ground) {
        // A ground is painted only by the look its theme names for grounds: an element's own look,
        // or one on "look.all", may predate them (docs/VISUAL_SYSTEM.md §16).
        return find(theme.nameKey(look::kGround));
    }
    if (!element.lookName().empty()) {
        if (const Look* own = find(themeKey(element.lookName()))) {
            return own;
        }
    }
    if (const Look* family = find(theme.nameKey(look::tokenFor(part)))) {
        return family;
    }
    return find(theme.nameKey(look::kAll));
}

namespace detail {

bool paintLook(Element& element, Painter& painter, LookPart part, const Rect& box, const LookState& state, LookScratch& scratch) {
    const Look* look = resolveLook(element, part);
    if (look == nullptr) {
        element.setInkOutset(0.0f);
        return false;
    }
    const Theme& theme = element.theme();
    look->paint(painter, part, box, state, theme, scratch);
    // The reach is measured from `box`; the element's bounds hold it, so this may overstate a
    // little, which only repaints a little more.
    element.setInkOutset(look->reach(part, box, theme));
    return true;
}

bool paintLookPart(Element& element, Painter& painter, LookPart part, const Rect& box, const LookState& state, LookScratch& scratch,
                   float& reach) {
    const Look* look = resolveLook(element, part);
    if (look == nullptr) {
        return false;
    }
    const Theme& theme = element.theme();
    look->paint(painter, part, box, state, theme, scratch);
    reach = std::max(reach, look->reach(part, box, theme));
    return true;
}

std::uint32_t lookSeed(std::string_view text, Size size) noexcept {
    std::uint32_t h = 2166136261u;
    for (const char c : text) {
        h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
    }
    h = (h ^ static_cast<std::uint32_t>(size.width)) * 16777619u;
    h = (h ^ static_cast<std::uint32_t>(size.height)) * 16777619u;
    return h;
}

namespace {

float metricIn(const Theme& t, ThemeKey key, float fallback, float lo, float hi) noexcept {
    const float v = t.metric(key, fallback);
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

float metricIn(const Theme& t, const look::MetricVocabulary& m) noexcept {
    return metricIn(t, m.token, m.fallback, m.minimum, m.maximum);
}

// The index of the name token's value among `names`, or 0 (the first, the default) for anything else.
template <std::size_t N>
std::uint8_t choice(const Theme& t, ThemeKey token, const std::array<std::string_view, N>& names) noexcept {
    const ThemeKey value = t.nameKey(token);
    for (std::size_t i = 0; i < N; ++i) {
        if (themeKey(names[i]) == value) {
            return static_cast<std::uint8_t>(i);
        }
    }
    return 0;
}

constexpr std::array<std::string_view, 10> kCaps{"flat", "dome", "machined", "soft", "glass", "disc", "fluted", "sketch", "polygon", "none"};
constexpr std::array<std::string_view, 6> kIndicators{"line", "dot", "notch", "needle", "glow", "none"};
constexpr std::array<std::string_view, 6> kScales{"arc", "segments", "dots", "ticks", "ring", "none"};
constexpr std::array<std::string_view, 5> kTracks{"line", "groove", "rail", "segments", "fill"};
constexpr std::array<std::string_view, 5> kThumbs{"disc", "cap", "bar", "glow", "none"};
constexpr std::array<std::string_view, 5> kSwitches{"pill", "rocker", "lever", "lamp", "slide"};
constexpr std::array<std::string_view, 8> kButtons{"flat", "raised", "pill", "outline", "glass", "key", "sticker", "sketch"};
constexpr std::array<std::string_view, 11> kSurfaces{"flat", "gradient", "glass", "brushed", "paper", "grid",
                                                     "scanlines", "noise", "cells", "dots", "hatch"};
constexpr std::array<std::string_view, 6> kEdges{"line", "double", "bevel", "glow", "rough", "none"};
constexpr std::array<std::string_view, 3> kMeters{"bar", "segments", "dots"};
constexpr std::array<std::string_view, 6> kFields{"box", "underline", "inset", "pill", "glass", "sketch"};
constexpr std::array<std::string_view, 3> kMarks{"chevron", "triangle", "arrows"};
constexpr std::array<std::string_view, 5> kTabs{"underline", "pill", "box", "folder", "segmented"};
constexpr std::array<std::string_view, 3> kHighlights{"fill", "bar", "outline"};
constexpr std::array<std::string_view, 3> kChecks{"tick", "dot", "bar"};
constexpr std::array<std::string_view, 5> kTooltips{"box", "pill", "glass", "sketch", "card"};
constexpr std::array<std::string_view, 5> kFrames{"panel", "card", "glass", "outline", "sketch"};
constexpr std::array<std::string_view, 3> kRows{"plain", "stripes", "rules"};
constexpr std::array<std::string_view, 3> kHeaders{"rule", "band", "plain"};
constexpr std::array<std::string_view, 5> kScrollbars{"overlay", "groove", "glow", "rail", "sketch"};

// The parts as look::partVocabulary() lists them, each over the name list it is parsed with above.
constexpr std::array<look::PartVocabulary, 20> kPartTable{{
    {look::part::kKnobCap, "look.knob.cap", "Knob cap", LookPart::Knob, kCaps},
    {look::part::kKnobIndicator, "look.knob.indicator", "Knob pointer", LookPart::Knob, kIndicators},
    {look::part::kKnobScale, "look.knob.scale", "Knob scale", LookPart::Knob, kScales},
    {look::part::kSliderTrack, "look.slider.track", "Slider track", LookPart::Slider, kTracks},
    {look::part::kSliderThumb, "look.slider.thumb", "Slider thumb", LookPart::Slider, kThumbs},
    {look::part::kToggleShape, "look.toggle.shape", "Switch", LookPart::Toggle, kSwitches},
    {look::part::kButtonShape, "look.button.shape", "Button", LookPart::Button, kButtons},
    {look::part::kPanelSurface, "look.panel.surface", "Panel surface", LookPart::Panel, kSurfaces},
    {look::part::kPanelEdge, "look.panel.edge", "Panel edge", LookPart::Panel, kEdges},
    {look::part::kMeterStyle, "look.meter.style", "Meter", LookPart::Meter, kMeters},
    {look::part::kFieldShape, "look.field.shape", "Text field", LookPart::Field, kFields},
    {look::part::kDropdownMark, "look.dropdown.mark", "Dropdown mark", LookPart::Dropdown, kMarks},
    {look::part::kTabStyle, "look.tab.style", "Tabs", LookPart::Tab, kTabs},
    {look::part::kMenuHighlight, "look.menu.highlight", "Menu highlight", LookPart::MenuItem, kHighlights},
    {look::part::kMenuCheck, "look.menu.check", "Menu check", LookPart::MenuItem, kChecks},
    {look::part::kTooltipShape, "look.tooltip.shape", "Tooltip", LookPart::Tooltip, kTooltips},
    {look::part::kPopupFrame, "look.popup.frame", "Popup frame", LookPart::Popup, kFrames},
    {look::part::kListRows, "look.list.rows", "List rows", LookPart::Row, kRows},
    {look::part::kListHeader, "look.list.header", "List titles", LookPart::Row, kHeaders},
    {look::part::kScrollbarStyle, "look.scrollbar.style", "Scroll bar", LookPart::Scrollbar, kScrollbars},
}};

// The metrics the look reads, each with the range readTokens clamps it to and the value it uses
// when a theme sets none. readTokens reads every one through these, so the list cannot drift.
constexpr look::MetricVocabulary kMetricLight{look::metric::kLight, "look.light", "Light", 0.0f, 1.0f, 0.0f, false};
constexpr look::MetricVocabulary kMetricGlowRadius{look::metric::kGlowRadius, "look.glowRadius", "Glow radius", 0.5f, 40.0f, 4.0f, false};
constexpr look::MetricVocabulary kMetricShadow{look::metric::kShadow, "look.shadow", "Shadow", 0.0f, 1.0f, 0.0f, false};
constexpr look::MetricVocabulary kMetricShadowRadius{look::metric::kShadowRadius, "look.shadowRadius", "Shadow radius", 0.0f, 40.0f, 4.0f, false};
constexpr look::MetricVocabulary kMetricShadowOffset{look::metric::kShadowOffset, "look.shadowOffset", "Shadow offset", -20.0f, 20.0f, 2.0f, false};
constexpr look::MetricVocabulary kMetricSheen{look::metric::kSheen, "look.sheen", "Sheen", 0.0f, 1.0f, 0.5f, false};
constexpr look::MetricVocabulary kMetricCapSize{look::metric::kCapSize, "look.capSize", "Cap size", 0.3f, 0.95f, 0.72f, false};
constexpr look::MetricVocabulary kMetricScaleWidth{look::metric::kScaleWidth, "look.scaleWidth", "Scale width", 0.5f, 16.0f, 3.0f, false};
constexpr look::MetricVocabulary kMetricSegments{look::metric::kSegments, "look.segments", "Segments", 3.0f, 64.0f, 21.0f, true};
constexpr look::MetricVocabulary kMetricRoughness{look::metric::kRoughness, "look.roughness", "Roughness", 0.0f, 1.0f, 0.5f, false};
constexpr look::MetricVocabulary kMetricTexture{look::metric::kTexture, "look.texture", "Texture", 0.0f, 1.0f, 0.5f, false};
constexpr look::MetricVocabulary kMetricTexturePeriod{look::metric::kTexturePeriod, "look.texturePeriod", "Texture period", 0.0f, 200.0f, 0.0f, false};
constexpr look::MetricVocabulary kMetricFrost{look::metric::kFrost, "look.frost", "Frost", 0.0f, 64.0f, 10.0f, false};
constexpr look::MetricVocabulary kMetricTilt{look::metric::kTilt, "look.tilt", "Tilt", -0.3f, 0.3f, 0.03f, false};
// Two of the framework's metrics, which the look reads as well.
constexpr look::MetricVocabulary kMetricRadius{theme::kMetricRadius, "radius", "Corner radius", 0.0f, 64.0f, 6.0f, false};
constexpr look::MetricVocabulary kMetricBorder{theme::kMetricBorder, "border", "Outline width", 0.0f, 8.0f, 1.0f, false};
constexpr std::array<look::MetricVocabulary, 16> kMetricTable{
    kMetricLight,     kMetricGlowRadius, kMetricShadow, kMetricShadowRadius, kMetricShadowOffset, kMetricSheen,
    kMetricCapSize,   kMetricScaleWidth, kMetricSegments, kMetricRoughness, kMetricTexture, kMetricTexturePeriod,
    kMetricFrost,     kMetricTilt,       kMetricRadius,   kMetricBorder};

// The inks and what each falls back to: readTokens draws each in its own token, else in this.
constexpr std::array<look::InkVocabulary, 14> kInkTable{{
    {look::ink::kCap, "look.cap", "Knob cap, thumb, lever", theme::kColorSurfaceRaised},
    {look::ink::kKey, "look.key", "Button face", theme::kColorSurfaceRaised},
    {look::ink::kPointer, "look.pointer", "Knob pointer", look::ink::kMark},
    {look::ink::kEdge, "look.edge", "Outlines", theme::kColorBorder},
    {look::ink::kLit, "look.lit", "Lit", theme::kColorAccent},
    {look::ink::kUnlit, "look.unlit", "Unlit", theme::kColorTrack},
    {look::ink::kMark, "look.mark", "Marks and ticks", theme::kColorText},
    {look::ink::kGlow, "look.glow", "Glow", look::ink::kLit},
    {look::ink::kPattern, "look.pattern", "Surface pattern", theme::kColorBorder},
    {look::ink::kWell, "look.well", "Field well", theme::kColorTrack},
    {look::ink::kHighlight, "look.highlight", "Highlight", theme::kColorSelection},
    {look::ink::kTip, "look.tip", "Tooltip", theme::kColorSurfaceRaised},
    {look::ink::kPopup, "look.popup", "Popup face", theme::kColorSurfaceRaised},
    {look::ink::kThumb, "look.thumb", "Scroll thumb", look::ink::kMark},
}};

} // namespace

LookTokens readTokens(const Theme& t) {
    LookTokens k;
    k.text = t.color(theme::kColorText);
    k.surface = t.color(theme::kColorSurface);
    k.raised = t.color(theme::kColorSurfaceRaised);
    k.background = t.color(theme::kColorBackground);
    k.borderInk = t.color(theme::kColorBorder);
    k.track = t.color(theme::kColorTrack);
    k.shadowInk = t.color(theme::kColorShadow, Color(0.0f, 0.0f, 0.0f, 0.5f)).withAlpha(1.0f);
    k.highlight = t.color(theme::kColorSpecular, Color::white()).withAlpha(1.0f);
    k.meterLow = t.color(theme::kColorMeterLow);
    k.meterHigh = t.color(theme::kColorMeterHigh);
    k.meterPeak = t.color(theme::kColorMeterPeak);
    k.cap = t.color(look::ink::kCap, k.raised);
    k.edge = t.color(look::ink::kEdge, k.borderInk);
    k.lit = t.color(look::ink::kLit, t.color(theme::kColorAccent));
    k.unlit = t.color(look::ink::kUnlit, k.track);
    k.mark = t.color(look::ink::kMark, k.text);
    k.key = t.color(look::ink::kKey, k.raised);
    k.glow = t.color(look::ink::kGlow, k.lit);
    k.pattern = t.color(look::ink::kPattern, k.borderInk);
    k.well = t.color(look::ink::kWell, k.track);
    k.selection = t.color(look::ink::kHighlight, t.color(theme::kColorSelection, k.lit.withAlpha(0.35f)));
    k.tip = t.color(look::ink::kTip, k.raised);
    k.popup = t.color(look::ink::kPopup, k.raised);
    k.light = metricIn(t, kMetricLight);
    k.glowRadius = metricIn(t, kMetricGlowRadius);
    k.shadow = metricIn(t, kMetricShadow);
    k.shadowRadius = metricIn(t, kMetricShadowRadius);
    k.shadowOffset = metricIn(t, kMetricShadowOffset);
    k.sheen = metricIn(t, kMetricSheen);
    k.capSize = metricIn(t, kMetricCapSize);
    k.scaleWidth = metricIn(t, kMetricScaleWidth);
    k.segments = std::round(metricIn(t, kMetricSegments));
    k.roughness = metricIn(t, kMetricRoughness);
    k.texture = metricIn(t, kMetricTexture);
    k.texturePeriod = metricIn(t, kMetricTexturePeriod);
    k.frost = metricIn(t, kMetricFrost);
    k.tilt = metricIn(t, kMetricTilt);
    k.radius = metricIn(t, kMetricRadius);
    k.border = metricIn(t, kMetricBorder);
    k.trackOutline = std::max(t.metric(theme::kMetricTrackOutline, 0.0f), 0.0f);
    k.capShape = static_cast<Cap>(choice(t, look::part::kKnobCap, kCaps));
    k.indicator = static_cast<Indicator>(choice(t, look::part::kKnobIndicator, kIndicators));
    k.scale = static_cast<Scale>(choice(t, look::part::kKnobScale, kScales));
    k.track2 = static_cast<Track>(choice(t, look::part::kSliderTrack, kTracks));
    k.thumb = static_cast<Thumb>(choice(t, look::part::kSliderThumb, kThumbs));
    k.switchShape = static_cast<SwitchShape>(choice(t, look::part::kToggleShape, kSwitches));
    k.button = static_cast<ButtonShape>(choice(t, look::part::kButtonShape, kButtons));
    k.surfaceKind = static_cast<Surface>(choice(t, look::part::kPanelSurface, kSurfaces));
    k.edgeKind = static_cast<Edge>(choice(t, look::part::kPanelEdge, kEdges));
    k.meter = static_cast<MeterStyle>(choice(t, look::part::kMeterStyle, kMeters));
    k.field = static_cast<FieldShape>(choice(t, look::part::kFieldShape, kFields));
    k.dropdownMark = static_cast<DropdownMark>(choice(t, look::part::kDropdownMark, kMarks));
    k.tab = static_cast<TabStyle>(choice(t, look::part::kTabStyle, kTabs));
    k.menuHighlight = static_cast<MenuHighlight>(choice(t, look::part::kMenuHighlight, kHighlights));
    k.menuCheck = static_cast<MenuCheck>(choice(t, look::part::kMenuCheck, kChecks));
    k.tooltip = static_cast<TooltipShape>(choice(t, look::part::kTooltipShape, kTooltips));
    k.popupFrame = static_cast<PopupFrame>(choice(t, look::part::kPopupFrame, kFrames));
    k.rows = static_cast<ListRows>(choice(t, look::part::kListRows, kRows));
    k.header = static_cast<ListHeader>(choice(t, look::part::kListHeader, kHeaders));
    k.scrollbar = static_cast<ScrollbarStyle>(choice(t, look::part::kScrollbarStyle, kScrollbars));
    // A scroll bar's thumb is lit where it lies in a groove or glows, and drawn in the mark's colour
    // where it floats, rides a rail or is drawn by hand.
    k.scrollThumb = t.color(look::ink::kThumb, k.scrollbar == ScrollbarStyle::Groove || k.scrollbar == ScrollbarStyle::Glow ? k.lit : k.mark);
    // The pointer is drawn in its own colour. By default that is the mark's for a line, a notch or a
    // needle, and the lit colour for a dot or a glowing line, which are lights.
    k.pointer = t.color(look::ink::kPointer, k.indicator == Indicator::Dot || k.indicator == Indicator::Glow ? k.lit : k.mark);
    return k;
}

// The enums count in the order of these names, which is how choice() maps a name to its enum.
std::string_view partName(Cap choice) noexcept { return kCaps[static_cast<std::size_t>(choice)]; }
std::string_view partName(Indicator choice) noexcept { return kIndicators[static_cast<std::size_t>(choice)]; }
std::string_view partName(Scale choice) noexcept { return kScales[static_cast<std::size_t>(choice)]; }
std::string_view partName(Track choice) noexcept { return kTracks[static_cast<std::size_t>(choice)]; }
std::string_view partName(Thumb choice) noexcept { return kThumbs[static_cast<std::size_t>(choice)]; }
std::string_view partName(SwitchShape choice) noexcept { return kSwitches[static_cast<std::size_t>(choice)]; }
std::string_view partName(ButtonShape choice) noexcept { return kButtons[static_cast<std::size_t>(choice)]; }
std::string_view partName(Surface choice) noexcept { return kSurfaces[static_cast<std::size_t>(choice)]; }
std::string_view partName(Edge choice) noexcept { return kEdges[static_cast<std::size_t>(choice)]; }
std::string_view partName(MeterStyle choice) noexcept { return kMeters[static_cast<std::size_t>(choice)]; }
std::string_view partName(FieldShape choice) noexcept { return kFields[static_cast<std::size_t>(choice)]; }
std::string_view partName(DropdownMark choice) noexcept { return kMarks[static_cast<std::size_t>(choice)]; }
std::string_view partName(TabStyle choice) noexcept { return kTabs[static_cast<std::size_t>(choice)]; }
std::string_view partName(MenuHighlight choice) noexcept { return kHighlights[static_cast<std::size_t>(choice)]; }
std::string_view partName(MenuCheck choice) noexcept { return kChecks[static_cast<std::size_t>(choice)]; }
std::string_view partName(TooltipShape choice) noexcept { return kTooltips[static_cast<std::size_t>(choice)]; }
std::string_view partName(PopupFrame choice) noexcept { return kFrames[static_cast<std::size_t>(choice)]; }
std::string_view partName(ListRows choice) noexcept { return kRows[static_cast<std::size_t>(choice)]; }
std::string_view partName(ListHeader choice) noexcept { return kHeaders[static_cast<std::size_t>(choice)]; }
std::string_view partName(ScrollbarStyle choice) noexcept { return kScrollbars[static_cast<std::size_t>(choice)]; }

float wobble(std::uint32_t seed, std::uint32_t index) noexcept {
    std::uint32_t h = seed * 0x9e3779b9u ^ index * 0x85ebca6bu;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return static_cast<float>(h >> 8) / 8388608.0f - 1.0f;
}

void sketchCircle(Path& path, Point centre, float radius, float amount, std::uint32_t seed) {
    // A hand does not close a circle where it began: the stroke overshoots a little, and its radius
    // drifts smoothly rather than jittering point by point.
    constexpr int kPoints = 28;
    path.clear();
    const float overshoot = 0.25f + 0.2f * wobble(seed, 99);
    const float lean = 0.04f * amount * wobble(seed, 98);
    for (int i = 0; i <= kPoints; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kPoints);
        const float angle = 2.0f * std::numbers::pi_v<float> * (t * (1.0f + overshoot * 0.1f)) + wobble(seed, 97);
        const float drift = amount * (0.05f * wobble(seed, static_cast<std::uint32_t>(i / 4)) + 0.02f * wobble(seed, static_cast<std::uint32_t>(i + 50)));
        const float r = radius * (1.0f + drift);
        const Point q{centre.x + r * std::cos(angle) * (1.0f + lean), centre.y + r * std::sin(angle) * (1.0f - lean)};
        if (i == 0) {
            path.moveTo(q);
        } else {
            path.lineTo(q);
        }
    }
}

void sketchRect(Path& path, const Rect& rect, float amount, std::uint32_t seed) {
    // Each side a slightly bent line; the corners overshoot, as a quick hand's do.
    path.clear();
    const Point corners[4] = {{rect.x, rect.y}, {rect.right(), rect.y}, {rect.right(), rect.bottom()}, {rect.x, rect.bottom()}};
    for (int side = 0; side < 4; ++side) {
        const Point a = corners[side];
        const Point b = corners[(side + 1) % 4];
        const Point along = (b - a).normalized();
        const Point across = along.perpendicular();
        const auto jitter = [&](std::uint32_t k) { return amount * wobble(seed, static_cast<std::uint32_t>(side * 8) + k); };
        const Point start = a - along * (1.5f * amount * (0.5f + 0.5f * wobble(seed, 200 + static_cast<std::uint32_t>(side)))) + across * jitter(0);
        const Point middle = Point::lerp(a, b, 0.5f + 0.1f * wobble(seed, 300 + static_cast<std::uint32_t>(side))) + across * (1.5f * jitter(1));
        const Point end = b + along * (1.5f * amount * (0.5f + 0.5f * wobble(seed, 400 + static_cast<std::uint32_t>(side)))) + across * jitter(2);
        path.moveTo(start);
        path.quadTo(middle, end);
    }
}

Paint lightPaint(Color color, float strength) noexcept {
    return Paint(color.scaledAlpha(std::clamp(strength, 0.0f, 1.0f))).withEmission(1.0f);
}

void glowArc(Painter& p, Point centre, float radius, float from, float sweep, float width, const LookTokens& k, float light, LineCap cap) {
    if (light <= 0.0f) {
        return;
    }
    p.fillSoftArc(centre, radius, from, sweep, SoftStroke{std::max(width * 2.5f, k.glowRadius * 0.8f), k.glowRadius, cap},
                  lightPaint(k.glow, 0.55f * light));
    p.fillSoftArc(centre, radius, from, sweep, SoftStroke{width * 1.3f, std::max(k.glowRadius * 0.3f, 1.0f), cap},
                  lightPaint(k.glow, 0.8f * light));
}

void glowLine(Painter& p, Point from, Point to, float width, const LookTokens& k, float light, LineCap cap) {
    if (light <= 0.0f) {
        return;
    }
    p.fillSoftLine(from, to, SoftStroke{std::max(width * 2.5f, k.glowRadius * 0.8f), k.glowRadius, cap}, lightPaint(k.glow, 0.55f * light));
    p.fillSoftLine(from, to, SoftStroke{width * 1.3f, std::max(k.glowRadius * 0.3f, 1.0f), cap}, lightPaint(k.glow, 0.8f * light));
}

void ParametricLook::paint(Painter& painter, LookPart part, const Rect& box, const LookState& state, const Theme& theme,
                           LookScratch& scratch) const {
    if (box.isEmpty() || !std::isfinite(box.width) || !std::isfinite(box.height)) {
        return;
    }
    const LookTokens k = readTokens(theme);
    switch (part) {
    case LookPart::Knob:
        paintKnob(painter, box, state, k, scratch);
        break;
    case LookPart::Slider:
        paintSlider(painter, box, state, k, scratch);
        break;
    case LookPart::Toggle:
        paintToggle(painter, box, state, k, scratch);
        break;
    case LookPart::Button:
        paintButton(painter, box, state, k, scratch);
        break;
    case LookPart::Panel:
        paintPanel(painter, box, state, k, theme, scratch);
        break;
    case LookPart::Meter:
        paintMeter(painter, box, state, k, scratch);
        break;
    case LookPart::Field:
        paintField(painter, box, state, k, scratch);
        break;
    case LookPart::Dropdown:
        paintDropdown(painter, box, state, k, scratch);
        break;
    case LookPart::Tab:
        paintTab(painter, box, state, k, scratch);
        break;
    case LookPart::MenuItem:
        paintMenuItem(painter, box, state, k, scratch);
        break;
    case LookPart::Tooltip:
        paintTooltip(painter, box, state, k, scratch);
        break;
    case LookPart::Popup:
        paintPopup(painter, box, state, k, theme, scratch);
        break;
    case LookPart::List:
        paintList(painter, box, state, k, scratch);
        break;
    case LookPart::Row:
        paintRow(painter, box, state, k, scratch);
        break;
    case LookPart::Scrollbar:
        paintScrollbar(painter, box, state, k, scratch);
        break;
    case LookPart::Ground:
        break; // the parametric look paints no ground (paints())
    }
}

float ParametricLook::reach(LookPart part, const Rect& box, const Theme& theme) const noexcept {
    static_cast<void>(box);
    const float light = metricIn(theme, look::metric::kLight, 0.0f, 0.0f, 1.0f);
    // A glow's halo is wider than the stroke it lights (glowArc, glowLine): its half width, and as much
    // again past a round end, before the three sigma of its blur.
    const float glowRadius = metricIn(theme, look::metric::kGlowRadius, 4.0f, 0.5f, 40.0f);
    const float halo = std::max(metricIn(theme, look::metric::kScaleWidth, 3.0f, 0.5f, 16.0f) * 2.5f, glowRadius * 0.8f);
    const float glow = light > 0.0f ? 3.0f * glowRadius + halo + 2.0f : 0.0f;
    const float shade = metricIn(theme, look::metric::kShadow, 0.0f, 0.0f, 1.0f) > 0.0f
                            ? 3.0f * metricIn(theme, look::metric::kShadowRadius, 4.0f, 0.0f, 40.0f) +
                                  std::abs(metricIn(theme, look::metric::kShadowOffset, 2.0f, -20.0f, 20.0f)) + 1.0f
                            : 0.0f;
    float reach = std::max(glow, shade);
    if (part == LookPart::Button && theme.nameKey(look::part::kButtonShape) == themeKey("sticker")) {
        reach = std::max(reach, 10.0f); // a sticker leans past its box, with a margin and a shadow of its own
    }
    // A line drawn by hand overshoots its corners (sketchRect): at most this far outside the box.
    const float roughness = metricIn(theme, look::metric::kRoughness, 0.5f, 0.0f, 1.0f);
    const float sketched = 2.0f + 4.0f * roughness;
    const ThemeKey sketch = themeKey("sketch");
    // A rough panel edge is drawn by hand too, a little inside the panel (paintPanel).
    const float roughEdge = theme.nameKey(look::part::kPanelEdge) == themeKey("rough") ? sketchReach(1.0f + 3.0f * roughness, 1.8f, 1.0f) : 0.0f;
    switch (part) {
    case LookPart::Field:
    case LookPart::Dropdown:
    case LookPart::List:
        if (theme.nameKey(look::part::kFieldShape) == sketch) {
            reach = std::max(reach, sketched);
        }
        break;
    case LookPart::Panel:
        reach = std::max(reach, roughEdge);
        break;
    case LookPart::Popup: {
        const ThemeKey frame = theme.nameKey(look::part::kPopupFrame);
        if (frame == themeKey("card")) {
            reach = std::max(reach, kCardShadowReach);
        } else if (frame == sketch) {
            reach = std::max(reach, sketchReach(1.0f + 2.5f * roughness, 1.8f, 1.0f));
        } else if (frame == 0 || frame == themeKey("panel")) {
            reach = std::max(reach, roughEdge); // drawn as a panel
        }
        break;
    }
    case LookPart::Scrollbar:
        if (theme.nameKey(look::part::kScrollbarStyle) == sketch) {
            reach = std::max(reach, sketchReach(0.5f + roughness, 2.0f, 0.5f));
        }
        break;
    case LookPart::Tab:
        reach = std::max(reach, 2.0f); // a segment reaches across the strip's gap to meet its neighbour
        break;
    case LookPart::Tooltip:
        if (theme.nameKey(look::part::kTooltipShape) == sketch) {
            reach = std::max(reach, sketched);
        } else if (theme.nameKey(look::part::kTooltipShape) == themeKey("card")) {
            reach = std::max(reach, kCardShadowReach); // a card casts its own shadow, whatever the theme's
        }
        break;
    case LookPart::Knob:
    case LookPart::Slider:
    case LookPart::Toggle:
    case LookPart::Button:
    case LookPart::Meter:
    case LookPart::MenuItem:
    case LookPart::Row:
    case LookPart::Ground:
        break;
    }
    return reach;
}

const ParametricLook& parametricLook() noexcept {
    static const ParametricLook look;
    return look;
}

} // namespace detail

namespace look {

std::span<const PartVocabulary> partVocabulary() noexcept { return detail::kPartTable; }
std::span<const MetricVocabulary> metricVocabulary() noexcept { return detail::kMetricTable; }
std::span<const InkVocabulary> inkVocabulary() noexcept { return detail::kInkTable; }

Color effectiveInk(const Theme& theme, ThemeKey ink) {
    const detail::LookTokens k = detail::readTokens(theme);
    const std::array<std::pair<ThemeKey, Color>, 14> drawn{{{ink::kCap, k.cap},
                                                            {ink::kKey, k.key},
                                                            {ink::kPointer, k.pointer},
                                                            {ink::kEdge, k.edge},
                                                            {ink::kLit, k.lit},
                                                            {ink::kUnlit, k.unlit},
                                                            {ink::kMark, k.mark},
                                                            {ink::kGlow, k.glow},
                                                            {ink::kPattern, k.pattern},
                                                            {ink::kWell, k.well},
                                                            {ink::kHighlight, k.selection},
                                                            {ink::kTip, k.tip},
                                                            {ink::kPopup, k.popup},
                                                            {ink::kThumb, k.scrollThumb}}};
    for (const auto& [key, colour] : drawn) {
        if (key == ink) {
            return colour;
        }
    }
    return theme.color(ink);
}

} // namespace look

} // namespace keel::ui
