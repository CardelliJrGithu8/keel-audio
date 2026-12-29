#pragma once

// The parametric look's implementation (keel/ui/widgets/looks.hpp, docs/VISUAL_SYSTEM.md §5):
// its choices as enums, the tokens read once per paint, and the painters of each family.
// Private to the widgets module.

#include <keel/ui/core/look.hpp>
#include <keel/ui/widgets/looks.hpp>

#include <array>
#include <cstdint>
#include <numbers>
#include <string_view>

namespace keel::ui::detail {

enum class Cap : std::uint8_t { Flat, Dome, Machined, Soft, Glass, Disc, Fluted, Sketch, Polygon, None };
enum class Indicator : std::uint8_t { Line, Dot, Notch, Needle, Glow, None };
enum class Scale : std::uint8_t { Arc, Segments, Dots, Ticks, Ring, None };
enum class Track : std::uint8_t { Line, Groove, Rail, Segments, Fill };
enum class Thumb : std::uint8_t { Disc, Cap, Bar, Glow, None };
enum class SwitchShape : std::uint8_t { Pill, Rocker, Lever, Lamp, Slide };
enum class ButtonShape : std::uint8_t { Flat, Raised, Pill, Outline, Glass, Key, Sticker, Sketch };
enum class Surface : std::uint8_t { Flat, Gradient, Glass, Brushed, Paper, Grid, Scanlines, Noise, Cells, Dots, Hatch };
enum class Edge : std::uint8_t { Line, Double, Bevel, Glow, Rough, None };
enum class MeterStyle : std::uint8_t { Bar, Segments, Dots };
enum class FieldShape : std::uint8_t { Box, Underline, Inset, Pill, Glass, Sketch };
enum class DropdownMark : std::uint8_t { Chevron, Triangle, Arrows };
enum class TabStyle : std::uint8_t { Underline, Pill, Box, Folder, Segmented };
enum class MenuHighlight : std::uint8_t { Fill, Bar, Outline };
enum class MenuCheck : std::uint8_t { Tick, Dot, Bar };
enum class TooltipShape : std::uint8_t { Box, Pill, Glass, Sketch, Card };
enum class PopupFrame : std::uint8_t { Panel, Card, Glass, Outline, Sketch };
enum class ListRows : std::uint8_t { Plain, Stripes, Rules };
enum class ListHeader : std::uint8_t { Rule, Band, Plain };
enum class ScrollbarStyle : std::uint8_t { Overlay, Groove, Glow, Rail, Sketch };

/// Everything the parametric look reads from a theme, resolved once per paint. Aligned to 16 bytes:
/// MSVC's optimiser copies one of two of its colours, chosen by a condition (readTokens: the
/// pointer's and the scroll thumb's fallbacks), with an aligned 16-byte load, which faults on an
/// object that is not. At 448 bytes every one happened to land aligned; at 484, a temporary in
/// lookContrast did not, and the Guarded build crashed there (docs/VISUAL_SYSTEM.md §14).
struct alignas(16) LookTokens {
    // colours
    Color cap, key, pointer, edge, lit, unlit, mark, glow, pattern, well, selection, tip, popup, scrollThumb;
    Color text, surface, raised, background, borderInk, shadowInk, highlight, track;
    Color meterLow, meterHigh, meterPeak;
    // metrics
    float light = 0.0f;
    float glowRadius = 4.0f;
    float shadow = 0.0f;
    float shadowRadius = 4.0f;
    float shadowOffset = 2.0f;
    float sheen = 0.5f;
    float capSize = 0.72f;
    float scaleWidth = 3.0f;
    float segments = 21.0f;
    float roughness = 0.5f;
    float texture = 0.5f;
    float texturePeriod = 0.0f; ///< 0: the surface's own
    float frost = 10.0f;
    float tilt = 0.03f;
    float radius = 6.0f;
    float border = 1.0f;
    float trackOutline = 0.0f; ///< theme::kMetricTrackOutline: a meter's range outlined in the border ink (§15)
    // parts
    Cap capShape = Cap::Flat;
    Indicator indicator = Indicator::Line;
    Scale scale = Scale::Arc;
    Track track2 = Track::Line;
    Thumb thumb = Thumb::Disc;
    SwitchShape switchShape = SwitchShape::Pill;
    ButtonShape button = ButtonShape::Flat;
    Surface surfaceKind = Surface::Flat;
    Edge edgeKind = Edge::Line;
    MeterStyle meter = MeterStyle::Bar;
    FieldShape field = FieldShape::Box;
    DropdownMark dropdownMark = DropdownMark::Chevron;
    TabStyle tab = TabStyle::Underline;
    MenuHighlight menuHighlight = MenuHighlight::Fill;
    MenuCheck menuCheck = MenuCheck::Tick;
    TooltipShape tooltip = TooltipShape::Box;
    PopupFrame popupFrame = PopupFrame::Panel;
    ListRows rows = ListRows::Plain;
    ListHeader header = ListHeader::Rule;
    ScrollbarStyle scrollbar = ScrollbarStyle::Overlay;
};

[[nodiscard]] LookTokens readTokens(const Theme& theme);

/// The name a theme gives each choice in its look::part tokens, as readTokens reads it back.
[[nodiscard]] std::string_view partName(Cap choice) noexcept;
[[nodiscard]] std::string_view partName(Indicator choice) noexcept;
[[nodiscard]] std::string_view partName(Scale choice) noexcept;
[[nodiscard]] std::string_view partName(Track choice) noexcept;
[[nodiscard]] std::string_view partName(Thumb choice) noexcept;
[[nodiscard]] std::string_view partName(SwitchShape choice) noexcept;
[[nodiscard]] std::string_view partName(ButtonShape choice) noexcept;
[[nodiscard]] std::string_view partName(Surface choice) noexcept;
[[nodiscard]] std::string_view partName(Edge choice) noexcept;
[[nodiscard]] std::string_view partName(MeterStyle choice) noexcept;
[[nodiscard]] std::string_view partName(FieldShape choice) noexcept;
[[nodiscard]] std::string_view partName(DropdownMark choice) noexcept;
[[nodiscard]] std::string_view partName(TabStyle choice) noexcept;
[[nodiscard]] std::string_view partName(MenuHighlight choice) noexcept;
[[nodiscard]] std::string_view partName(MenuCheck choice) noexcept;
[[nodiscard]] std::string_view partName(TooltipShape choice) noexcept;
[[nodiscard]] std::string_view partName(PopupFrame choice) noexcept;
[[nodiscard]] std::string_view partName(ListRows choice) noexcept;
[[nodiscard]] std::string_view partName(ListHeader choice) noexcept;
[[nodiscard]] std::string_view partName(ScrollbarStyle choice) noexcept;

/// The knob's travel, the same as Keel's own knob draws: from the lower left, three quarters of a turn.
constexpr float kDialStart = std::numbers::pi_v<float> * 0.75f;
constexpr float kDialSweep = std::numbers::pi_v<float> * 1.5f;

/// How much darker an unselected folder tab is than the selected one, which joins the page.
constexpr float kFolderIdleShade = 0.1f;

/// How a button's face changes with its state and its shape (paintButton). The readability model
/// reads the same numbers (visual_concepts.cpp, buttonFaces): a label must read on its face in
/// every state the button shows it in, at rest, hovered and pressed. A lift or a shade is the
/// fraction of the way to white or to black; an outline's and glass's figures are opacities.
namespace button {
constexpr float kHoverLift = 0.06f;    ///< hovered
constexpr float kPressShade = 0.12f;   ///< pressed
constexpr float kRaisedLift = 0.1f;    ///< Raised, Pill: the gradient's top, at rest and hovered
constexpr float kRaisedShade = 0.12f;  ///< and its foot
constexpr float kPressedShade = 0.02f; ///< the foot when pressed, the top then flat
constexpr float kKeyTopLift = 0.12f;   ///< Key: the lit top of its face
constexpr float kOutlineRest = 0.04f;  ///< Outline: the lit colour across its face
constexpr float kOutlineHover = 0.08f;
constexpr float kOutlinePress = 0.18f;
constexpr float kGlassRest = 0.3f;     ///< Glass: its key over what it frosts
constexpr float kGlassPress = 0.5f;
constexpr float kGlassSheen = 0.16f;   ///< and white across its top, per unit of sheen, over
constexpr float kGlassGleam = 0.04f;   ///< a gleam it always has
} // namespace button

/// How each panel surface lays down its shading and its texture (paintPanel). The readability
/// model reads the same numbers (visual_concepts.cpp, panelRange), so that what it measures text
/// against is what is drawn. A texture's alphas are per unit of its strength, `texture * 2`; a
/// lift or a shade is the fraction of the way to white or to black.
namespace panel {
constexpr float kGradientLift = 0.06f;  ///< Gradient: its top
constexpr float kGradientShade = 0.1f;  ///< and its foot
constexpr float kBrushedLift = 0.08f;   ///< Brushed: the corner the light falls on
constexpr float kBrushedShade = 0.08f;  ///< and the one it leaves
constexpr float kBrushedWhite = 0.05f;  ///< its bright strokes
constexpr float kBrushedBlack = 0.06f;  ///< and its dark ones
constexpr float kPaperMottle = 0.35f;   ///< Paper: mottling in its colour shaded by kPaperMottleShade
constexpr float kPaperMottleShade = 0.12f;
constexpr float kPaperGrain = 0.18f;    ///< and grain in its colour shaded by kPaperGrainShade
constexpr float kPaperGrainShade = 0.25f;
constexpr float kGrid = 0.3f;           ///< Grid, Cells, Dots, Hatch: the pattern ink
constexpr float kCells = 0.35f;
constexpr float kDots = 0.3f;
constexpr float kHatch = 0.25f;
constexpr float kScanlines = 0.22f;     ///< Scanlines: black
constexpr float kNoise = 0.6f;          ///< Noise: its colour lifted by kNoiseLift
constexpr float kNoiseLift = 0.14f;
constexpr float kGlassBody = 0.55f;     ///< Glass: its colour over what it frosts
constexpr float kGlassSheen = 0.1f;     ///< and white along its top, per unit of sheen
constexpr float kGlassFrostSaturation = 1.2f; ///< what it frosts, a little richer
constexpr float kGlassFrostBrightness = 1.04f; ///< and a little brighter
/// What glass is read over. It frosts whatever is behind it - scenery, a photograph, colour - which a
/// theme cannot know; readability takes it as the background moved up to this far toward white or
/// toward black. Scenery that strays further is the product's to measure (docs/VISUAL_SYSTEM.md §9).
constexpr float kGlassScenery = 0.2f;
} // namespace panel

/// A card tooltip, and a card popup, casts a shadow of its own, whatever the theme's shadow metric:
/// its blur and its fall, and so how far it reaches beyond the card.
constexpr float kCardShadowSigma = 6.0f;
constexpr float kCardShadowOffset = 3.0f;
constexpr float kCardShadowReach = 3.0f * kCardShadowSigma + kCardShadowOffset + 1.0f;

/// How a list's rows and titles, a popup's glass and a scroll bar's thumb are laid down (paintRow,
/// paintPopup, paintScrollbar). The readability model reads the same numbers (visual_concepts.cpp),
/// so that what it measures words and thumbs against is what is drawn (docs/VISUAL_SYSTEM.md §14).
namespace list {
constexpr float kStripe = 0.06f;     ///< Stripes: every other row, the text's colour laid this thick over its well
constexpr float kBand = 0.12f;       ///< Band: a row of titles, the same
constexpr float kRule = 0.6f;        ///< Rules: the edge's colour at this opacity under each row
constexpr float kHover = 0.25f;      ///< the row under the pointer: the highlight at this opacity
constexpr float kBarBand = 0.5f;     ///< a highlight marked by a lit bar: its band at this much of the highlight
constexpr float kOutlineBand = 0.3f; ///< one marked by an outline: the same
/// Overlay: the thumb in its colour at this opacity. At a half, black on white stood 3.3:1 and on
/// a pane's darkest end 2.6:1, short of the 3:1 a thumb is held to; at six tenths a pole reaches
/// it on every dark and every pale ground. Not on a mid-toned one (§14).
constexpr float kOverlayRest = 0.6f;
constexpr float kOverlayHeld = 0.85f; ///< and while it is held
constexpr float kGlassFace = 0.8f;   ///< Glass: a popup's face over the editor it frosts
} // namespace list

/// A deterministic wobble in -1..1 for hand-drawn outlines: the same every frame for the same seed.
[[nodiscard]] float wobble(std::uint32_t seed, std::uint32_t index) noexcept;
/// A closed outline around `centre` at `radius`, wandering by `amount` of the radius, into `path`.
void sketchCircle(Path& path, Point centre, float radius, float amount, std::uint32_t seed);
/// A rectangle's outline drawn by hand into `path`: corners and edges wandering by `amount` dips.
void sketchRect(Path& path, const Rect& rect, float amount, std::uint32_t seed);

/// Light added under a lit part: the colour at `strength` with emission, or nothing at zero.
[[nodiscard]] Paint lightPaint(Color color, float strength) noexcept;

/// The panel as the look draws it, flat: its colour over the background, glass at the opacity it
/// lays down. What the readability model reads graphics against (visual::lookContrast).
[[nodiscard]] Color panelGround(const LookTokens& k) noexcept;
/// How much of what lies under it a lit meter segment or dot lets through, as a light does.
constexpr float kMeterEmission = 0.3f;
/// Whether a lit meter segment or dot in `colour` is a light (it adds kMeterEmission of what lies
/// under it, and glows) or ink (it covers): a light only where it is lighter than the panel. A light
/// on a pale panel took the panel's light into itself, toward its own unlit ghost: Surreal's dots
/// stood 1.4:1 from it (docs/VISUAL_SYSTEM.md §13). Read by paintMeter and by the readability model.
[[nodiscard]] bool meterGlows(const LookTokens& k, Color colour) noexcept;

/// The light around a lit stroke, as a lit tube has it: a tight bloom hugging the stroke over a
/// wide halo whose body is wider than the stroke, since a thin line blurred wide is dim. Nothing
/// when `light` is zero.
void glowArc(Painter& p, Point centre, float radius, float from, float sweep, float width, const LookTokens& k, float light,
             LineCap cap = LineCap::Round);
void glowLine(Painter& p, Point from, Point to, float width, const LookTokens& k, float light, LineCap cap = LineCap::Round);

void paintKnob(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch);
void paintSlider(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch);
void paintToggle(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch);
void paintButton(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch);
void paintPanel(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, const Theme& theme, LookScratch& scratch);
void paintMeter(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch);
void paintField(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch);
void paintDropdown(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch);
void paintTab(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch);
void paintMenuItem(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch);
void paintTooltip(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch);
void paintPopup(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, const Theme& theme, LookScratch& scratch);
void paintList(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch);
void paintRow(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch);
void paintScrollbar(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch);

/// What marks a highlighted menu row and a selected list row, over its band: the band filled with
/// the highlight, or a fainter band with a lit bar along its left or a lit outline around it.
void paintHighlight(Painter& p, const Rect& band, const LookTokens& k, float light);

/// A groove scroll bar's track: the unlit colour laid on the panel, opaque, so that its thumb
/// stands from it the same over a list, a popup or the panel itself.
[[nodiscard]] Color scrollGroove(const LookTokens& k) noexcept;

/// How far a hand-drawn outline reaches beyond the box it is drawn around (sketchRect): a side's
/// ends overshoot its corners by up to one and a half times `amount` and wander `amount` across,
/// and the side bows out by at most a quarter more than that; the stroke adds half its width.
/// `inset` is how far inside the box the outline is drawn.
[[nodiscard]] constexpr float sketchReach(float amount, float strokeWidth, float inset) noexcept {
    return 1.5f * amount + 0.5f * strokeWidth - inset;
}

/// The soft shadow `shape` casts, its blur and its fall `scale` of the look's own; nothing
/// without the look's shadow metric.
void castShadow(Painter& p, const RoundedRect& shape, const LookTokens& k, float scale = 1.0f);

/// How dark a cast shadow is laid, per unit of the look's shadow metric: its ink's opacity. A glass
/// pane frosts its own, and the readability model reads it there (visual_concepts.cpp).
constexpr float kCastShadowInk = 0.7f;

class ParametricLook final : public Look {
public:
    /// Every family but an editor's ground, which a visual system's scenery paints (sceneryLook()).
    [[nodiscard]] bool paints(LookPart part) const noexcept override { return part != LookPart::Ground; }
    void paint(Painter& painter, LookPart part, const Rect& box, const LookState& state, const Theme& theme,
               LookScratch& scratch) const override;
    [[nodiscard]] float reach(LookPart part, const Rect& box, const Theme& theme) const noexcept override;
};

[[nodiscard]] const ParametricLook& parametricLook() noexcept;

/// The look that paints a visual system's scenery as an editor's ground, veiled so that words read
/// on it (visual_systems.cpp; visual::kSceneryLook).
[[nodiscard]] const Look& sceneryLook() noexcept;

} // namespace keel::ui::detail
