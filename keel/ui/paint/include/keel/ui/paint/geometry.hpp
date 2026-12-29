#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

// Two-dimensional geometry for the Surface ring (docs/UI_DESIGN.md §1). Coordinates are floats
// in whatever space the caller works in: device-independent pixels in element trees, device
// pixels inside the renderer. Threads: any; value types without state.

namespace keel::ui {

struct Point {
    float x = 0.0f;
    float y = 0.0f;

    constexpr Point() noexcept = default;
    constexpr Point(float px, float py) noexcept : x(px), y(py) {}

    friend constexpr Point operator+(Point a, Point b) noexcept { return {a.x + b.x, a.y + b.y}; }
    friend constexpr Point operator-(Point a, Point b) noexcept { return {a.x - b.x, a.y - b.y}; }
    friend constexpr Point operator*(Point a, float s) noexcept { return {a.x * s, a.y * s}; }
    friend constexpr Point operator*(float s, Point a) noexcept { return {a.x * s, a.y * s}; }
    friend constexpr Point operator-(Point a) noexcept { return {-a.x, -a.y}; }
    friend constexpr bool operator==(const Point&, const Point&) noexcept = default;
    constexpr Point& operator+=(Point b) noexcept {
        x += b.x;
        y += b.y;
        return *this;
    }
    constexpr Point& operator-=(Point b) noexcept {
        x -= b.x;
        y -= b.y;
        return *this;
    }

    [[nodiscard]] float length() const noexcept { return std::sqrt(x * x + y * y); }
    [[nodiscard]] constexpr float lengthSquared() const noexcept { return x * x + y * y; }
    /// The unit vector in this direction, or (0, 0) for a zero vector.
    [[nodiscard]] Point normalized() const noexcept {
        const float len = length();
        return len > 0.0f ? Point{x / len, y / len} : Point{};
    }
    /// The vector rotated a quarter turn counter-clockwise in a y-up frame (left normal).
    [[nodiscard]] constexpr Point perpendicular() const noexcept { return {-y, x}; }
    [[nodiscard]] static constexpr float dot(Point a, Point b) noexcept { return a.x * b.x + a.y * b.y; }
    [[nodiscard]] static constexpr float cross(Point a, Point b) noexcept { return a.x * b.y - a.y * b.x; }
    [[nodiscard]] static constexpr Point lerp(Point a, Point b, float t) noexcept {
        return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
    }
};

struct Size {
    float width = 0.0f;
    float height = 0.0f;

    constexpr Size() noexcept = default;
    constexpr Size(float w, float h) noexcept : width(w), height(h) {}
    friend constexpr bool operator==(const Size&, const Size&) noexcept = default;
    [[nodiscard]] constexpr bool isEmpty() const noexcept { return width <= 0.0f || height <= 0.0f; }
};

struct Rect {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;

    constexpr Rect() noexcept = default;
    constexpr Rect(float px, float py, float w, float h) noexcept : x(px), y(py), width(w), height(h) {}
    constexpr Rect(Point origin, Size size) noexcept : x(origin.x), y(origin.y), width(size.width), height(size.height) {}
    [[nodiscard]] static constexpr Rect fromLTRB(float left, float top, float right, float bottom) noexcept {
        return {left, top, right - left, bottom - top};
    }
    [[nodiscard]] static constexpr Rect fromCenter(Point center, Size size) noexcept {
        return {center.x - size.width * 0.5f, center.y - size.height * 0.5f, size.width, size.height};
    }
    friend constexpr bool operator==(const Rect&, const Rect&) noexcept = default;

    [[nodiscard]] constexpr float left() const noexcept { return x; }
    [[nodiscard]] constexpr float top() const noexcept { return y; }
    [[nodiscard]] constexpr float right() const noexcept { return x + width; }
    [[nodiscard]] constexpr float bottom() const noexcept { return y + height; }
    [[nodiscard]] constexpr Point origin() const noexcept { return {x, y}; }
    [[nodiscard]] constexpr Size size() const noexcept { return {width, height}; }
    [[nodiscard]] constexpr Point center() const noexcept { return {x + width * 0.5f, y + height * 0.5f}; }
    [[nodiscard]] constexpr bool isEmpty() const noexcept { return width <= 0.0f || height <= 0.0f; }

    [[nodiscard]] constexpr bool contains(Point p) const noexcept {
        return p.x >= x && p.y >= y && p.x < right() && p.y < bottom();
    }
    [[nodiscard]] constexpr bool contains(const Rect& r) const noexcept {
        return r.x >= x && r.y >= y && r.right() <= right() && r.bottom() <= bottom();
    }
    [[nodiscard]] constexpr bool intersects(const Rect& r) const noexcept {
        return !isEmpty() && !r.isEmpty() && r.x < right() && r.right() > x && r.y < bottom() && r.bottom() > y;
    }
    /// The overlap, or an empty rectangle at the origin when there is none.
    [[nodiscard]] constexpr Rect intersection(const Rect& r) const noexcept {
        const float l = std::max(x, r.x);
        const float t = std::max(y, r.y);
        const float rr = std::min(right(), r.right());
        const float b = std::min(bottom(), r.bottom());
        if (rr <= l || b <= t) {
            return {};
        }
        return fromLTRB(l, t, rr, b);
    }
    /// The smallest rectangle containing both; an empty operand contributes nothing.
    [[nodiscard]] constexpr Rect unionWith(const Rect& r) const noexcept {
        if (isEmpty()) {
            return r;
        }
        if (r.isEmpty()) {
            return *this;
        }
        return fromLTRB(std::min(x, r.x), std::min(y, r.y), std::max(right(), r.right()), std::max(bottom(), r.bottom()));
    }
    [[nodiscard]] constexpr Rect inset(float dx, float dy) const noexcept {
        return {x + dx, y + dy, width - 2.0f * dx, height - 2.0f * dy};
    }
    [[nodiscard]] constexpr Rect outset(float dx, float dy) const noexcept { return inset(-dx, -dy); }
    [[nodiscard]] constexpr Rect translated(float dx, float dy) const noexcept { return {x + dx, y + dy, width, height}; }
    [[nodiscard]] constexpr Rect translated(Point d) const noexcept { return translated(d.x, d.y); }
    [[nodiscard]] constexpr Rect scaled(float s) const noexcept { return {x * s, y * s, width * s, height * s}; }
    /// The largest rectangle covering all of `this`; unbounded enough to act as "no clip".
    [[nodiscard]] static constexpr Rect infinite() noexcept { return {-1.0e7f, -1.0e7f, 2.0e7f, 2.0e7f}; }
};

/// Integer pixel rectangle: x, y, width, height with right() = x + width exclusive.
struct IntRect {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;

    constexpr IntRect() noexcept = default;
    constexpr IntRect(std::int32_t px, std::int32_t py, std::int32_t w, std::int32_t h) noexcept
        : x(px), y(py), width(w), height(h) {}
    friend constexpr bool operator==(const IntRect&, const IntRect&) noexcept = default;

    [[nodiscard]] constexpr std::int32_t right() const noexcept { return x + width; }
    [[nodiscard]] constexpr std::int32_t bottom() const noexcept { return y + height; }
    [[nodiscard]] constexpr bool isEmpty() const noexcept { return width <= 0 || height <= 0; }
    [[nodiscard]] constexpr bool contains(std::int32_t px, std::int32_t py) const noexcept {
        return px >= x && py >= y && px < right() && py < bottom();
    }
    [[nodiscard]] constexpr IntRect intersection(const IntRect& r) const noexcept {
        const std::int32_t l = std::max(x, r.x);
        const std::int32_t t = std::max(y, r.y);
        const std::int32_t rr = std::min(right(), r.right());
        const std::int32_t b = std::min(bottom(), r.bottom());
        if (rr <= l || b <= t) {
            return {};
        }
        return {l, t, rr - l, b - t};
    }
    [[nodiscard]] constexpr IntRect unionWith(const IntRect& r) const noexcept {
        if (isEmpty()) {
            return r;
        }
        if (r.isEmpty()) {
            return *this;
        }
        const std::int32_t l = std::min(x, r.x);
        const std::int32_t t = std::min(y, r.y);
        return {l, t, std::max(right(), r.right()) - l, std::max(bottom(), r.bottom()) - t};
    }
    [[nodiscard]] constexpr IntRect translated(std::int32_t dx, std::int32_t dy) const noexcept {
        return {x + dx, y + dy, width, height};
    }
    [[nodiscard]] constexpr IntRect outsetBy(std::int32_t d) const noexcept {
        return {x - d, y - d, width + 2 * d, height + 2 * d};
    }
    [[nodiscard]] constexpr Rect toRect() const noexcept {
        return {static_cast<float>(x), static_cast<float>(y), static_cast<float>(width), static_cast<float>(height)};
    }
    /// The smallest pixel rectangle enclosing `r` (floor of the origin, ceiling of the far edge).
    [[nodiscard]] static IntRect enclosing(const Rect& r) noexcept {
        if (r.isEmpty()) {
            return {};
        }
        const float l = std::floor(r.x);
        const float t = std::floor(r.y);
        const float rr = std::ceil(r.right());
        const float b = std::ceil(r.bottom());
        return {static_cast<std::int32_t>(l), static_cast<std::int32_t>(t), static_cast<std::int32_t>(rr - l),
                static_cast<std::int32_t>(b - t)};
    }
};

/// Corner radii of a rounded rectangle, clockwise from the top-left corner.
struct Corners {
    float topLeft = 0.0f;
    float topRight = 0.0f;
    float bottomRight = 0.0f;
    float bottomLeft = 0.0f;

    constexpr Corners() noexcept = default;
    constexpr Corners(float tl, float tr, float br, float bl) noexcept
        : topLeft(tl), topRight(tr), bottomRight(br), bottomLeft(bl) {}
    [[nodiscard]] static constexpr Corners uniform(float radius) noexcept { return {radius, radius, radius, radius}; }
    friend constexpr bool operator==(const Corners&, const Corners&) noexcept = default;

    [[nodiscard]] constexpr bool isZero() const noexcept {
        return topLeft <= 0.0f && topRight <= 0.0f && bottomRight <= 0.0f && bottomLeft <= 0.0f;
    }
    [[nodiscard]] constexpr float maximum() const noexcept {
        return std::max(std::max(topLeft, topRight), std::max(bottomRight, bottomLeft));
    }
    /// Radii scaled down uniformly so that adjacent corners fit along every edge of `size`.
    [[nodiscard]] constexpr Corners limitedTo(Size size) const noexcept {
        Corners c{std::max(topLeft, 0.0f), std::max(topRight, 0.0f), std::max(bottomRight, 0.0f), std::max(bottomLeft, 0.0f)};
        float factor = 1.0f;
        const auto limit = [&factor](float sum, float extent) {
            if (sum > extent && sum > 0.0f) {
                factor = std::min(factor, extent / sum);
            }
        };
        limit(c.topLeft + c.topRight, size.width);
        limit(c.bottomLeft + c.bottomRight, size.width);
        limit(c.topLeft + c.bottomLeft, size.height);
        limit(c.topRight + c.bottomRight, size.height);
        if (factor < 1.0f) {
            c.topLeft *= factor;
            c.topRight *= factor;
            c.bottomRight *= factor;
            c.bottomLeft *= factor;
        }
        return c;
    }
};

struct RoundedRect {
    Rect rect;
    Corners radii;

    constexpr RoundedRect() noexcept = default;
    constexpr RoundedRect(const Rect& r, Corners c) noexcept : rect(r), radii(c) {}
    constexpr RoundedRect(const Rect& r, float radius) noexcept : rect(r), radii(Corners::uniform(radius)) {}
    friend constexpr bool operator==(const RoundedRect&, const RoundedRect&) noexcept = default;
};

/// Affine transform: maps (x, y) to (a x + c y + tx, b x + d y + ty).
struct Transform {
    float a = 1.0f;
    float b = 0.0f;
    float c = 0.0f;
    float d = 1.0f;
    float tx = 0.0f;
    float ty = 0.0f;

    constexpr Transform() noexcept = default;
    constexpr Transform(float pa, float pb, float pc, float pd, float ptx, float pty) noexcept
        : a(pa), b(pb), c(pc), d(pd), tx(ptx), ty(pty) {}
    friend constexpr bool operator==(const Transform&, const Transform&) noexcept = default;

    [[nodiscard]] static constexpr Transform identity() noexcept { return {}; }
    [[nodiscard]] static constexpr Transform translation(float dx, float dy) noexcept { return {1.0f, 0.0f, 0.0f, 1.0f, dx, dy}; }
    [[nodiscard]] static constexpr Transform scaling(float sx, float sy) noexcept { return {sx, 0.0f, 0.0f, sy, 0.0f, 0.0f}; }
    [[nodiscard]] static constexpr Transform scaling(float s) noexcept { return scaling(s, s); }
    [[nodiscard]] static Transform rotation(float radians) noexcept {
        const float cs = std::cos(radians);
        const float sn = std::sin(radians);
        return {cs, sn, -sn, cs, 0.0f, 0.0f};
    }
    [[nodiscard]] static Transform rotationAbout(float radians, Point pivot) noexcept {
        return translation(-pivot.x, -pivot.y).then(rotation(radians)).then(translation(pivot.x, pivot.y));
    }

    /// The transform that applies this one first and `next` second.
    [[nodiscard]] constexpr Transform then(const Transform& next) const noexcept {
        return {next.a * a + next.c * b,   next.b * a + next.d * b,   next.a * c + next.c * d,
                next.b * c + next.d * d,   next.a * tx + next.c * ty + next.tx, next.b * tx + next.d * ty + next.ty};
    }
    [[nodiscard]] constexpr Point apply(Point p) const noexcept { return {a * p.x + c * p.y + tx, b * p.x + d * p.y + ty}; }
    [[nodiscard]] constexpr Point applyVector(Point v) const noexcept { return {a * v.x + c * v.y, b * v.x + d * v.y}; }
    /// The axis-aligned bounds of the transformed rectangle.
    [[nodiscard]] constexpr Rect mapBounds(const Rect& r) const noexcept {
        const Point p0 = apply({r.x, r.y});
        const Point p1 = apply({r.right(), r.y});
        const Point p2 = apply({r.x, r.bottom()});
        const Point p3 = apply({r.right(), r.bottom()});
        const float l = std::min(std::min(p0.x, p1.x), std::min(p2.x, p3.x));
        const float t = std::min(std::min(p0.y, p1.y), std::min(p2.y, p3.y));
        const float rr = std::max(std::max(p0.x, p1.x), std::max(p2.x, p3.x));
        const float bt = std::max(std::max(p0.y, p1.y), std::max(p2.y, p3.y));
        return Rect::fromLTRB(l, t, rr, bt);
    }

    [[nodiscard]] constexpr bool isIdentity() const noexcept {
        return a == 1.0f && b == 0.0f && c == 0.0f && d == 1.0f && tx == 0.0f && ty == 0.0f;
    }
    [[nodiscard]] constexpr bool isTranslation() const noexcept { return a == 1.0f && b == 0.0f && c == 0.0f && d == 1.0f; }
    /// No rotation or skew: rectangles map to rectangles.
    [[nodiscard]] constexpr bool isAxisAligned() const noexcept { return b == 0.0f && c == 0.0f; }
    /// An upper bound of the stretch applied to any direction (the Frobenius norm of the linear part).
    [[nodiscard]] float maxScale() const noexcept { return std::sqrt(a * a + b * b + c * c + d * d); }
    /// The geometric mean of the stretch (exact for rotations and uniform scales).
    [[nodiscard]] float uniformScale() const noexcept { return std::sqrt(std::abs(a * d - b * c)); }
    [[nodiscard]] constexpr float determinant() const noexcept { return a * d - b * c; }
    [[nodiscard]] constexpr std::optional<Transform> inverted() const noexcept {
        const float det = determinant();
        if (det > -1.0e-12f && det < 1.0e-12f) {
            return std::nullopt;
        }
        const float inv = 1.0f / det;
        return Transform{d * inv, -b * inv, -c * inv, a * inv, (c * ty - d * tx) * inv, (b * tx - a * ty) * inv};
    }
};

} // namespace keel::ui
