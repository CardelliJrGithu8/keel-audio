// Costs of the paint layer: coverage rasterisation of typical widget shapes, a 4K-wide
// waveform stroke, and display-list recording (docs/UI_DESIGN.md §6).

#include <keel/bench/bench.hpp>
#include <keel/ui/paint/painter.hpp>
#include <keel/ui/paint/raster.hpp>
#include <keel/ui/paint/stroke.hpp>

#include <cmath>
#include <cstdio>
#include <vector>

using namespace keel;
using namespace keel::ui;

KEEL_BENCH(ui_raster_circle_64px) {
    Path circle;
    circle.addCircle({32.0f, 32.0f}, 30.0f);
    FlatPath flat;
    circle.flatten(Transform::identity(), 0.1f, flat);
    Rasterizer r;
    CoverageMask mask;
    const IntRect clip{0, 0, 64, 64};
    state.setItems(64 * 64);
    state.measure([&]() noexcept {
        static_cast<void>(r.rasterize(flat, FillRule::NonZero, clip, mask));
        bench::doNotOptimize(mask.coverage.data());
    });
}

KEEL_BENCH(ui_raster_knob_arc_stroke_48px) {
    Path arc;
    arc.addArc({24.0f, 24.0f}, 18.0f, 2.35f, 4.7f);
    StrokeStyle style;
    style.width = 4.0f;
    style.cap = LineCap::Round;
    Rasterizer r;
    Stroker stroker;
    CoverageMask mask;
    FlatPath out;
    const IntRect clip{0, 0, 48, 48};
    state.setItems(48 * 48);
    state.measure([&]() noexcept {
        out.clear();
        stroker.stroke(arc, style, Transform::identity(), 0.1f, out);
        static_cast<void>(r.rasterize(out, FillRule::NonZero, clip, mask));
        bench::doNotOptimize(mask.coverage.data());
    });
}

KEEL_BENCH(ui_raster_waveform_3840px) {
    // A 3840-point polyline of 2 px width across a 400 px tall display, re-rasterised each frame.
    std::vector<Point> pts;
    pts.reserve(3840);
    for (int i = 0; i < 3840; ++i) {
        const float x = static_cast<float>(i);
        pts.push_back({x, 200.0f + 150.0f * std::sin(x * 0.01f) * std::sin(x * 0.0013f)});
    }
    Path wave;
    wave.addPolyline(pts, false);
    StrokeStyle style;
    style.width = 2.0f;
    style.join = LineJoin::Bevel;
    FlatPath out;
    Rasterizer r;
    Stroker stroker;
    CoverageMask mask;
    const IntRect clip{0, 0, 3840, 400};
    state.setItems(3840 * 400);
    state.measure([&]() noexcept {
        out.clear();
        stroker.stroke(wave, style, Transform::identity(), 0.25f, out);
        static_cast<void>(r.rasterize(out, FillRule::NonZero, clip, mask));
        bench::doNotOptimize(mask.coverage.data());
    });
}

KEEL_BENCH(ui_raster_wave_band_3840x300) {
    // A filled band 3840 px wide and 300 px tall under a waveform edge (what a waveform or
    // spectrum display fills at 4K), re-rasterised each frame: the rows under the edge are runs.
    std::vector<Point> pts;
    pts.reserve(3840 / 2 + 3);
    for (int x = 0; x <= 3840; x += 2) {
        const float fx = static_cast<float>(x);
        pts.push_back({fx, 150.0f + 135.0f * std::sin(fx * 0.013f)});
    }
    pts.push_back({3840.0f, 300.0f});
    pts.push_back({0.0f, 300.0f});
    Path band;
    band.addPolyline(pts, true);
    FlatPath flat;
    band.flatten(Transform::identity(), 0.25f, flat);
    Rasterizer r;
    CoverageMask mask;
    const IntRect clip{0, 0, 3840, 300};
    state.setItems(3840 * 300);
    state.measure([&]() noexcept {
        static_cast<void>(r.rasterize(flat, FillRule::NonZero, clip, mask));
        bench::doNotOptimize(mask.coverage.data());
    });
}

KEEL_BENCH(ui_raster_wave_band_3840x300_tiles) {
    // The same band as tiles of 32 x 32 (M33): the tiles under the edge are written, the interior
    // and the empty tiles are not.
    std::vector<Point> pts;
    pts.reserve(3840 / 2 + 3);
    for (int x = 0; x <= 3840; x += 2) {
        const float fx = static_cast<float>(x);
        pts.push_back({fx, 150.0f + 135.0f * std::sin(fx * 0.013f)});
    }
    pts.push_back({3840.0f, 300.0f});
    pts.push_back({0.0f, 300.0f});
    Path band;
    band.addPolyline(pts, true);
    FlatPath flat;
    band.flatten(Transform::identity(), 0.25f, flat);
    Rasterizer r;
    CoverageTiles tiles;
    const IntRect clip{0, 0, 3840, 300};
    state.setItems(3840 * 300);
    state.measure([&]() noexcept {
        static_cast<void>(r.rasterizeTiles(flat, FillRule::NonZero, clip, 32, 32, tiles));
        bench::doNotOptimize(tiles.pixels.data());
    });
    std::printf("  (%zu of %d pixels stored in %zu segments)\n", tiles.mixedPixels(), 3840 * 300, tiles.segments.size());
}

KEEL_BENCH(ui_display_list_record_1000) {
    DisplayList list;
    Path shape;
    shape.addRoundedRect({{0.0f, 0.0f, 40.0f, 20.0f}, 6.0f});
    const Paint gradient = Paint::linear({0.0f, 0.0f}, {0.0f, 20.0f}, {{0.0f, Color::white()}, {1.0f, Color::gray(0.5f)}});
    state.setItems(1000);
    state.measure([&]() noexcept {
        list.clear();
        Painter p(list, {0.0f, 0.0f, 3840.0f, 2160.0f});
        for (int i = 0; i < 250; ++i) {
            p.save();
            p.translate(static_cast<float>((i % 50) * 70), static_cast<float>((i / 50) * 60));
            p.fillRect({0.0f, 0.0f, 60.0f, 50.0f}, Color::gray(0.2f));
            p.fillRoundedRect({{4.0f, 4.0f, 52.0f, 42.0f}, 5.0f}, gradient);
            p.fillPath(shape, Color::white());
            p.strokeCircle({30.0f, 25.0f}, 12.0f, StrokeStyle{}, Color::black());
            p.restore();
        }
        bench::doNotOptimize(list.commands().data());
    });
}
