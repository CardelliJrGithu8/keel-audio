#pragma once

#include <keel/ui/paint/color.hpp>
#include <keel/ui/paint/color_vision.hpp>
#include <keel/ui/paint/geometry.hpp>
#include <keel/ui/paint/stroke.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

// Light, shade and blur (docs/VISUAL_SYSTEM.md §2): the parts of the render vocabulary that are not
// a fill. A soft shape is analytic, one instance at any size; a layer effect and a backdrop run
// offscreen passes over the pixels they touch, at a reduced resolution when the blur is wide. All
// three are drawn by the UI thread's renderer: nothing here runs near audio. Threads: any; values.

namespace keel::ui {

/// A rounded rectangle (or a circle) blurred by a Gaussian: the soft shadow under a control, the
/// halo around a lamp, the shade inside a recessed screen. The renderer computes the blur in closed
/// form, so it costs one instance whatever its size or radius.
struct SoftShape {
    float sigma = 4.0f;  ///< the Gaussian's standard deviation; 0 draws the shape with a hard edge
    float spread = 0.0f; ///< grows the shape before the blur; inset, shrinks the hole instead
    Point offset;        ///< moves the shape; inset, moves the hole, so the shade gathers on the side it moves away from
    bool inset = false;  ///< the blur falls inside the shape and is clipped to it: an inner shadow or an inner glow

    /// How far beyond the shape's own bounds the blur can paint (0 when inset).
    [[nodiscard]] float reach() const noexcept {
        if (inset) {
            return 0.0f;
        }
        return 3.0f * std::max(sigma, 0.0f) + std::max(spread, 0.0f) + std::max(std::abs(offset.x), std::abs(offset.y));
    }
    friend constexpr bool operator==(const SoftShape&, const SoftShape&) noexcept = default;
};

/// A line or a circular arc stroked `width` wide and blurred by a Gaussian: a neon tube, the glow of
/// a lit value arc, a lamp's ring, an LED segment, a cable's halo (Painter::fillSoftLine,
/// fillSoftArc). Drawn in closed form, one instance, like a soft shape: across the stroke the
/// profile is exact; along an arc it is exact while sigma is small against the radius.
struct SoftStroke {
    float width = 2.0f;           ///< the stroke's own width; 0 is a line of light with no body
    float sigma = 4.0f;           ///< the blur; 0 draws the stroke with a hard edge
    LineCap cap = LineCap::Round; ///< Butt ends at the endpoints; Round and Square reach half the width beyond them

    /// How far beyond the stroke's centre line the blur can paint.
    [[nodiscard]] float reach() const noexcept { return 0.5f * std::max(width, 0.0f) + 3.0f * std::max(sigma, 0.0f); }
    friend constexpr bool operator==(const SoftStroke&, const SoftStroke&) noexcept = default;
};

enum class LayerEffectKind : std::uint8_t {
    None,      ///< the layer composites as it is
    Blur,      ///< the content replaced by its blur
    Glow,      ///< the content's blur under it: a halo in `color`, or in the content's own colours (a bloom) when `color` is transparent
    Shadow,    ///< the content's blurred silhouette in `color`, displaced by `offset`, under it
    Pixelate,  ///< the content averaged over square blocks `radius` on a side
    Chromatic, ///< the red and blue of the content pulled `radius` apart along `offset`'s direction (along x when it is zero)
    Vision,    ///< the content as someone with `vision` sees it, pixel by pixel (color_vision.hpp)
};

/// What happens to a layer's content when it composites (Painter::saveLayer): blurs, glows and
/// shadows of anything, text included, where a soft shape covers only rounded rectangles.
struct LayerEffect {
    LayerEffectKind kind = LayerEffectKind::None;
    float radius = 0.0f;                ///< Blur, Glow, Shadow: the Gaussian's sigma; Pixelate: the block; Chromatic: the split
    Color color = Color::transparent(); ///< Glow, Shadow: the effect's colour
    Point offset;                       ///< Glow, Shadow: where the effect sits relative to the content
    float strength = 1.0f;              ///< Glow, Shadow: scales the effect's alpha, 0..4 (above 1 pushes a bloom)
    float emission = 0.0f;              ///< how the effect meets what is below it (Paint::emission); a glow is light, a shadow is not
    bool knockout = false;              ///< Glow, Shadow: draw the effect alone, without the content
    ColorVision vision = ColorVision::Typical; ///< Vision: whose eyes the content is seen with

    [[nodiscard]] static LayerEffect blur(float sigma) noexcept {
        LayerEffect e;
        e.kind = LayerEffectKind::Blur;
        e.radius = sigma;
        return e;
    }
    /// A halo of light: `tint` transparent blooms the content's own colours.
    [[nodiscard]] static LayerEffect glow(float sigma, Color tint = Color::transparent(), float strength = 1.0f) noexcept {
        LayerEffect e;
        e.kind = LayerEffectKind::Glow;
        e.radius = sigma;
        e.color = tint;
        e.strength = strength;
        e.emission = 1.0f;
        return e;
    }
    [[nodiscard]] static LayerEffect shadow(float sigma, Point offset, Color color) noexcept {
        LayerEffect e;
        e.kind = LayerEffectKind::Shadow;
        e.radius = sigma;
        e.offset = offset;
        e.color = color;
        return e;
    }
    [[nodiscard]] static LayerEffect pixelate(float block) noexcept {
        LayerEffect e;
        e.kind = LayerEffectKind::Pixelate;
        e.radius = block;
        return e;
    }
    [[nodiscard]] static LayerEffect chromatic(float split, Point direction = {}) noexcept {
        LayerEffect e;
        e.kind = LayerEffectKind::Chromatic;
        e.radius = split;
        e.offset = direction;
        return e;
    }
    /// The content as someone with `vision` sees it: a design checked for a dichromacy, or shown
    /// as one sees it. Typical vision composites the layer as it is.
    [[nodiscard]] static LayerEffect colorVision(ColorVision vision) noexcept {
        LayerEffect e;
        e.kind = LayerEffectKind::Vision;
        e.vision = vision;
        return e;
    }

    /// How far beyond the layer's bounds the effect can paint, in the layer's own units.
    [[nodiscard]] float reach() const noexcept {
        const float r = std::max(radius, 0.0f);
        switch (kind) {
        case LayerEffectKind::Blur:
            return 3.0f * r;
        case LayerEffectKind::Glow:
        case LayerEffectKind::Shadow:
            return 3.0f * r + std::max(std::abs(offset.x), std::abs(offset.y));
        case LayerEffectKind::Chromatic:
            return r;
        case LayerEffectKind::None:
        case LayerEffectKind::Pixelate:
        case LayerEffectKind::Vision:
            break;
        }
        return 0.0f;
    }
    /// Whether the effect reads or paints any pixel but the one it changes: a partial frame that
    /// touches such a layer takes the whole of it (docs/VISUAL_SYSTEM.md §3).
    [[nodiscard]] bool spreads() const noexcept { return kind != LayerEffectKind::None && kind != LayerEffectKind::Vision; }
    friend constexpr bool operator==(const LayerEffect&, const LayerEffect&) noexcept = default;
};

/// Frosted glass: what is already drawn beneath a rounded rectangle, blurred and re-toned inside it
/// (Painter::fillBackdrop). Paint a translucent fill over it for the glass's own tint and an edge
/// highlight for its rim; the backdrop is only the refraction.
struct Backdrop {
    float sigma = 12.0f;     ///< the blur's standard deviation
    float saturation = 1.0f; ///< 0 grey, 1 unchanged, above 1 richer
    float brightness = 1.0f; ///< scales the blurred colour

    /// How far beyond the shape the backdrop reads what is beneath it.
    [[nodiscard]] float reach() const noexcept { return 3.0f * std::max(sigma, 0.0f); }
    friend constexpr bool operator==(const Backdrop&, const Backdrop&) noexcept = default;
};

} // namespace keel::ui
