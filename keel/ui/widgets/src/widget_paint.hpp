#pragma once

#include <keel/ui/core/element.hpp>
#include <keel/ui/core/look.hpp>

#include <algorithm>
#include <cstdint>
#include <string_view>

// Painting helpers the widgets share (internal to ui/widgets).

namespace keel::ui::detail {

/// Paints `element` with the look it resolves for `part` (keel/ui/widgets/looks.hpp) and makes the
/// look's reach its ink outset. False, with nothing painted and no outset, when it resolves none:
/// the widget then paints itself. Keel's controls manage their own ink outset through this.
bool paintLook(Element& element, Painter& painter, LookPart part, const Rect& box, const LookState& state, LookScratch& scratch);

/// paintLook for a widget that paints several parts - a list's box, its rows and its scroll bar -
/// or one part several times with looks that may differ: the largest reach is gathered into
/// `reach`, and the widget makes it its ink outset once it has painted them all. Set part by part,
/// each outset would replace the last and ask for another paint, every frame.
bool paintLookPart(Element& element, Painter& painter, LookPart part, const Rect& box, const LookState& state, LookScratch& scratch,
                   float& reach);

/// A stable number per control for a hand-drawn look's wobble: the same every frame.
[[nodiscard]] std::uint32_t lookSeed(std::string_view text, Size size) noexcept;

/// The theme's focus ring around a shape, when the element is focused.
void focusRing(Painter& painter, const Element& e, const RoundedRect& shape);

// ---- depth (docs/UI_DESIGN.md §11) --------------------------------------------------------------
//
// One light, from the top left, for the whole set: a control lit differently from its neighbour
// reads as a mistake rather than a choice. Everything below scales with `metric.depth`, which is
// zero by default, so an editor that has not asked for depth paints exactly what it always did.

/// `metric.depth`, clamped: 0 flat, 1 fully dimensional.
[[nodiscard]] inline float depthOf(const Theme& t) noexcept {
    return std::clamp(t.metric(theme::kMetricDepth, 0.0f), 0.0f, 1.0f);
}

/// Where the light comes from, as a unit vector in the painter's coordinates (y grows downward).
inline constexpr Point kLightDirection{-0.55f, -0.71f};

/// The soft shadow a raised round body casts; painted before the body.
void dropShadow(Painter& painter, const Theme& t, Point center, float radius, float depth);

/// A rim that catches the light on one side and loses it on the other, drawn just inside `radius`.
void bevelRing(Painter& painter, const Theme& t, Point center, float radius, float width, float depth);

/// The bloom on a lit face; painted over the body and under whatever the control draws on top.
void specular(Painter& painter, const Theme& t, Point center, float radius, float depth);

/// A trough that reads as cut into the surface: shaded along its lit edge, catching light opposite.
void insetShading(Painter& painter, const Theme& t, const Rect& rect, const Corners& radii, float depth);

} // namespace keel::ui::detail
