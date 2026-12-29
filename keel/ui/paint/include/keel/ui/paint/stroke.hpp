#pragma once

#include <keel/ui/paint/path.hpp>

#include <cstdint>
#include <span>
#include <vector>

// Stroking (docs/UI_DESIGN.md §1): the outline of a stroked polyline as polygons whose
// non-zero union is the stroke. Round joins and caps make the exact Minkowski sum of the line
// with a disc; miter and bevel joins add the usual wedges. Threads: any.

namespace keel::ui {

enum class LineCap : std::uint8_t { Butt, Round, Square };
enum class LineJoin : std::uint8_t { Miter, Round, Bevel };

struct StrokeStyle {
    float width = 1.0f;
    LineCap cap = LineCap::Butt;
    LineJoin join = LineJoin::Miter;
    float miterLimit = 4.0f; ///< miter length over stroke width beyond which a join bevels

    friend constexpr bool operator==(const StrokeStyle&, const StrokeStyle&) noexcept = default;
};

/// Builds stroke outlines; keeps its scratch buffers so that repeated strokes do not allocate.
class Stroker {
public:
    /// Appends the stroke outline of every contour of `flat` to `out` as closed polygons with
    /// positive orientation; fill `out` with FillRule::NonZero. `tolerance` bounds the deviation
    /// of round joins and caps (same units as the points).
    void stroke(const FlatPath& flat, const StrokeStyle& style, float tolerance, FlatPath& out);
    /// Flattens `verbs`/`points` under `transform`, then strokes in the output space.
    void stroke(std::span<const PathVerb> verbs, std::span<const Point> points, const StrokeStyle& style,
                const Transform& transform, float tolerance, FlatPath& out);
    void stroke(const Path& path, const StrokeStyle& style, const Transform& transform, float tolerance, FlatPath& out) {
        stroke(path.verbs(), path.points(), style, transform, tolerance, out);
    }

private:
    std::vector<Point> scratch_;
    FlatPath flat_;
};

/// Convenience for one-off use (allocates scratch); see Stroker for repeated strokes.
void strokeFlatPath(const FlatPath& flat, const StrokeStyle& style, float tolerance, FlatPath& out);
void strokePath(const Path& path, const StrokeStyle& style, const Transform& transform, float tolerance, FlatPath& out);

} // namespace keel::ui
