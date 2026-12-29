// Geometry values: rectangles, corners, transforms and their inverses.

#include <keel/testing/test.hpp>
#include <keel/ui/paint/color.hpp>
#include <keel/ui/paint/geometry.hpp>

#include <cmath>
#include <numbers>

using namespace keel;
using namespace keel::ui;

KEEL_TEST(ui_rect_set_operations) {
    const Rect a{0.0f, 0.0f, 10.0f, 10.0f};
    const Rect b{5.0f, 5.0f, 10.0f, 10.0f};
    KEEL_CHECK(a.intersects(b));
    KEEL_CHECK(a.intersection(b) == Rect(5.0f, 5.0f, 5.0f, 5.0f));
    KEEL_CHECK(a.unionWith(b) == Rect(0.0f, 0.0f, 15.0f, 15.0f));
    KEEL_CHECK(a.intersection(Rect{20.0f, 20.0f, 1.0f, 1.0f}).isEmpty());
    KEEL_CHECK(!a.intersects(Rect{10.0f, 0.0f, 5.0f, 5.0f})); // touching edges do not overlap
    KEEL_CHECK(a.contains(Point{9.99f, 0.0f}));
    KEEL_CHECK(!a.contains(Point{10.0f, 0.0f}));
    KEEL_CHECK(a.contains(Rect{1.0f, 1.0f, 9.0f, 9.0f}));
    KEEL_CHECK(a.inset(2.0f, 3.0f) == Rect(2.0f, 3.0f, 6.0f, 4.0f));
    KEEL_CHECK(Rect{}.unionWith(b) == b);
    KEEL_CHECK(Rect::fromLTRB(1.0f, 2.0f, 4.0f, 8.0f) == Rect(1.0f, 2.0f, 3.0f, 6.0f));
    KEEL_CHECK(IntRect::enclosing(Rect{0.5f, 1.5f, 2.0f, 2.0f}) == IntRect(0, 1, 3, 3));
    KEEL_CHECK(IntRect::enclosing(Rect{-0.5f, -0.5f, 1.0f, 1.0f}) == IntRect(-1, -1, 2, 2));
    KEEL_CHECK(IntRect(0, 0, 4, 4).intersection(IntRect(2, 2, 4, 4)) == IntRect(2, 2, 2, 2));
}

KEEL_TEST(ui_corners_limited_to_size) {
    const Corners c = Corners::uniform(20.0f).limitedTo({30.0f, 100.0f});
    KEEL_CHECK_NEAR(c.topLeft, 15.0f, 1e-6f);
    KEEL_CHECK_NEAR(c.bottomRight, 15.0f, 1e-6f);
    const Corners fits = Corners{5.0f, 5.0f, 5.0f, 5.0f}.limitedTo({30.0f, 30.0f});
    KEEL_CHECK(fits == Corners::uniform(5.0f));
    const Corners negative = Corners{-1.0f, 0.0f, 0.0f, 0.0f}.limitedTo({10.0f, 10.0f});
    KEEL_CHECK(negative.isZero());
}

KEEL_TEST(ui_transform_composition_and_inverse) {
    const Transform t = Transform::scaling(2.0f, 3.0f).then(Transform::translation(10.0f, 20.0f));
    const Point p = t.apply({1.0f, 1.0f});
    KEEL_CHECK_NEAR(p.x, 12.0f, 1e-6f);
    KEEL_CHECK_NEAR(p.y, 23.0f, 1e-6f);
    // The other order translates first.
    const Point q = Transform::translation(10.0f, 20.0f).then(Transform::scaling(2.0f, 3.0f)).apply({1.0f, 1.0f});
    KEEL_CHECK_NEAR(q.x, 22.0f, 1e-6f);
    KEEL_CHECK_NEAR(q.y, 63.0f, 1e-6f);

    const Transform r = Transform::rotationAbout(std::numbers::pi_v<float> * 0.5f, {5.0f, 5.0f});
    const Point rp = r.apply({6.0f, 5.0f});
    KEEL_CHECK_NEAR(rp.x, 5.0f, 1e-5f);
    KEEL_CHECK_NEAR(rp.y, 6.0f, 1e-5f);
    KEEL_CHECK(!r.isAxisAligned());
    KEEL_CHECK(t.isAxisAligned());

    const auto inv = t.inverted();
    KEEL_REQUIRE(inv.has_value());
    const Point back = inv->apply(p);
    KEEL_CHECK_NEAR(back.x, 1.0f, 1e-5f);
    KEEL_CHECK_NEAR(back.y, 1.0f, 1e-5f);
    KEEL_CHECK(t.then(*inv).isIdentity() || (std::abs(t.then(*inv).a - 1.0f) < 1e-6f));
    KEEL_CHECK(!Transform::scaling(0.0f, 1.0f).inverted().has_value());

    const Rect bounds = r.mapBounds(Rect{5.0f, 5.0f, 4.0f, 2.0f});
    KEEL_CHECK_NEAR(bounds.x, 3.0f, 1e-5f);
    KEEL_CHECK_NEAR(bounds.y, 5.0f, 1e-5f);
    KEEL_CHECK_NEAR(bounds.width, 2.0f, 1e-5f);
    KEEL_CHECK_NEAR(bounds.height, 4.0f, 1e-5f);
    KEEL_CHECK_NEAR(Transform::scaling(3.0f, 4.0f).maxScale(), 5.0f, 1e-6f);
}

KEEL_TEST(ui_color_conversions) {
    const Color c = Color::hex(0x336699CCu);
    KEEL_CHECK_NEAR(c.r, 0x33 / 255.0f, 1e-6f);
    KEEL_CHECK_NEAR(c.a, 0xCC / 255.0f, 1e-6f);
    KEEL_CHECK_EQ(c.toRgba8(), 0x336699CCu);
    KEEL_CHECK(Color::hexRgb(0xFF0000).isOpaque());
    KEEL_CHECK(Color::lerp(Color::black(), Color::white(), 0.5f) == Color::gray(0.5f));
    const Color pm = Color(1.0f, 0.5f, 0.0f, 0.5f).premultiplied();
    KEEL_CHECK_NEAR(pm.r, 0.5f, 1e-6f);
    KEEL_CHECK_NEAR(pm.g, 0.25f, 1e-6f);
    KEEL_CHECK(Color(2.0f, -1.0f, 0.5f, 1.0f).clamped() == Color(1.0f, 0.0f, 0.5f, 1.0f));
}
