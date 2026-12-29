// The coverage rasteriser: exact areas for pixel-aligned and fractional shapes, fill rules,
// clipping, and the stroker's geometry measured through coverage.

#include <keel/testing/test.hpp>
#include <keel/ui/paint/raster.hpp>
#include <keel/ui/paint/stroke.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <string_view>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

const IntRect kClip{0, 0, 256, 256};

CoverageMask rasterize(const Path& path, FillRule rule = FillRule::NonZero, const IntRect& clip = kClip,
                       const Transform& t = Transform::identity()) {
    FlatPath flat;
    path.flatten(t, 0.02f, flat);
    Rasterizer r;
    CoverageMask mask;
    static_cast<void>(r.rasterize(flat, rule, clip, mask));
    return mask;
}

} // namespace

KEEL_TEST(ui_raster_aligned_rect_is_exact) {
    Path p;
    p.addRect({10.0f, 20.0f, 30.0f, 5.0f});
    const CoverageMask m = rasterize(p);
    KEEL_CHECK(m.bounds == IntRect(10, 20, 30, 5));
    for (const std::uint8_t c : m.coverage) {
        KEEL_CHECK_EQ(static_cast<int>(c), 255);
    }
    KEEL_CHECK_NEAR(m.area(), 150.0, 1e-9);
    KEEL_CHECK_EQ(static_cast<int>(m.at(9, 20)), 0);
    KEEL_CHECK_EQ(static_cast<int>(m.at(10, 20)), 255);
}

KEEL_TEST(ui_raster_half_pixel_edges) {
    Path p;
    p.addRect({10.5f, 20.25f, 10.0f, 4.0f});
    const CoverageMask m = rasterize(p);
    KEEL_CHECK(m.bounds == IntRect(10, 20, 11, 5));
    // Left and right columns are half covered horizontally; top row three quarters, bottom row a quarter.
    KEEL_CHECK_EQ(static_cast<int>(m.at(10, 22)), 128);
    KEEL_CHECK_EQ(static_cast<int>(m.at(20, 22)), 128);
    KEEL_CHECK_EQ(static_cast<int>(m.at(15, 22)), 255);
    KEEL_CHECK_EQ(static_cast<int>(m.at(15, 20)), 191);
    KEEL_CHECK_EQ(static_cast<int>(m.at(15, 24)), 64);
    KEEL_CHECK_EQ(static_cast<int>(m.at(10, 20)), 96); // 0.5 * 0.75
    KEEL_CHECK_NEAR(m.area(), 40.0, 0.05);
}

KEEL_TEST(ui_raster_triangle_and_circle_areas) {
    Path tri;
    tri.moveTo({10.0f, 10.0f}).lineTo({70.3f, 15.2f}).lineTo({33.7f, 61.9f}).close();
    const CoverageMask t = rasterize(tri);
    const double expected = 0.5 * std::abs((70.3 - 10.0) * (61.9 - 10.0) - (33.7 - 10.0) * (15.2 - 10.0));
    KEEL_CHECK_NEAR(t.area(), expected, expected * 0.002);

    Path circle;
    circle.addCircle({100.0f, 100.0f}, 40.0f);
    const CoverageMask c = rasterize(circle);
    KEEL_CHECK_NEAR(c.area(), std::numbers::pi * 1600.0, std::numbers::pi * 1600.0 * 0.002);
    KEEL_CHECK_EQ(static_cast<int>(c.at(100, 100)), 255);
    KEEL_CHECK_EQ(static_cast<int>(c.at(140, 140)), 0);

    // Orientation does not matter for a single contour.
    Path reversed;
    reversed.moveTo({10.0f, 10.0f}).lineTo({33.7f, 61.9f}).lineTo({70.3f, 15.2f}).close();
    KEEL_CHECK_NEAR(rasterize(reversed).area(), t.area(), 1e-6);
}

KEEL_TEST(ui_raster_a_point_that_is_not_a_number_is_left_out_and_nothing_is_written_outside) {
    // A filled waveform with one sample that is not a number. Nothing between Painter::fillPath and
    // the accumulator refused the point; the rasteriser's first row came from a cast of NaN and it
    // wrote from row INT_MIN on, outside every buffer it has (found by reading, 2026-11-12). The
    // point is left out and its neighbours joined: the mask is the polygon without it, bit for bit.
    const float bad[] = {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                         -std::numeric_limits<float>::infinity()};
    Path without;
    without.moveTo({0.0f, 0.0f});
    without.lineTo({100.0f, 0.0f});
    without.lineTo({100.0f, 40.0f});
    without.lineTo({0.0f, 40.0f});
    without.close();
    const CoverageMask expected = rasterize(without);
    KEEL_REQUIRE(expected.bounds == IntRect(0, 0, 100, 40));
    for (const float value : bad) {
        for (const int where : {0, 1, 2}) { // the y of a middle point, its x, and the first point of the path
            Path with;
            if (where == 2) {
                with.moveTo({value, value});
                with.lineTo({0.0f, 0.0f});
            } else {
                with.moveTo({0.0f, 0.0f});
                with.lineTo(where == 0 ? Point{50.0f, value} : Point{value, 20.0f});
            }
            with.lineTo({100.0f, 0.0f});
            with.lineTo({100.0f, 40.0f});
            with.lineTo({0.0f, 40.0f});
            with.close();
            KEEL_CHECK(with.bounds() == without.bounds());
            const CoverageMask mask = rasterize(with);
            KEEL_CHECK(mask.bounds == expected.bounds);
            KEEL_CHECK(mask.coverage == expected.coverage);
        }
    }
    // A curve through a control point that is not a number is the chord to its end.
    Path curve;
    curve.moveTo({0.0f, 0.0f});
    curve.quadTo({50.0f, bad[0]}, {100.0f, 0.0f});
    curve.lineTo({100.0f, 40.0f});
    curve.lineTo({0.0f, 40.0f});
    curve.close();
    KEEL_CHECK(rasterize(curve).coverage == expected.coverage);
    // Nothing but such points: nothing is drawn.
    Path none;
    none.moveTo({bad[0], bad[0]});
    none.lineTo({bad[1], 3.0f});
    none.lineTo({4.0f, bad[2]});
    none.close();
    KEEL_CHECK(none.bounds().isEmpty());
    const CoverageMask empty = rasterize(none);
    KEEL_CHECK(empty.coverage.empty());
}

KEEL_TEST(ui_raster_fill_rules) {
    Path nested;
    nested.addRect({10.0f, 10.0f, 40.0f, 40.0f});
    nested.addRect({20.0f, 20.0f, 20.0f, 20.0f}); // same orientation
    const CoverageMask nonZero = rasterize(nested, FillRule::NonZero);
    KEEL_CHECK_EQ(static_cast<int>(nonZero.at(30, 30)), 255);
    KEEL_CHECK_NEAR(nonZero.area(), 1600.0, 1e-6);
    const CoverageMask evenOdd = rasterize(nested, FillRule::EvenOdd);
    KEEL_CHECK_EQ(static_cast<int>(evenOdd.at(30, 30)), 0);
    KEEL_CHECK_EQ(static_cast<int>(evenOdd.at(15, 15)), 255);
    KEEL_CHECK_NEAR(evenOdd.area(), 1200.0, 1e-6);

    // Opposite orientation makes a hole under both rules.
    Path ring;
    ring.addRect({10.0f, 10.0f, 40.0f, 40.0f});
    ring.moveTo({20.0f, 20.0f}).lineTo({20.0f, 40.0f}).lineTo({40.0f, 40.0f}).lineTo({40.0f, 20.0f}).close();
    KEEL_CHECK_EQ(static_cast<int>(rasterize(ring, FillRule::NonZero).at(30, 30)), 0);
    KEEL_CHECK_NEAR(rasterize(ring, FillRule::NonZero).area(), 1200.0, 1e-6);
}

KEEL_TEST(ui_raster_clipping) {
    Path p;
    p.addRect({-10.0f, -10.0f, 30.0f, 30.0f});
    const CoverageMask m = rasterize(p, FillRule::NonZero, IntRect{0, 0, 16, 16});
    KEEL_CHECK(m.bounds == IntRect(0, 0, 16, 16));
    KEEL_CHECK_NEAR(m.area(), 256.0, 1e-9);
    for (const std::uint8_t c : m.coverage) {
        KEEL_CHECK_EQ(static_cast<int>(c), 255);
    }
    // A diagonal crossing the clip keeps its slope inside.
    Path tri;
    tri.moveTo({-20.0f, 0.0f}).lineTo({20.0f, 0.0f}).lineTo({-20.0f, 40.0f}).close();
    const CoverageMask d = rasterize(tri, FillRule::NonZero, IntRect{0, 0, 40, 40});
    // Inside the clip the visible part is the triangle (0,0)-(20,0)-(0,20): area 200.
    KEEL_CHECK_NEAR(d.area(), 200.0, 0.5);
    KEEL_CHECK_EQ(static_cast<int>(d.at(2, 2)), 255);
    KEEL_CHECK_EQ(static_cast<int>(d.at(15, 15)), 0);
    // Entirely outside: nothing.
    Rasterizer r;
    FlatPath flat;
    Path far;
    far.addRect({100.0f, 100.0f, 5.0f, 5.0f});
    far.flatten(Transform::identity(), 0.1f, flat);
    CoverageMask none;
    KEEL_CHECK(!r.rasterize(flat, FillRule::NonZero, IntRect{0, 0, 16, 16}, none));
    KEEL_CHECK(none.coverage.empty());
}

KEEL_TEST(ui_raster_transform_scales_shapes) {
    Path p;
    p.addRect({5.0f, 5.0f, 10.0f, 10.0f});
    const CoverageMask m = rasterize(p, FillRule::NonZero, kClip, Transform::scaling(2.0f));
    KEEL_CHECK(m.bounds == IntRect(10, 10, 20, 20));
    KEEL_CHECK_NEAR(m.area(), 400.0, 1e-9);
}

KEEL_TEST(ui_raster_wide_bands_resolve_runs_between_written_cells) {
    // A 3000 x 100 band whose top edge crosses each row many times: the rows under the edge are
    // full coverage end to end, the area matches the polygon's, and the same bytes come out of a
    // fresh rasteriser and of one reused after a shape of another width (the bitmaps re-lay out).
    std::vector<Point> pts;
    for (int i = 0; i <= 3000; ++i) {
        pts.push_back({static_cast<float>(i), 50.0f + 30.0f * std::sin(static_cast<float>(i) * 0.7f)});
    }
    pts.push_back({3000.0f, 100.0f});
    pts.push_back({0.0f, 100.0f});
    double shoelace = 0.0;
    for (std::size_t i = 0; i < pts.size(); ++i) {
        const Point& p = pts[i];
        const Point& q = pts[(i + 1) % pts.size()];
        shoelace += static_cast<double>(p.x) * q.y - static_cast<double>(q.x) * p.y;
    }
    shoelace = std::abs(shoelace) * 0.5;
    Path band;
    band.addPolyline(pts, true);
    const IntRect clip{0, 0, 3000, 100};
    const CoverageMask a = rasterize(band, FillRule::NonZero, clip);
    KEEL_REQUIRE(!a.coverage.empty());
    KEEL_CHECK_EQ(a.bounds.width, 3000);
    KEEL_CHECK_EQ(a.bounds.bottom(), 100);
    for (const std::int32_t x : {0, 1, 1499, 2998, 2999}) {
        KEEL_CHECK_EQ(static_cast<int>(a.at(x, 90)), 255); // below every crossing
    }
    KEEL_CHECK_EQ(static_cast<int>(a.at(1500, 10)), 0); // above the band
    KEEL_CHECK_NEAR(a.area(), shoelace, 20.0);       // 8-bit rounding over thousands of edge cells
    FlatPath flat;
    band.flatten(Transform::identity(), 0.02f, flat);
    Rasterizer r;
    CoverageMask b;
    KEEL_REQUIRE(r.rasterize(flat, FillRule::NonZero, clip, b));
    KEEL_CHECK(a.coverage == b.coverage);
    Path circle;
    circle.addCircle({20.0f, 20.0f}, 8.0f);
    FlatPath circleFlat;
    circle.flatten(Transform::identity(), 0.02f, circleFlat);
    CoverageMask c;
    KEEL_REQUIRE(r.rasterize(circleFlat, FillRule::NonZero, IntRect{0, 0, 40, 40}, c));
    CoverageMask d;
    KEEL_REQUIRE(r.rasterize(flat, FillRule::NonZero, clip, d));
    KEEL_CHECK(a.coverage == d.coverage);
}

KEEL_TEST(ui_raster_tiles_are_the_dense_mask_with_the_interior_uniform) {
    // Tiles against the dense mask, byte for byte, over shapes that exercise every tile kind: a
    // wide band (uniform interior and empty tiles), a circle at a fractional offset, an even-odd
    // ring (a uniform hole), a rectangle with edges on tile boundaries, a thin stroke (mixed tiles
    // alone), a shape inside one tile and a clipped one; the same rasteriser reused between the
    // two editions, so the buffers' invariants hold across them.
    std::vector<Point> band;
    for (int x = 0; x <= 1200; x += 2) {
        const float fx = static_cast<float>(x);
        band.push_back({fx, 150.0f + 135.0f * std::sin(fx * 0.013f)});
    }
    band.push_back({1200.0f, 300.0f});
    band.push_back({0.0f, 300.0f});
    Path bandPath;
    bandPath.addPolyline(band, true);
    Path circle;
    circle.addCircle({250.3f, 240.7f}, 200.0f);
    Path ring;
    ring.addCircle({250.0f, 250.0f}, 200.0f);
    ring.addCircle({250.0f, 250.0f}, 120.0f);
    Path aligned;
    aligned.addRect({0.0f, 32.0f, 200.0f, 64.0f});
    std::vector<Point> wave;
    for (int i = 0; i < 1200; ++i) {
        wave.push_back({static_cast<float>(i), 100.0f + 60.0f * std::sin(static_cast<float>(i) * 0.02f)});
    }
    Path wavePath;
    wavePath.addPolyline(wave, false);
    StrokeStyle thin;
    thin.width = 2.0f;
    Stroker stroker;
    FlatPath stroked;
    stroker.stroke(wavePath, thin, Transform::identity(), 0.02f, stroked);
    Path small;
    small.addCircle({20.0f, 20.0f}, 5.0f);
    struct Case {
        const char* name;
        const Path* path;
        const FlatPath* flat;
        FillRule rule;
        IntRect clip;
        std::int32_t tileWidth;
        std::int32_t tileHeight;
    };
    const Case cases[] = {
        {"band", &bandPath, nullptr, FillRule::NonZero, IntRect{0, 0, 1200, 300}, 64, 16},
        {"band 64", &bandPath, nullptr, FillRule::NonZero, IntRect{0, 0, 1200, 300}, 64, 64},
        {"circle", &circle, nullptr, FillRule::NonZero, IntRect{0, 0, 500, 500}, 32, 32},
        {"ring", &ring, nullptr, FillRule::EvenOdd, IntRect{0, 0, 500, 500}, 64, 16},
        {"aligned", &aligned, nullptr, FillRule::NonZero, IntRect{0, 0, 256, 256}, 32, 32},
        {"stroke", nullptr, &stroked, FillRule::NonZero, IntRect{0, 0, 1200, 200}, 64, 16},
        {"small", &small, nullptr, FillRule::NonZero, IntRect{0, 0, 64, 64}, 32, 32},
        {"clipped", &circle, nullptr, FillRule::NonZero, IntRect{100, 100, 100, 100}, 16, 8},
    };
    Rasterizer r;
    for (const Case& c : cases) {
        FlatPath flat;
        if (c.path != nullptr) {
            c.path->flatten(Transform::identity(), 0.02f, flat);
        }
        const FlatPath& shape = c.flat != nullptr ? *c.flat : flat;
        CoverageMask dense;
        KEEL_REQUIRE(r.rasterize(shape, c.rule, c.clip, dense));
        CoverageTiles tiles;
        KEEL_REQUIRE(r.rasterizeTiles(shape, c.rule, c.clip, c.tileWidth, c.tileHeight, tiles));
        KEEL_CHECK(tiles.bounds == dense.bounds);
        KEEL_CHECK_EQ(tiles.tileWidth, c.tileWidth);
        KEEL_CHECK_EQ(tiles.tileHeight, c.tileHeight);
        CoverageMask expanded;
        tiles.expand(expanded);
        KEEL_CHECK(expanded.bounds == dense.bounds);
        const bool same = expanded.coverage == dense.coverage;
        KEEL_CHECK(same);
        if (!same) {
            std::size_t firstDifference = 0;
            while (firstDifference < dense.coverage.size() && expanded.coverage[firstDifference] == dense.coverage[firstDifference]) {
                ++firstDifference;
            }
            std::printf("%s: tiles differ from the dense mask first at pixel %zu of %zu\n", c.name, firstDifference, dense.coverage.size());
        }
        // at() agrees with the expansion at a few pixels.
        for (const std::int32_t x : {dense.bounds.x, dense.bounds.x + dense.bounds.width / 2, dense.bounds.right() - 1}) {
            for (const std::int32_t y : {dense.bounds.y, dense.bounds.y + dense.bounds.height / 2, dense.bounds.bottom() - 1}) {
                KEEL_CHECK_EQ(static_cast<int>(tiles.at(x, y)), static_cast<int>(dense.at(x, y)));
            }
        }
        std::size_t uniformFull = 0;
        std::size_t uniformEmpty = 0;
        std::size_t mixed = 0;
        for (const CoverageTiles::Segment& s : tiles.segments) {
            if (s.mixed) {
                ++mixed;
            } else if (s.value == 255) {
                ++uniformFull;
            } else if (s.value == 0) {
                ++uniformEmpty;
            }
        }
        std::printf("%s: %zu mixed, %zu full and %zu empty segments, %zu of %zu pixels stored\n", c.name, mixed, uniformFull, uniformEmpty,
                    tiles.mixedPixels(), dense.coverage.size());
        KEEL_CHECK(mixed > 0);
        KEEL_CHECK(tiles.mixedPixels() <= dense.coverage.size());
        if (std::string_view(c.name) == "band" || std::string_view(c.name) == "band 64" || std::string_view(c.name) == "circle") {
            KEEL_CHECK(uniformFull > 0);
            KEEL_CHECK(uniformEmpty > 0);
            KEEL_CHECK(tiles.mixedPixels() * 2 < dense.coverage.size());
        }
        if (std::string_view(c.name) == "ring") {
            KEEL_CHECK_EQ(static_cast<int>(tiles.at(250, 250)), 0); // the hole
            KEEL_CHECK_EQ(static_cast<int>(tiles.at(250, 90)), 255); // the ring
            KEEL_CHECK(uniformFull > 0);
        }
        if (std::string_view(c.name) == "aligned") {
            // Rows 32..95 are inside end to end from x = 0 to 200: the row of tiles at y = 32 and the one
            // at y = 64 are uniform where the rectangle is, mixed only where its right edge falls.
            KEEL_CHECK_EQ(static_cast<int>(tiles.at(100, 40)), 255);
            KEEL_CHECK_EQ(static_cast<int>(tiles.at(100, 31)), 0);
            KEEL_CHECK(uniformFull > 0);
        }
        if (std::string_view(c.name) == "stroke") {
            KEEL_CHECK_EQ(uniformFull, std::size_t{0});
            KEEL_CHECK(tiles.mixedPixels() * 2 < dense.coverage.size());
        }
        // The dense mask again from the reused rasteriser: the same bytes.
        CoverageMask again;
        KEEL_REQUIRE(r.rasterize(shape, c.rule, c.clip, again));
        KEEL_CHECK(again.coverage == dense.coverage);
    }
    // Nothing covered: false and cleared.
    FlatPath outside;
    small.flatten(Transform::identity(), 0.02f, outside);
    CoverageTiles none;
    KEEL_CHECK(!r.rasterizeTiles(outside, FillRule::NonZero, IntRect{100, 100, 50, 50}, 32, 32, none));
    KEEL_CHECK(none.rows.empty());
}

KEEL_TEST(ui_stroke_geometry_by_area) {
    StrokeStyle style;
    style.width = 4.0f;
    Path line;
    line.addLine({10.0f, 50.0f}, {110.0f, 50.0f});
    FlatPath out;
    strokePath(line, style, Transform::identity(), 0.02f, out);
    Rasterizer r;
    CoverageMask m;
    KEEL_REQUIRE(r.rasterize(out, FillRule::NonZero, kClip, m));
    KEEL_CHECK_NEAR(m.area(), 400.0, 1e-6); // butt caps: 100 x 4
    KEEL_CHECK(m.bounds == IntRect(10, 48, 100, 4));

    style.cap = LineCap::Square;
    out.clear();
    strokePath(line, style, Transform::identity(), 0.02f, out);
    KEEL_REQUIRE(r.rasterize(out, FillRule::NonZero, kClip, m));
    KEEL_CHECK_NEAR(m.area(), 416.0, 1e-6); // two half-width extensions

    style.cap = LineCap::Round;
    out.clear();
    strokePath(line, style, Transform::identity(), 0.005f, out);
    KEEL_REQUIRE(r.rasterize(out, FillRule::NonZero, kClip, m));
    KEEL_CHECK_NEAR(m.area(), 400.0 + std::numbers::pi * 4.0, 0.5); // a full disc of radius 2

    // An L with a miter join covers the outer corner square; a bevel cuts it diagonally.
    Path corner;
    corner.moveTo({20.0f, 20.0f}).lineTo({60.0f, 20.0f}).lineTo({60.0f, 60.0f});
    style.cap = LineCap::Butt;
    style.join = LineJoin::Miter;
    out.clear();
    strokePath(corner, style, Transform::identity(), 0.02f, out);
    KEEL_REQUIRE(r.rasterize(out, FillRule::NonZero, kClip, m));
    // Two 40 x 4 bodies overlapping in a 2 x 2 square (316), plus the 2 x 2 outer corner.
    KEEL_CHECK_NEAR(m.area(), 316.0 + 4.0, 0.05);
    KEEL_CHECK_EQ(static_cast<int>(m.at(61, 18)), 255); // outer corner filled by the miter
    style.join = LineJoin::Bevel;
    out.clear();
    strokePath(corner, style, Transform::identity(), 0.02f, out);
    KEEL_REQUIRE(r.rasterize(out, FillRule::NonZero, kClip, m));
    KEEL_CHECK_NEAR(m.area(), 316.0 + 2.0, 0.05); // the corner cut diagonally
    style.join = LineJoin::Round;
    out.clear();
    strokePath(corner, style, Transform::identity(), 0.005f, out);
    KEEL_REQUIRE(r.rasterize(out, FillRule::NonZero, kClip, m));
    KEEL_CHECK_NEAR(m.area(), 316.0 + std::numbers::pi, 0.5); // a quarter disc of radius 2

    // A closed square stroke is a ring: outer minus inner.
    Path square;
    square.addRect({20.0f, 20.0f, 40.0f, 40.0f});
    style.join = LineJoin::Miter;
    out.clear();
    strokePath(square, style, Transform::identity(), 0.02f, out);
    KEEL_REQUIRE(r.rasterize(out, FillRule::NonZero, kClip, m));
    KEEL_CHECK_NEAR(m.area(), 44.0 * 44.0 - 36.0 * 36.0, 0.05);
    KEEL_CHECK_EQ(static_cast<int>(m.at(40, 40)), 0);
}

KEEL_TEST(ui_stroke_degenerate_contours) {
    StrokeStyle style;
    style.width = 6.0f;
    style.cap = LineCap::Round;
    Path dot;
    dot.moveTo({30.0f, 30.0f}).lineTo({30.0f, 30.0f});
    FlatPath out;
    strokePath(dot, style, Transform::identity(), 0.005f, out);
    Rasterizer r;
    CoverageMask m;
    KEEL_REQUIRE(r.rasterize(out, FillRule::NonZero, kClip, m));
    KEEL_CHECK_NEAR(m.area(), std::numbers::pi * 9.0, 0.3);
    style.cap = LineCap::Butt;
    out.clear();
    strokePath(dot, style, Transform::identity(), 0.005f, out);
    KEEL_CHECK(!r.rasterize(out, FillRule::NonZero, kClip, m));
}
