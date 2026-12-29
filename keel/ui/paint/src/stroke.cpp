#include <keel/ui/paint/stroke.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace keel::ui {

namespace {

float signedArea(std::span<const Point> pts) noexcept {
    float area = 0.0f;
    for (std::size_t i = 0, n = pts.size(); i < n; ++i) {
        const Point a = pts[i];
        const Point b = pts[(i + 1) % n];
        area += a.x * b.y - b.x * a.y;
    }
    return 0.5f * area;
}

class Emitter {
public:
    Emitter(FlatPath& out, float tolerance) noexcept : out_(out), tolerance_(tolerance) {}

    void polygon(std::span<const Point> pts) {
        if (pts.size() < 3) {
            return;
        }
        const std::uint32_t begin = static_cast<std::uint32_t>(out_.points.size());
        if (signedArea(pts) >= 0.0f) {
            out_.points.insert(out_.points.end(), pts.begin(), pts.end());
        } else {
            out_.points.insert(out_.points.end(), pts.rbegin(), pts.rend());
        }
        out_.contours.push_back(FlatContour{begin, static_cast<std::uint32_t>(pts.size()), true});
    }

    void disc(Point center, float radius) {
        if (radius <= 0.0f) {
            return;
        }
        // Chord deviation r (1 - cos(pi / n)) <= tolerance.
        const float ratio = std::clamp(1.0f - tolerance_ / radius, -1.0f, 1.0f);
        const float n = std::ceil(std::numbers::pi_v<float> / std::acos(ratio));
        const std::uint32_t count = static_cast<std::uint32_t>(std::clamp(n, 8.0f, 256.0f));
        const std::uint32_t begin = static_cast<std::uint32_t>(out_.points.size());
        for (std::uint32_t i = 0; i < count; ++i) {
            const float a = 2.0f * std::numbers::pi_v<float> * static_cast<float>(i) / static_cast<float>(count);
            out_.points.push_back({center.x + radius * std::cos(a), center.y + radius * std::sin(a)});
        }
        out_.contours.push_back(FlatContour{begin, count, true});
    }

private:
    FlatPath& out_;
    float tolerance_;
};

void strokeContour(std::span<const Point> raw, bool closed, const StrokeStyle& style, Emitter& emit,
                   std::vector<Point>& scratch) {
    const float hw = style.width * 0.5f;
    if (hw <= 0.0f || raw.empty()) {
        return;
    }
    // Drop consecutive duplicates; they carry no direction.
    scratch.clear();
    for (const Point& p : raw) {
        if (scratch.empty() || (p - scratch.back()).lengthSquared() > 1.0e-12f) {
            scratch.push_back(p);
        }
    }
    if (closed && scratch.size() > 1 && (scratch.front() - scratch.back()).lengthSquared() <= 1.0e-12f) {
        scratch.pop_back();
    }
    const std::span<const Point> pts = scratch;
    if (pts.size() == 1) {
        // A dot: only round and square caps give it a body.
        if (style.cap == LineCap::Round) {
            emit.disc(pts[0], hw);
        } else if (style.cap == LineCap::Square) {
            const Point p = pts[0];
            const Point quad[4] = {{p.x - hw, p.y - hw}, {p.x + hw, p.y - hw}, {p.x + hw, p.y + hw}, {p.x - hw, p.y + hw}};
            emit.polygon(quad);
        }
        return;
    }
    const std::size_t n = pts.size();
    const std::size_t segments = closed ? n : n - 1;
    const bool square = style.cap == LineCap::Square && !closed;

    // Segment bodies.
    for (std::size_t i = 0; i < segments; ++i) {
        Point p0 = pts[i];
        Point p1 = pts[(i + 1) % n];
        const Point u = (p1 - p0).normalized();
        if (square) {
            if (i == 0) {
                p0 -= u * hw;
            }
            if (i + 1 == segments) {
                p1 += u * hw;
            }
        }
        const Point nrm = u.perpendicular() * hw;
        const Point quad[4] = {p0 + nrm, p1 + nrm, p1 - nrm, p0 - nrm};
        emit.polygon(quad);
    }

    // Joins.
    const std::size_t firstJoin = closed ? 0 : 1;
    const std::size_t lastJoin = closed ? n : n - 1; // exclusive
    for (std::size_t i = firstJoin; i < lastJoin; ++i) {
        const Point prev = pts[(i + n - 1) % n];
        const Point p = pts[i];
        const Point next = pts[(i + 1) % n];
        const Point u0 = (p - prev).normalized();
        const Point u1 = (next - p).normalized();
        const float cross = Point::cross(u0, u1);
        const float dot = Point::dot(u0, u1);
        if (std::abs(cross) < 1.0e-6f && dot > 0.0f) {
            continue; // collinear: the bodies already meet
        }
        if (style.join == LineJoin::Round) {
            emit.disc(p, hw);
            continue;
        }
        // Outer side: where the offset lines diverge (opposite the turn direction).
        const float s = cross > 0.0f ? -1.0f : 1.0f;
        const Point o0 = p + u0.perpendicular() * (hw * s);
        const Point o1 = p + u1.perpendicular() * (hw * s);
        if (style.join == LineJoin::Miter && dot > -0.9999f) {
            // Miter length over width is 1 / sin(phi / 2) with phi the interior angle; with
            // dot = cos(turn) and phi = pi - turn this is 1 / sqrt((1 + dot) / 2).
            const float ratio = 1.0f / std::sqrt(std::max((1.0f + dot) * 0.5f, 1.0e-6f));
            if (ratio <= style.miterLimit) {
                const Point bisector = (u0.perpendicular() + u1.perpendicular()).normalized() * (hw * ratio * s);
                const Point wedge[4] = {p, o0, p + bisector, o1};
                emit.polygon(wedge);
                continue;
            }
        }
        const Point bevel[3] = {p, o0, o1};
        emit.polygon(bevel);
    }

    // Caps.
    if (!closed && style.cap == LineCap::Round) {
        emit.disc(pts.front(), hw);
        emit.disc(pts.back(), hw);
    }
}

} // namespace

void Stroker::stroke(const FlatPath& flat, const StrokeStyle& style, float tolerance, FlatPath& out) {
    Emitter emit(out, std::max(tolerance, 1.0e-3f));
    for (const FlatContour& contour : flat.contours) {
        const std::span<const Point> pts(flat.points.data() + contour.begin, contour.count);
        strokeContour(pts, contour.closed, style, emit, scratch_);
    }
}

void Stroker::stroke(std::span<const PathVerb> verbs, std::span<const Point> points, const StrokeStyle& style,
                     const Transform& transform, float tolerance, FlatPath& out) {
    flat_.clear();
    flattenPath(verbs, points, transform, tolerance, flat_);
    stroke(flat_, style, tolerance, out);
}

void strokeFlatPath(const FlatPath& flat, const StrokeStyle& style, float tolerance, FlatPath& out) {
    Stroker stroker;
    stroker.stroke(flat, style, tolerance, out);
}

void strokePath(const Path& path, const StrokeStyle& style, const Transform& transform, float tolerance, FlatPath& out) {
    Stroker stroker;
    stroker.stroke(path, style, transform, tolerance, out);
}

} // namespace keel::ui
