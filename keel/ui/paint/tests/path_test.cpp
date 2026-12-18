// Paths: construction, bounds, flattening accuracy, hashing.

#include <keel/testing/test.hpp>
#include <keel/ui/paint/path.hpp>
#include <keel/ui/paint/stroke.hpp>

#include <cmath>
#include <numbers>

using namespace keel;
using namespace keel::ui;

KEEL_TEST(ui_path_verbs_and_bounds) {
    Path p;
    p.moveTo({1.0f, 2.0f}).lineTo({5.0f, 2.0f}).quadTo({5.0f, 6.0f}, {1.0f, 6.0f}).close();
    KEEL_CHECK_EQ(p.verbs().size(), std::size_t{4});
    KEEL_CHECK_EQ(p.points().size(), std::size_t{4});
    KEEL_CHECK(p.bounds() == Rect(1.0f, 2.0f, 4.0f, 4.0f));
    KEEL_CHECK(p.currentPoint() == Point(1.0f, 2.0f)); // close returns to the contour start

    Path r;
    r.addRect({10.0f, 10.0f, 5.0f, 3.0f});
    KEEL_CHECK_EQ(r.verbs().size(), std::size_t{5});
    KEEL_CHECK(r.bounds() == Rect(10.0f, 10.0f, 5.0f, 3.0f));

    // lineTo without a contour starts one at the current point.
    Path implicit;
    implicit.lineTo({3.0f, 3.0f});
    KEEL_CHECK(implicit.verbs()[0] == PathVerb::Move);
    KEEL_CHECK(implicit.points()[0] == Point(0.0f, 0.0f));

    const Path moved = r.transformed(Transform::translation(-10.0f, -10.0f));
    KEEL_CHECK(moved.bounds() == Rect(0.0f, 0.0f, 5.0f, 3.0f));
}

KEEL_TEST(ui_path_flatten_circle_within_tolerance) {
    Path p;
    p.addCircle({50.0f, 50.0f}, 40.0f);
    FlatPath flat;
    p.flatten(Transform::identity(), 0.05f, flat);
    KEEL_REQUIRE_EQ(flat.contours.size(), std::size_t{1});
    KEEL_CHECK(flat.contours[0].closed);
    KEEL_CHECK(flat.contours[0].count >= 32);
    float worst = 0.0f;
    // Vertices lie on the cubic approximation of the circle (radial error below 0.03 %), and
    // chord midpoints stay within the flattening tolerance.
    for (std::uint32_t i = 0; i < flat.contours[0].count; ++i) {
        const Point a = flat.points[i];
        const Point b = flat.points[(i + 1) % flat.contours[0].count];
        const Point mid = Point::lerp(a, b, 0.5f);
        worst = std::max(worst, std::abs((mid - Point{50.0f, 50.0f}).length() - 40.0f));
        KEEL_CHECK(std::abs((a - Point{50.0f, 50.0f}).length() - 40.0f) < 40.0f * 0.0003f + 1e-3f);
    }
    KEEL_CHECK(worst < 0.05f + 40.0f * 0.0003f);

    // Scaling the transform scales the segment count, since tolerance is in output units.
    FlatPath coarse;
    p.flatten(Transform::scaling(0.25f), 0.05f, coarse);
    KEEL_CHECK(coarse.contours[0].count < flat.contours[0].count);
}

KEEL_TEST(ui_path_arc_endpoints) {
    Path p;
    const float half = std::numbers::pi_v<float>;
    p.addArc({0.0f, 0.0f}, 10.0f, 0.0f, half);
    FlatPath flat;
    p.flatten(Transform::identity(), 0.01f, flat);
    KEEL_REQUIRE_EQ(flat.contours.size(), std::size_t{1});
    KEEL_CHECK(!flat.contours[0].closed);
    const Point first = flat.points.front();
    const Point last = flat.points.back();
    KEEL_CHECK_NEAR(first.x, 10.0f, 1e-4f);
    KEEL_CHECK_NEAR(first.y, 0.0f, 1e-4f);
    KEEL_CHECK_NEAR(last.x, -10.0f, 1e-3f);
    KEEL_CHECK_NEAR(last.y, 0.0f, 1e-3f);
    // The quarter point sits at 90 degrees.
    bool sawTop = false;
    for (const Point& q : flat.points) {
        if (std::abs(q.x) < 0.2f && std::abs(q.y - 10.0f) < 0.05f) {
            sawTop = true;
        }
    }
    KEEL_CHECK(sawTop);
}

KEEL_TEST(ui_path_hash_identity) {
    Path a;
    a.addRect({0.0f, 0.0f, 1.0f, 1.0f});
    Path b;
    b.addRect({0.0f, 0.0f, 1.0f, 1.0f});
    Path c;
    c.addRect({0.0f, 0.0f, 1.0f, 2.0f});
    KEEL_CHECK_EQ(a.hash(), b.hash());
    KEEL_CHECK(a.hash() != c.hash());
    KEEL_CHECK(a.hash() != Path{}.hash());
}

KEEL_TEST(ui_flat_path_builder) {
    FlatPath f;
    f.lineTo({1.0f, 1.0f}); // starts a contour
    f.lineTo({2.0f, 1.0f});
    f.close();
    f.moveTo({5.0f, 5.0f});
    KEEL_CHECK_EQ(f.contours.size(), std::size_t{2});
    KEEL_CHECK_EQ(f.contours[0].count, 2u);
    KEEL_CHECK(f.contours[0].closed);
    KEEL_CHECK(!f.contours[1].closed);
    KEEL_CHECK(f.bounds() == Rect(1.0f, 1.0f, 4.0f, 4.0f));
    f.clear();
    KEEL_CHECK(f.empty());
}
