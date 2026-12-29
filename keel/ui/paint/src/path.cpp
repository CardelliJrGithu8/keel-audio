#include <keel/ui/paint/path.hpp>

#include <keel/base/assert.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <numbers>

namespace keel::ui {

namespace {

constexpr float kKappa = 0.5522847498f; ///< cubic control distance for a quarter circle

std::uint32_t segmentsForDeviation(float secondDifference, float tolerance) noexcept {
    // A curve with second difference `dd` sampled uniformly n times deviates at most
    // dd / (4 n^2) (quadratic) from its chords; the caller scales dd for cubics.
    const float tol = std::max(tolerance, 1.0e-4f);
    const float n = std::ceil(std::sqrt(secondDifference / (4.0f * tol)));
    if (!(n >= 1.0f)) {
        return 1;
    }
    return static_cast<std::uint32_t>(std::min(n, 1024.0f));
}

} // namespace

// ---- FlatPath --------------------------------------------------------------------------------

// A point that is not finite is no part of a picture. It is left out of the box here as the
// rasteriser leaves it out of the outline (Rasterizer::accumulate), so the two agree. Until
// 2026-11-12 the fold kept the running value when the new one was NaN, so a NaN anywhere but first
// left a finite box, the outline went on to the rasteriser with the NaN in it, and the rasteriser
// wrote far outside its buffers.
Rect FlatPath::bounds() const noexcept {
    bool any = false;
    float l = 0.0f;
    float t = 0.0f;
    float r = 0.0f;
    float b = 0.0f;
    for (const Point& p : points) {
        if (!(std::isfinite(p.x) && std::isfinite(p.y))) {
            continue;
        }
        if (!any) {
            l = r = p.x;
            t = b = p.y;
            any = true;
            continue;
        }
        l = std::min(l, p.x);
        t = std::min(t, p.y);
        r = std::max(r, p.x);
        b = std::max(b, p.y);
    }
    return any ? Rect::fromLTRB(l, t, r, b) : Rect{};
}

void FlatPath::moveTo(Point p) {
    contours.push_back(FlatContour{static_cast<std::uint32_t>(points.size()), 1, false});
    points.push_back(p);
}

void FlatPath::lineTo(Point p) {
    if (contours.empty()) {
        moveTo(p);
        return;
    }
    points.push_back(p);
    ++contours.back().count;
}

void FlatPath::close() noexcept {
    if (!contours.empty()) {
        contours.back().closed = true;
    }
}

void FlatPath::addPolygon(std::span<const Point> pts, bool closed) {
    if (pts.empty()) {
        return;
    }
    contours.push_back(FlatContour{static_cast<std::uint32_t>(points.size()), static_cast<std::uint32_t>(pts.size()), closed});
    points.insert(points.end(), pts.begin(), pts.end());
}

// ---- free functions on verb/point storage ----------------------------------------------------

void flattenPath(std::span<const PathVerb> verbs, std::span<const Point> points, const Transform& transform,
                 float tolerance, FlatPath& out) {
    std::size_t pi = 0;
    Point current{};
    Point start{};
    bool open = false;
    for (const PathVerb verb : verbs) {
        switch (verb) {
        case PathVerb::Move: {
            KEEL_ASSERT(pi < points.size());
            current = transform.apply(points[pi++]);
            start = current;
            out.moveTo(current);
            open = true;
            break;
        }
        case PathVerb::Line: {
            KEEL_ASSERT(pi < points.size());
            const Point p = transform.apply(points[pi++]);
            if (!open) {
                out.moveTo(current);
                open = true;
            }
            out.lineTo(p);
            current = p;
            break;
        }
        case PathVerb::Quad: {
            KEEL_ASSERT(pi + 1 < points.size());
            const Point p0 = current;
            const Point p1 = transform.apply(points[pi++]);
            const Point p2 = transform.apply(points[pi++]);
            if (!open) {
                out.moveTo(current);
                open = true;
            }
            const float dd = (p0 - p1 * 2.0f + p2).length();
            const std::uint32_t n = segmentsForDeviation(dd, tolerance);
            for (std::uint32_t i = 1; i < n; ++i) {
                const float t = static_cast<float>(i) / static_cast<float>(n);
                const float u = 1.0f - t;
                out.lineTo(p0 * (u * u) + p1 * (2.0f * u * t) + p2 * (t * t));
            }
            out.lineTo(p2);
            current = p2;
            break;
        }
        case PathVerb::Cubic: {
            KEEL_ASSERT(pi + 2 < points.size());
            const Point p0 = current;
            const Point p1 = transform.apply(points[pi++]);
            const Point p2 = transform.apply(points[pi++]);
            const Point p3 = transform.apply(points[pi++]);
            if (!open) {
                out.moveTo(current);
                open = true;
            }
            // The cubic's second derivative is bounded by 6 max(|p0 - 2p1 + p2|, |p1 - 2p2 + p3|);
            // scaled by 3 it plays the quadratic's role in the deviation bound.
            const float dd = 3.0f * std::max((p0 - p1 * 2.0f + p2).length(), (p1 - p2 * 2.0f + p3).length());
            const std::uint32_t n = segmentsForDeviation(dd, tolerance);
            for (std::uint32_t i = 1; i < n; ++i) {
                const float t = static_cast<float>(i) / static_cast<float>(n);
                const float u = 1.0f - t;
                out.lineTo(p0 * (u * u * u) + p1 * (3.0f * u * u * t) + p2 * (3.0f * u * t * t) + p3 * (t * t * t));
            }
            out.lineTo(p3);
            current = p3;
            break;
        }
        case PathVerb::Close: {
            if (open) {
                out.close();
                open = false;
            }
            current = start;
            break;
        }
        }
    }
}

Rect pathBounds(std::span<const PathVerb> verbs, std::span<const Point> points, const Transform& transform) noexcept {
    static_cast<void>(verbs);
    // Points that are not finite are left out, as FlatPath::bounds leaves them out.
    bool any = false;
    float l = 0.0f;
    float t = 0.0f;
    float r = 0.0f;
    float b = 0.0f;
    for (const Point& point : points) {
        const Point p = transform.apply(point);
        if (!(std::isfinite(p.x) && std::isfinite(p.y))) {
            continue;
        }
        if (!any) {
            l = r = p.x;
            t = b = p.y;
            any = true;
            continue;
        }
        l = std::min(l, p.x);
        t = std::min(t, p.y);
        r = std::max(r, p.x);
        b = std::max(b, p.y);
    }
    return any ? Rect::fromLTRB(l, t, r, b) : Rect{};
}

std::uint64_t hashPath(std::span<const PathVerb> verbs, std::span<const Point> points) noexcept {
    std::uint64_t h = 0xcbf29ce484222325ull;
    const auto mix = [&h](std::uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            h ^= (v >> (8 * i)) & 0xffu;
            h *= 0x100000001b3ull;
        }
    };
    mix(static_cast<std::uint32_t>(verbs.size()));
    for (const PathVerb v : verbs) {
        h ^= static_cast<std::uint64_t>(v);
        h *= 0x100000001b3ull;
    }
    for (const Point& p : points) {
        mix(std::bit_cast<std::uint32_t>(p.x));
        mix(std::bit_cast<std::uint32_t>(p.y));
    }
    return h;
}

// ---- Path ------------------------------------------------------------------------------------

Path& Path::moveTo(Point p) {
    verbs_.push_back(PathVerb::Move);
    points_.push_back(p);
    start_ = p;
    current_ = p;
    contourOpen_ = true;
    return *this;
}

Path& Path::lineTo(Point p) {
    if (!contourOpen_) {
        moveTo(current_);
    }
    verbs_.push_back(PathVerb::Line);
    points_.push_back(p);
    current_ = p;
    return *this;
}

Path& Path::quadTo(Point control, Point end) {
    if (!contourOpen_) {
        moveTo(current_);
    }
    verbs_.push_back(PathVerb::Quad);
    points_.push_back(control);
    points_.push_back(end);
    current_ = end;
    return *this;
}

Path& Path::cubicTo(Point control1, Point control2, Point end) {
    if (!contourOpen_) {
        moveTo(current_);
    }
    verbs_.push_back(PathVerb::Cubic);
    points_.push_back(control1);
    points_.push_back(control2);
    points_.push_back(end);
    current_ = end;
    return *this;
}

Path& Path::close() {
    if (contourOpen_) {
        verbs_.push_back(PathVerb::Close);
        contourOpen_ = false;
        current_ = start_;
    }
    return *this;
}

Path& Path::addRect(const Rect& rect) {
    moveTo({rect.x, rect.y});
    lineTo({rect.right(), rect.y});
    lineTo({rect.right(), rect.bottom()});
    lineTo({rect.x, rect.bottom()});
    return close();
}

Path& Path::addRoundedRect(const RoundedRect& rounded) {
    const Rect& r = rounded.rect;
    const Corners c = rounded.radii.limitedTo(r.size());
    if (c.isZero()) {
        return addRect(r);
    }
    const float l = r.x;
    const float t = r.y;
    const float rr = r.right();
    const float b = r.bottom();
    moveTo({l + c.topLeft, t});
    lineTo({rr - c.topRight, t});
    if (c.topRight > 0.0f) {
        cubicTo({rr - c.topRight * (1.0f - kKappa), t}, {rr, t + c.topRight * (1.0f - kKappa)}, {rr, t + c.topRight});
    }
    lineTo({rr, b - c.bottomRight});
    if (c.bottomRight > 0.0f) {
        cubicTo({rr, b - c.bottomRight * (1.0f - kKappa)}, {rr - c.bottomRight * (1.0f - kKappa), b},
                {rr - c.bottomRight, b});
    }
    lineTo({l + c.bottomLeft, b});
    if (c.bottomLeft > 0.0f) {
        cubicTo({l + c.bottomLeft * (1.0f - kKappa), b}, {l, b - c.bottomLeft * (1.0f - kKappa)}, {l, b - c.bottomLeft});
    }
    lineTo({l, t + c.topLeft});
    if (c.topLeft > 0.0f) {
        cubicTo({l, t + c.topLeft * (1.0f - kKappa)}, {l + c.topLeft * (1.0f - kKappa), t}, {l + c.topLeft, t});
    }
    return close();
}

Path& Path::addEllipse(const Rect& bounds) {
    const Point cen = bounds.center();
    const float rx = bounds.width * 0.5f;
    const float ry = bounds.height * 0.5f;
    const float kx = rx * kKappa;
    const float ky = ry * kKappa;
    moveTo({cen.x + rx, cen.y});
    cubicTo({cen.x + rx, cen.y + ky}, {cen.x + kx, cen.y + ry}, {cen.x, cen.y + ry});
    cubicTo({cen.x - kx, cen.y + ry}, {cen.x - rx, cen.y + ky}, {cen.x - rx, cen.y});
    cubicTo({cen.x - rx, cen.y - ky}, {cen.x - kx, cen.y - ry}, {cen.x, cen.y - ry});
    cubicTo({cen.x + kx, cen.y - ry}, {cen.x + rx, cen.y - ky}, {cen.x + rx, cen.y});
    return close();
}

Path& Path::addCircle(Point center, float radius) {
    return addEllipse(Rect::fromCenter(center, {radius * 2.0f, radius * 2.0f}));
}

Path& Path::addArc(Point center, float radius, float startRadians, float sweepRadians) {
    constexpr float kMaxSweep = std::numbers::pi_v<float> * 0.5f;
    const float total = std::clamp(sweepRadians, -2.0f * std::numbers::pi_v<float>, 2.0f * std::numbers::pi_v<float>);
    const std::uint32_t pieces = std::max(1u, static_cast<std::uint32_t>(std::ceil(std::abs(total) / kMaxSweep - 1.0e-4f)));
    const float step = total / static_cast<float>(pieces);
    float angle = startRadians;
    moveTo({center.x + radius * std::cos(angle), center.y + radius * std::sin(angle)});
    const float k = 4.0f / 3.0f * std::tan(step * 0.25f);
    for (std::uint32_t i = 0; i < pieces; ++i) {
        const float a0 = angle;
        const float a1 = angle + step;
        const Point p0{std::cos(a0), std::sin(a0)};
        const Point p3{std::cos(a1), std::sin(a1)};
        const Point c1 = p0 + Point{-p0.y, p0.x} * k;
        const Point c2 = p3 - Point{-p3.y, p3.x} * k;
        cubicTo(center + c1 * radius, center + c2 * radius, center + p3 * radius);
        angle = a1;
    }
    return *this;
}

Path& Path::addPolyline(std::span<const Point> pts, bool closed) {
    if (pts.empty()) {
        return *this;
    }
    moveTo(pts[0]);
    for (std::size_t i = 1; i < pts.size(); ++i) {
        lineTo(pts[i]);
    }
    if (closed) {
        close();
    }
    return *this;
}

Path& Path::addLine(Point from, Point to) {
    moveTo(from);
    return lineTo(to);
}

void Path::clear() noexcept {
    verbs_.clear();
    points_.clear();
    start_ = {};
    current_ = {};
    contourOpen_ = false;
}

void Path::reserve(std::size_t verbCount, std::size_t pointCount) {
    verbs_.reserve(verbCount);
    points_.reserve(pointCount);
}

void Path::transform(const Transform& t) noexcept {
    for (Point& p : points_) {
        p = t.apply(p);
    }
    start_ = t.apply(start_);
    current_ = t.apply(current_);
}

Path Path::transformed(const Transform& t) const {
    Path copy = *this;
    copy.transform(t);
    return copy;
}

} // namespace keel::ui
