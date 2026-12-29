#pragma once

#include <keel/ui/paint/geometry.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// Vector paths (docs/UI_DESIGN.md §1): verbs and points in the caller's coordinate space,
// flattened into polylines in device space for the rasteriser. Threads: any; a Path is a value.

namespace keel::ui {

enum class FillRule : std::uint8_t {
    NonZero, ///< winding number != 0 is inside
    EvenOdd, ///< odd winding number is inside
};

enum class PathVerb : std::uint8_t { Move, Line, Quad, Cubic, Close };

struct FlatContour {
    std::uint32_t begin = 0; ///< first point in FlatPath::points
    std::uint32_t count = 0;
    bool closed = false;
};

/// A path flattened into polylines. Reused across frames: clear() keeps the capacity.
struct FlatPath {
    std::vector<Point> points;
    std::vector<FlatContour> contours;

    void clear() noexcept {
        points.clear();
        contours.clear();
    }
    [[nodiscard]] bool empty() const noexcept { return contours.empty(); }
    [[nodiscard]] Rect bounds() const noexcept;

    void moveTo(Point p);
    void lineTo(Point p);
    void close() noexcept;
    /// Appends `pts` as one contour.
    void addPolygon(std::span<const Point> pts, bool closed);
};

/// Flattens verbs and points (the storage form shared with display lists) after `transform`,
/// so that `tolerance` is the maximum deviation from the true curve in the output space.
void flattenPath(std::span<const PathVerb> verbs, std::span<const Point> points, const Transform& transform,
                 float tolerance, FlatPath& out);

/// Conservative bounds from the control points, after `transform`.
[[nodiscard]] Rect pathBounds(std::span<const PathVerb> verbs, std::span<const Point> points,
                              const Transform& transform) noexcept;

/// FNV-1a over verbs and point bits; equal paths hash equal, which the renderer's atlases rely on.
[[nodiscard]] std::uint64_t hashPath(std::span<const PathVerb> verbs, std::span<const Point> points) noexcept;

class Path {
public:
    Path() = default;

    Path& moveTo(Point p);
    Path& lineTo(Point p);
    Path& quadTo(Point control, Point end);
    Path& cubicTo(Point control1, Point control2, Point end);
    Path& close();

    Path& addRect(const Rect& rect);
    Path& addRoundedRect(const RoundedRect& rounded);
    Path& addCircle(Point center, float radius);
    Path& addEllipse(const Rect& bounds);
    /// An open arc of `sweepRadians` from `startRadians` (angles grow with y, so clockwise on
    /// screen); starts a new contour.
    Path& addArc(Point center, float radius, float startRadians, float sweepRadians);
    Path& addPolyline(std::span<const Point> pts, bool closed);
    Path& addLine(Point from, Point to);

    void clear() noexcept;
    void reserve(std::size_t verbCount, std::size_t pointCount);

    [[nodiscard]] bool empty() const noexcept { return verbs_.empty(); }
    [[nodiscard]] std::span<const PathVerb> verbs() const noexcept { return verbs_; }
    [[nodiscard]] std::span<const Point> points() const noexcept { return points_; }
    [[nodiscard]] Point currentPoint() const noexcept { return current_; }

    /// Control-point bounds: never smaller than the true bounds.
    [[nodiscard]] Rect bounds() const noexcept { return pathBounds(verbs_, points_, Transform::identity()); }
    void transform(const Transform& t) noexcept;
    [[nodiscard]] Path transformed(const Transform& t) const;
    void flatten(const Transform& t, float tolerance, FlatPath& out) const {
        flattenPath(verbs_, points_, t, tolerance, out);
    }
    [[nodiscard]] std::uint64_t hash() const noexcept { return hashPath(verbs_, points_); }

private:
    std::vector<PathVerb> verbs_;
    std::vector<Point> points_;
    Point start_{};
    Point current_{};
    bool contourOpen_ = false;
};

} // namespace keel::ui
