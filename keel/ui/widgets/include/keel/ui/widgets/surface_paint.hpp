#pragma once
#include <keel/ui/core/visual_design.hpp>
#include <keel/ui/paint/painter.hpp>

namespace keel::ui::visual {
/// All functions are UI-thread painting. No background job, timer, asset load or audio dependency.
/// Scratch belongs to the element; it retains path storage between paints.
[[nodiscard]] bool active(const Theme& theme) noexcept;
[[nodiscard]] float boundedMetric(const Theme& theme, ThemeKey key, float fallback, float low,
                                  float high) noexcept;
void paintSurface(Painter& painter, const Rect& bounds, const Theme& theme, Color base, Path& scratch,
                  bool control = false, bool highlighted = false, bool enabled = true,
                  float radiusOverride = -1.0f, bool border = true);
void paintDial(Painter& painter, const Rect& face, const Theme& theme, float value, float origin,
               bool hovered, bool enabled, Path& scratch);
/// A bounded, inward-contained halo. Does not require blur passes or paint outside element bounds.
void paintGlow(Painter& painter, Point center, float radius, Color color, float strength);
} // namespace keel::ui::visual
