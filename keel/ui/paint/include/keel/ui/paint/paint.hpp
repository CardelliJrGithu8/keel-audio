#pragma once

#include <keel/base/fixed_vector.hpp>
#include <keel/ui/paint/color.hpp>
#include <keel/ui/paint/geometry.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>

// What a shape is filled with (docs/UI_DESIGN.md §2): a solid colour, a gradient, or a procedural
// pattern, whose geometry is expressed in the same coordinate space as the shape, and how it meets
// what lies below it (emission, docs/VISUAL_SYSTEM.md §2). Threads: any; a value.

namespace keel::ui {

struct GradientStop {
    float offset = 0.0f; ///< 0..1 along the gradient
    Color color;

    friend constexpr bool operator==(const GradientStop&, const GradientStop&) noexcept = default;
};

enum class PaintKind : std::uint8_t { Solid, LinearGradient, RadialGradient, Pattern };

/// Procedural fills the renderer evaluates at every pixel (docs/VISUAL_SYSTEM.md §2): no texture and
/// no asset, sharp at any scale, deterministic, and the same in a partial frame as in a whole one.
/// Each mixes Paint::color (the first colour) with Pattern::other (the second) in proportions the
/// kind decides; `weight` means what the kind says.
enum class PatternKind : std::uint8_t {
    Stripes, ///< bands `period` apart across `angle`; `weight` of each period is the first colour (scanlines, hazard stripes, hatching)
    Grid,    ///< lines `weight * period` wide every `period` on both axes, in the first colour (graph paper, LED grids)
    Dots,    ///< discs `weight * period` across on a lattice `period` apart, in the first colour (halftone, perforated metal, dot screens)
    Checker, ///< squares `period` on a side; the first colour where the square's row and column differ in parity
    Grain,   ///< an independent random mix in every `period`-sized cell (film grain, paper tooth, sensor noise)
    Noise,   ///< smooth fractal value noise with features about `period` across; `weight` 0 is soft clouds, 1 hard-edged blotches
    Cells,   ///< cellular walls `weight` of a cell thick around cells about `period` across, in the first colour (membranes, scales, foam)
    Brushed, ///< random fibres `period` wide running along `angle` (brushed metal, bristle, wood grain)
};

struct Pattern {
    PatternKind kind = PatternKind::Stripes;
    Color other = Color::transparent(); ///< the second colour
    Point origin;                       ///< anchors the lattice
    float period = 8.0f;                ///< the lattice spacing; the renderer refuses nothing, but below a pixel it aliases
    float angle = 0.0f;                 ///< radians from +x toward +y
    float weight = 0.5f;                ///< 0..1, per kind
    std::uint32_t seed = 0;             ///< Grain, Noise, Cells, Brushed: which random field (taken modulo 2^24)

    friend constexpr bool operator==(const Pattern&, const Pattern&) noexcept = default;
};

struct Paint {
    static constexpr std::uint32_t kMaxStops = 8;

    PaintKind kind = PaintKind::Solid;
    Color color = Color::black(); ///< Solid; Pattern: the first colour
    Point start;                   ///< LinearGradient: from; RadialGradient: centre
    Point end;                     ///< LinearGradient: to
    float radius = 0.0f;           ///< RadialGradient
    base::FixedVector<GradientStop, kMaxStops> stops;
    Pattern pattern; ///< Pattern
    /// How the paint meets what is below it: 0 (the default) covers it, as ordinary paint does; 1
    /// adds to it, as light does, so it shows as itself on black and brightens a lit surface without
    /// hiding it. Between the two, a mix (the premultiplied alpha is scaled by 1 - emission). Neon,
    /// phosphor, glow and bloom are drawn with it (docs/VISUAL_SYSTEM.md §2). Every kind honours it.
    float emission = 0.0f;

    Paint() noexcept = default;
    Paint(Color c) noexcept : color(c) {} // NOLINT(google-explicit-constructor): a colour is the common paint

    [[nodiscard]] static Paint solid(Color c) noexcept { return Paint(c); }
    /// `first` is drawn where the pattern says; `p.other` fills the rest.
    [[nodiscard]] static Paint patterned(Color first, const Pattern& p) noexcept {
        Paint paint(first);
        paint.kind = PaintKind::Pattern;
        paint.pattern = p;
        return paint;
    }
    /// The same paint as light: see `emission`.
    [[nodiscard]] Paint withEmission(float amount) const noexcept {
        Paint p = *this;
        p.emission = std::clamp(amount, 0.0f, 1.0f);
        return p;
    }
    /// Stops beyond kMaxStops are dropped.
    [[nodiscard]] static Paint linear(Point from, Point to, std::initializer_list<GradientStop> stopList) noexcept {
        Paint p;
        p.kind = PaintKind::LinearGradient;
        p.start = from;
        p.end = to;
        for (const GradientStop& s : stopList) {
            static_cast<void>(p.stops.pushBack(s));
        }
        return p;
    }
    [[nodiscard]] static Paint radial(Point center, float radius, std::initializer_list<GradientStop> stopList) noexcept {
        Paint p;
        p.kind = PaintKind::RadialGradient;
        p.start = center;
        p.radius = radius;
        for (const GradientStop& s : stopList) {
            static_cast<void>(p.stops.pushBack(s));
        }
        return p;
    }

    /// Whether the paint hides what is below it everywhere it covers (light never does).
    [[nodiscard]] bool isOpaque() const noexcept {
        if (emission > 0.0f) {
            return false;
        }
        if (kind == PaintKind::Solid) {
            return color.isOpaque();
        }
        if (kind == PaintKind::Pattern) {
            return color.isOpaque() && pattern.other.isOpaque();
        }
        for (const GradientStop& s : stops) {
            if (!s.color.isOpaque()) {
                return false;
            }
        }
        return !stops.empty();
    }
    [[nodiscard]] bool isVisible() const noexcept {
        if (kind == PaintKind::Solid) {
            return !color.isTransparent();
        }
        if (kind == PaintKind::Pattern) {
            return !color.isTransparent() || !pattern.other.isTransparent();
        }
        for (const GradientStop& s : stops) {
            if (!s.color.isTransparent()) {
                return true;
            }
        }
        return false;
    }
    [[nodiscard]] Paint transformed(const Transform& t) const noexcept {
        Paint p = *this;
        p.start = t.apply(start);
        p.end = t.apply(end);
        p.radius = radius * t.uniformScale();
        p.pattern.origin = t.apply(pattern.origin);
        p.pattern.period = pattern.period * t.uniformScale();
        p.pattern.angle = pattern.angle + std::atan2(t.b, t.a);
        return p;
    }

    friend bool operator==(const Paint& x, const Paint& y) noexcept {
        if (x.kind != y.kind || x.color != y.color || x.start != y.start || x.end != y.end || x.radius != y.radius ||
            x.stops.size() != y.stops.size() || x.pattern != y.pattern || x.emission != y.emission) {
            return false;
        }
        for (std::uint32_t i = 0; i < x.stops.size(); ++i) {
            if (x.stops[i] != y.stops[i]) {
                return false;
            }
        }
        return true;
    }
};

} // namespace keel::ui
