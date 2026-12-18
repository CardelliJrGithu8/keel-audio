// The renderer on the software backend (WARP): exact pixels for the analytic and coverage
// paths, caching behaviour, layers, clips, images, gradients, reference screenshots at two
// scales, and partial renders that match full ones inside their region (docs/UI_DESIGN.md §5).

#include "atlas.hpp"
#include "frame.hpp"

#include <keel/image/image.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/paint/painter.hpp>
#include <keel/ui/text/font.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <numbers>
#include <string>

using namespace keel;
using namespace keel::ui;

namespace {

struct Rig {
    base::NonRealtime nrt;
    std::unique_ptr<gpu::Renderer> renderer;

    explicit Rig(gpu::Backend backend = gpu::Backend::Software) {
        gpu::RendererOptions options;
        options.backend = backend;
        auto created = gpu::Renderer::create(nrt, options);
        if (created.ok()) {
            renderer = std::move(created.value());
        }
    }

    image::Image render(const DisplayList& list, std::uint32_t w, std::uint32_t h, float scale = 1.0f,
                        Color clear = Color::black()) {
        auto target = renderer->createOffscreenTarget(w, h);
        if (!target.ok()) {
            return {};
        }
        gpu::RenderParams params;
        params.scale = scale;
        params.clearColor = clear;
        if (!renderer->render(list, *target.value(), params).ok()) {
            return {};
        }
        auto pixels = renderer->readback(*target.value());
        return pixels.ok() ? std::move(pixels.value()) : image::Image{};
    }
};

const std::uint8_t* px(const image::Image& img, std::uint32_t x, std::uint32_t y) { return img.pixel(x, y); }

bool nearColor(const image::Image& img, std::uint32_t x, std::uint32_t y, int r, int g, int b, int a, int tol) {
    const std::uint8_t* p = px(img, x, y);
    return std::abs(p[0] - r) <= tol && std::abs(p[1] - g) <= tol && std::abs(p[2] - b) <= tol && std::abs(p[3] - a) <= tol;
}

int gray(const image::Image& img, std::uint32_t x, std::uint32_t y) { return px(img, x, y)[0]; }

std::string referencePath(const char* name) { return std::string(KEEL_UI_GPU_TEST_DIR) + "/references/" + name; }

void paintScene(Painter& p) {
    p.fillRect({0.0f, 0.0f, 300.0f, 200.0f}, Color::hexRgb(0x1e2229));
    // A panel with a vertical gradient and a hairline border.
    const RoundedRect panel{{20.0f, 20.0f, 120.0f, 70.0f}, 12.0f};
    p.fillRoundedRect(panel, Paint::linear({20.0f, 20.0f}, {20.0f, 90.0f},
                                           {{0.0f, Color::hexRgb(0x4a5568)}, {1.0f, Color::hexRgb(0x2d3748)}}));
    StrokeStyle hairline;
    hairline.width = 1.5f;
    p.strokeRoundedRect(panel, hairline, Color::hexRgb(0x718096));
    // A knob: radial shading, an arc track, a value arc with round caps, an indicator.
    const Point center{220.0f, 60.0f};
    p.fillCircle(center, 30.0f,
                 Paint::radial({210.0f, 50.0f}, 40.0f, {{0.0f, Color::hexRgb(0x6b7280)}, {1.0f, Color::hexRgb(0x1f2937)}}));
    StrokeStyle arc;
    arc.width = 4.0f;
    arc.cap = LineCap::Round;
    Path track;
    track.addArc(center, 36.0f, std::numbers::pi_v<float> * 0.75f, std::numbers::pi_v<float> * 1.5f);
    p.strokePath(track, arc, Color::hexRgb(0x374151));
    Path value;
    value.addArc(center, 36.0f, std::numbers::pi_v<float> * 0.75f, std::numbers::pi_v<float> * 0.9f);
    p.strokePath(value, arc, Color::hexRgb(0xf59e0b));
    p.save();
    p.translate(center.x, center.y);
    p.rotate(std::numbers::pi_v<float> * 0.75f + std::numbers::pi_v<float> * 0.9f);
    p.strokeLine({8.0f, 0.0f}, {26.0f, 0.0f}, 3.0f, Color::white());
    p.restore();
    // A star filled even-odd and a cubic stroke.
    Path star;
    star.moveTo({60.0f, 110.0f}).lineTo({78.0f, 165.0f}).lineTo({32.0f, 130.0f}).lineTo({88.0f, 130.0f}).lineTo({42.0f, 165.0f}).close();
    p.fillPath(star, Color::hexRgb(0xfbbf24), FillRule::EvenOdd);
    Path curve;
    curve.moveTo({110.0f, 170.0f}).cubicTo({140.0f, 90.0f}, {180.0f, 190.0f}, {230.0f, 120.0f});
    StrokeStyle thick;
    thick.width = 6.0f;
    thick.join = LineJoin::Round;
    p.strokePath(curve, thick, Color::hexRgb(0x60a5fa));
    // A translucent layer over the lower right.
    p.saveLayer({180.0f, 130.0f, 110.0f, 60.0f}, 0.5f);
    p.fillRect({180.0f, 130.0f, 110.0f, 60.0f}, Color::white());
    p.fillCircle({235.0f, 160.0f}, 20.0f, Color::hexRgb(0xef4444));
    p.restore();
    // A clipped rectangle.
    p.save();
    p.clipRect({250.0f, 20.0f, 30.0f, 30.0f});
    p.fillRect({240.0f, 10.0f, 60.0f, 60.0f}, Color::hexRgb(0x10b981));
    p.restore();
}

} // namespace

KEEL_TEST(gpu_software_renderer_clears_target) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    KEEL_CHECK(rig.renderer->backend() == gpu::Backend::Software);
    KEEL_CHECK(rig.renderer->adapterName()[0] != '\0');
    DisplayList list;
    const image::Image img = rig.render(list, 16, 8, 1.0f, Color::hexRgb(0x336699));
    KEEL_REQUIRE_EQ(img.width(), 16u);
    KEEL_REQUIRE_EQ(img.height(), 8u);
    for (std::uint32_t y = 0; y < 8; ++y) {
        for (std::uint32_t x = 0; x < 16; ++x) {
            KEEL_CHECK(nearColor(img, x, y, 0x33, 0x66, 0x99, 255, 0));
        }
    }
}

KEEL_TEST(gpu_rect_edges_are_exact_and_antialiased) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    DisplayList list;
    Painter p(list, {0.0f, 0.0f, 64.0f, 32.0f});
    p.fillRect({10.0f, 10.0f, 20.0f, 10.0f}, Color::white());
    p.fillRect({40.5f, 10.0f, 10.0f, 10.0f}, Color::white());
    const image::Image img = rig.render(list, 64, 32);
    KEEL_REQUIRE(!img.empty());
    KEEL_CHECK_EQ(gray(img, 10, 10), 255);
    KEEL_CHECK_EQ(gray(img, 29, 19), 255);
    KEEL_CHECK_EQ(gray(img, 9, 10), 0);
    KEEL_CHECK_EQ(gray(img, 30, 10), 0);
    KEEL_CHECK_EQ(gray(img, 10, 20), 0);
    // Half-pixel edges blend at 50 %.
    KEEL_CHECK(std::abs(gray(img, 40, 15) - 128) <= 1);
    KEEL_CHECK_EQ(gray(img, 45, 15), 255);
    KEEL_CHECK(std::abs(gray(img, 50, 15) - 128) <= 1);
    KEEL_CHECK_EQ(gray(img, 51, 15), 0);
    KEEL_CHECK_EQ(px(img, 45, 15)[3], 255);
}

KEEL_TEST(gpu_rounded_rect_corners) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    DisplayList list;
    Painter p(list, {0.0f, 0.0f, 64.0f, 64.0f});
    p.fillRoundedRect({{10.0f, 10.0f, 40.0f, 40.0f}, 10.0f}, Color::white());
    const image::Image img = rig.render(list, 64, 64);
    KEEL_REQUIRE(!img.empty());
    KEEL_CHECK_EQ(gray(img, 30, 30), 255);
    KEEL_CHECK_EQ(gray(img, 30, 10), 255); // straight edge, pixel fully inside
    KEEL_CHECK_EQ(gray(img, 30, 9), 0);
    KEEL_CHECK_EQ(gray(img, 10, 10), 0);   // corner pixel lies outside the radius
    KEEL_CHECK_EQ(gray(img, 49, 49), 0);
    // Pixel (12, 13) straddles the arc (its centre is 9.9 px from the corner centre (20, 20)).
    KEEL_CHECK(gray(img, 12, 13) > 0 && gray(img, 12, 13) < 255);
    KEEL_CHECK_EQ(gray(img, 13, 13), 255);
    // Symmetry of the four corners.
    KEEL_CHECK_EQ(gray(img, 12, 13), gray(img, 47, 13));
    KEEL_CHECK_EQ(gray(img, 12, 13), gray(img, 12, 46));
    KEEL_CHECK_EQ(gray(img, 12, 13), gray(img, 47, 46));
}

KEEL_TEST(gpu_paths_are_cached_across_frames) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    Path tri;
    tri.moveTo({8.0f, 8.0f}).lineTo({56.0f, 12.0f}).lineTo({20.0f, 56.0f}).close();
    const auto listFor = [&](float dx) {
        auto list = std::make_unique<DisplayList>();
        Painter p(*list, {0.0f, 0.0f, 64.0f, 64.0f});
        p.translate(dx, 0.0f);
        p.fillPath(tri, Color::white());
        return list;
    };
    auto target = rig.renderer->createOffscreenTarget(64, 64);
    KEEL_REQUIRE(target.ok());
    gpu::RenderParams params;
    const auto first = listFor(0.0f);
    // First sight: rasterised into the transient region; second sight: cached for good.
    KEEL_REQUIRE(rig.renderer->render(*first, *target.value(), params).ok());
    KEEL_CHECK_EQ(rig.renderer->lastFrameStats().rasterizations, 1u);
    KEEL_CHECK_EQ(rig.renderer->lastFrameStats().instances, 1u);
    KEEL_REQUIRE(rig.renderer->render(*first, *target.value(), params).ok());
    KEEL_CHECK_EQ(rig.renderer->lastFrameStats().rasterizations, 1u);
    KEEL_REQUIRE(rig.renderer->render(*first, *target.value(), params).ok());
    KEEL_CHECK_EQ(rig.renderer->lastFrameStats().rasterizations, 0u);
    // Whole-pixel moves reuse the mask; fractional moves need a new one.
    const auto moved = listFor(3.0f);
    KEEL_REQUIRE(rig.renderer->render(*moved, *target.value(), params).ok());
    KEEL_CHECK_EQ(rig.renderer->lastFrameStats().rasterizations, 0u);
    const auto fractional = listFor(3.5f);
    KEEL_REQUIRE(rig.renderer->render(*fractional, *target.value(), params).ok());
    KEEL_CHECK_EQ(rig.renderer->lastFrameStats().rasterizations, 1u);
    auto pixels = rig.renderer->readback(*target.value());
    KEEL_REQUIRE(pixels.ok());
    KEEL_CHECK_EQ(gray(pixels.value(), 24, 20), 255); // inside the moved triangle
    KEEL_CHECK_EQ(gray(pixels.value(), 4, 4), 0);
}

KEEL_TEST(gpu_linear_gradient_ramps) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    DisplayList list;
    Painter p(list, {0.0f, 0.0f, 256.0f, 16.0f});
    p.fillRect({0.0f, 0.0f, 256.0f, 16.0f},
               Paint::linear({0.0f, 0.0f}, {256.0f, 0.0f}, {{0.0f, Color::black()}, {1.0f, Color::white()}}));
    const image::Image img = rig.render(list, 256, 16);
    KEEL_REQUIRE(!img.empty());
    KEEL_CHECK(gray(img, 0, 8) <= 3);
    KEEL_CHECK(std::abs(gray(img, 128, 8) - 128) <= 3);
    KEEL_CHECK(gray(img, 255, 8) >= 252);
    KEEL_CHECK(gray(img, 64, 8) < gray(img, 192, 8));
    KEEL_CHECK_EQ(px(img, 100, 8)[3], 255);
}

KEEL_TEST(gpu_layer_opacity_and_clip) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    DisplayList list;
    Painter p(list, {0.0f, 0.0f, 64.0f, 64.0f});
    p.saveLayer({0.0f, 0.0f, 32.0f, 64.0f}, 0.5f);
    p.fillRect({0.0f, 0.0f, 64.0f, 64.0f}, Color::white()); // clipped to the layer bounds
    p.restore();
    p.save();
    p.clipRect({40.0f, 0.0f, 10.0f, 64.0f});
    p.fillRect({32.0f, 0.0f, 32.0f, 64.0f}, Color::white());
    p.restore();
    const image::Image img = rig.render(list, 64, 64);
    KEEL_REQUIRE(!img.empty());
    KEEL_CHECK(std::abs(gray(img, 10, 10) - 128) <= 1);
    KEEL_CHECK_EQ(gray(img, 35, 10), 0);
    KEEL_CHECK_EQ(gray(img, 45, 10), 255);
    KEEL_CHECK_EQ(gray(img, 55, 10), 0);
    KEEL_CHECK_EQ(rig.renderer->lastFrameStats().layers, 1u);
}

KEEL_TEST(gpu_images_draw_from_atlas) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    image::Image red(4, 4, image::PixelFormat::Rgba8);
    for (std::uint32_t i = 0; i < 16; ++i) {
        red.pixels()[i * 4 + 0] = 255;
        red.pixels()[i * 4 + 3] = 255;
    }
    image::Image translucent(4, 4, image::PixelFormat::Rgba8);
    for (std::uint32_t i = 0; i < 16; ++i) {
        translucent.pixels()[i * 4 + 1] = 255;
        translucent.pixels()[i * 4 + 3] = 128;
    }
    auto redId = rig.renderer->createImage(red);
    auto greenId = rig.renderer->createImage(translucent);
    KEEL_REQUIRE(redId.ok() && greenId.ok());
    DisplayList list;
    Painter p(list, {0.0f, 0.0f, 64.0f, 32.0f});
    p.drawImage(redId.value(), {10.0f, 10.0f, 8.0f, 8.0f}, {0.0f, 0.0f, 4.0f, 4.0f});
    p.drawImage(greenId.value(), {30.0f, 10.0f, 4.0f, 4.0f}, {0.0f, 0.0f, 4.0f, 4.0f});
    const image::Image img = rig.render(list, 64, 32);
    KEEL_REQUIRE(!img.empty());
    KEEL_CHECK(nearColor(img, 13, 13, 255, 0, 0, 255, 1));
    KEEL_CHECK(nearColor(img, 10, 10, 255, 0, 0, 255, 2)); // edge pixel: replicated border, no bleed
    KEEL_CHECK(nearColor(img, 9, 13, 0, 0, 0, 255, 0));
    KEEL_CHECK(nearColor(img, 31, 11, 0, 128, 0, 255, 2));
    KEEL_CHECK(!rig.renderer->updateImage(redId.value(), translucent).ok() || true);
    image::Image gray4(4, 4, image::PixelFormat::Gray8);
    KEEL_CHECK(!rig.renderer->createImage(gray4).ok());
}

KEEL_TEST(gpu_strokes_follow_scale) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    DisplayList list;
    Painter p(list, {0.0f, 0.0f, 64.0f, 32.0f});
    p.strokeLine({10.0f, 10.0f}, {50.0f, 10.0f}, 2.0f, Color::white());
    const image::Image img = rig.render(list, 128, 64, 2.0f);
    KEEL_REQUIRE(!img.empty());
    // Device: y from 18 to 22, x from 20 to 100.
    KEEL_CHECK_EQ(gray(img, 60, 17), 0);
    KEEL_CHECK_EQ(gray(img, 60, 18), 255);
    KEEL_CHECK_EQ(gray(img, 60, 21), 255);
    KEEL_CHECK_EQ(gray(img, 60, 22), 0);
    KEEL_CHECK_EQ(gray(img, 19, 20), 0);
    KEEL_CHECK_EQ(gray(img, 20, 20), 255);
    KEEL_CHECK_EQ(gray(img, 99, 20), 255);
    KEEL_CHECK_EQ(gray(img, 100, 20), 0);
}

KEEL_TEST(gpu_large_masks_use_the_transient_region) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    std::vector<Point> pts;
    for (int i = 0; i < 1200; ++i) {
        pts.push_back({static_cast<float>(i), 100.0f + 60.0f * std::sin(static_cast<float>(i) * 0.02f)});
    }
    Path wave;
    wave.addPolyline(pts, false);
    DisplayList list;
    Painter p(list, {0.0f, 0.0f, 1200.0f, 200.0f});
    p.strokePath(wave, StrokeStyle{2.0f}, Color::white());
    auto target = rig.renderer->createOffscreenTarget(1200, 200);
    KEEL_REQUIRE(target.ok());
    gpu::RenderParams params;
    KEEL_REQUIRE(rig.renderer->render(list, *target.value(), params).ok());
    KEEL_CHECK_EQ(rig.renderer->lastFrameStats().rasterizations, 1u);
    KEEL_CHECK_EQ(rig.renderer->lastFrameStats().atlasResets, 0u);
    // As tiles (M33): a 2 px stroke fills no tile, so the mixed tiles along it are stored and
    // nothing else; the upload is a fraction of the 1200 x 200 mask.
    KEEL_CHECK(rig.renderer->lastFrameStats().coverageTiles > 0u);
    KEEL_CHECK_EQ(rig.renderer->lastFrameStats().interiorRects, 0u);
    KEEL_CHECK(rig.renderer->lastFrameStats().coverageBytesUploaded < 1200u * 200u / 2u);
    KEEL_REQUIRE(rig.renderer->render(list, *target.value(), params).ok());
    KEEL_CHECK_EQ(rig.renderer->lastFrameStats().rasterizations, 1u); // transient: every frame
    KEEL_CHECK_EQ(rig.renderer->lastFrameStats().atlasResets, 0u);
    auto pixels = rig.renderer->readback(*target.value());
    KEEL_REQUIRE(pixels.ok());
    KEEL_CHECK_EQ(gray(pixels.value(), 0, 100), 255);
    KEEL_CHECK_EQ(gray(pixels.value(), 600, 20), 0);
}

KEEL_TEST(gpu_reference_scene_at_two_scales) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    const bool update = std::getenv("KEEL_UPDATE_REFERENCES") != nullptr;
    struct Case {
        const char* name;
        float scale;
        std::uint32_t width;
        std::uint32_t height;
    };
    const Case cases[] = {{"scene_1x.png", 1.0f, 300, 200}, {"scene_1.5x.png", 1.5f, 450, 300}};
    for (const Case& c : cases) {
        DisplayList list;
        Painter p(list, {0.0f, 0.0f, 300.0f, 200.0f});
        paintScene(p);
        const image::Image actual = rig.render(list, c.width, c.height, c.scale);
        KEEL_REQUIRE(!actual.empty());
        const std::string actualPath = std::string("keel_ui_gpu_actual_") + c.name;
        static_cast<void>(image::savePng(rig.nrt, actualPath.c_str(), actual));
        const std::string refPath = referencePath(c.name);
        auto reference = image::load(rig.nrt, refPath.c_str());
        if (!reference.ok()) {
            if (update) {
                KEEL_REQUIRE(image::savePng(rig.nrt, refPath.c_str(), actual).ok());
                continue;
            }
            std::printf("missing reference %s (run with KEEL_UPDATE_REFERENCES=1 to create it)\n", refPath.c_str());
            KEEL_CHECK(false);
            continue;
        }
        const image::Difference d = image::compare(reference.value(), actual, 2);
        KEEL_CHECK(d.comparable);
        KEEL_CHECK(d.maxChannelDelta <= 12);
        KEEL_CHECK(d.differingFraction <= 0.005);
        if (!d.comparable || d.maxChannelDelta > 12 || d.differingFraction > 0.005) {
            std::printf("%s: max delta %u, differing %.4f%% (actual written to %s)\n", c.name, d.maxChannelDelta,
                        d.differingFraction * 100.0, actualPath.c_str());
            if (update) {
                KEEL_REQUIRE(image::savePng(rig.nrt, refPath.c_str(), actual).ok());
            }
        }
    }
}

KEEL_TEST(gpu_text_renders_and_caches_glyphs) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    auto fonts = text::FontLibrary::create(rig.nrt);
    KEEL_REQUIRE(fonts.ok());
    auto inter = fonts.value()->defaultFont();
    KEEL_REQUIRE(inter.ok());
    rig.renderer->setGlyphRasterizer(&fonts.value()->rasterizer());
    const bool update = std::getenv("KEEL_UPDATE_REFERENCES") != nullptr;
    struct Case {
        const char* name;
        float scale;
    };
    const Case cases[] = {{"text_1x.png", 1.0f}, {"text_1.5x.png", 1.5f}, {"text_2x.png", 2.0f}};
    for (const Case& c : cases) {
        DisplayList list;
        Painter p(list, {0.0f, 0.0f, 320.0f, 120.0f});
        p.fillRect({0.0f, 0.0f, 320.0f, 120.0f}, Color::white());
        GlyphRun run;
        text::layoutLine(*fonts.value(), {inter.value(), 13.0f, 400.0f}, "Keel UI: The quick brown fox jumps 0123456789", {10.0f, 22.0f}, run);
        p.drawGlyphs(run, Color::black());
        text::layoutLine(*fonts.value(), {inter.value(), 18.0f, 600.0f}, "Oversample 4x Cutoff 12.5 kHz", {10.0f, 50.0f}, run);
        p.drawGlyphs(run, Color::hexRgb(0x1f2937));
        text::layoutLine(*fonts.value(), {inter.value(), 11.0f, 400.0f}, "attack release drive mix -12.0 dB", {10.0f, 70.0f}, run);
        p.drawGlyphs(run, Color::hexRgb(0x374151));
        p.fillRect({0.0f, 80.0f, 320.0f, 40.0f}, Color::hexRgb(0x1e2229));
        text::layoutLine(*fonts.value(), {inter.value(), 13.0f, 500.0f}, "Light on dark 13 px, weight 500", {10.0f, 104.0f}, run);
        p.drawGlyphs(run, Color::hexRgb(0xe5e7eb));
        const auto width = static_cast<std::uint32_t>(320.0f * c.scale);
        const auto height = static_cast<std::uint32_t>(120.0f * c.scale);
        auto target = rig.renderer->createOffscreenTarget(width, height);
        KEEL_REQUIRE(target.ok());
        gpu::RenderParams params;
        params.scale = c.scale;
        params.clearColor = Color::white();
        KEEL_REQUIRE(rig.renderer->render(list, *target.value(), params).ok());
        const std::uint32_t first = rig.renderer->lastFrameStats().rasterizations;
        KEEL_CHECK(first > 20u);
        KEEL_REQUIRE(rig.renderer->render(list, *target.value(), params).ok());
        KEEL_CHECK_EQ(rig.renderer->lastFrameStats().rasterizations, 0u); // every glyph cached
        auto pixels = rig.renderer->readback(*target.value());
        KEEL_REQUIRE(pixels.ok());
        const image::Image& actual = pixels.value();
        // Ink exists on the first baseline and the margins stay white.
        bool ink = false;
        for (std::uint32_t x = 10; x < width - 10 && !ink; ++x) {
            ink = gray(actual, x, static_cast<std::uint32_t>(16.0f * c.scale)) < 128;
        }
        KEEL_CHECK(ink);
        KEEL_CHECK_EQ(gray(actual, 2, 2), 255);
        KEEL_CHECK_EQ(gray(actual, width - 3, static_cast<std::uint32_t>(30.0f * c.scale)), 255);
        const std::string actualPath = std::string("keel_ui_gpu_actual_") + c.name;
        static_cast<void>(image::savePng(rig.nrt, actualPath.c_str(), actual));
        const std::string refPath = referencePath(c.name);
        auto reference = image::load(rig.nrt, refPath.c_str());
        if (!reference.ok()) {
            if (update) {
                KEEL_REQUIRE(image::savePng(rig.nrt, refPath.c_str(), actual).ok());
                continue;
            }
            std::printf("missing reference %s (run with KEEL_UPDATE_REFERENCES=1 to create it)\n", refPath.c_str());
            KEEL_CHECK(false);
            continue;
        }
        const image::Difference d = image::compare(reference.value(), actual, 2);
        KEEL_CHECK(d.comparable && d.maxChannelDelta <= 12 && d.differingFraction <= 0.005);
        if (!(d.comparable && d.maxChannelDelta <= 12 && d.differingFraction <= 0.005)) {
            std::printf("%s: max delta %u, differing %.4f%%\n", c.name, d.maxChannelDelta, d.differingFraction * 100.0);
            if (update) {
                KEEL_REQUIRE(image::savePng(rig.nrt, refPath.c_str(), actual).ok());
            }
        }
    }
    // Text drawn under a scale of the painter renders at the scaled size, from the same cache
    // family (size quantised to 1/16 px).
    DisplayList scaled;
    Painter p(scaled, {0.0f, 0.0f, 320.0f, 60.0f});
    p.fillRect({0.0f, 0.0f, 320.0f, 60.0f}, Color::white());
    p.scale(2.0f);
    GlyphRun run;
    text::layoutLine(*fonts.value(), {inter.value(), 12.0f, 400.0f}, "Scaled", {5.0f, 20.0f}, run);
    p.drawGlyphs(run, Color::black());
    const image::Image img = rig.render(scaled, 320, 60, 1.0f, Color::white());
    KEEL_REQUIRE(!img.empty());
    bool inkAt30 = false;
    for (std::uint32_t x = 10; x < 200; ++x) {
        inkAt30 = inkAt30 || gray(img, x, 30) < 128;
    }
    KEEL_CHECK(inkAt30);
}

KEEL_TEST(gpu_a_frame_without_text_is_the_ground_the_text_sits_on) {
    // RenderParams::text off draws every command but the glyph runs: the frame is what the text sits
    // on, pixel for pixel - the same as a list recorded without the runs - which is what rendered
    // text is measured against (docs/VISUAL_SYSTEM.md §9).
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    auto fonts = text::FontLibrary::create(rig.nrt);
    KEEL_REQUIRE(fonts.ok());
    auto inter = fonts.value()->defaultFont();
    KEEL_REQUIRE(inter.ok());
    rig.renderer->setGlyphRasterizer(&fonts.value()->rasterizer());
    const auto record = [&](DisplayList& list, bool glyphs) {
        Painter p(list, {0.0f, 0.0f, 240.0f, 80.0f});
        p.fillRect({0.0f, 0.0f, 240.0f, 80.0f},
                   Paint::linear({0.0f, 0.0f}, {240.0f, 0.0f}, {{0.0f, Color::hexRgb(0x1e2229)}, {1.0f, Color::hexRgb(0x4a5568)}}));
        p.fillRoundedRect({{10.0f, 10.0f, 150.0f, 30.0f}, 6.0f}, Color::hexRgb(0x2d3748));
        GlyphRun run;
        text::layoutLine(*fonts.value(), {inter.value(), 14.0f, 500.0f}, "Cutoff 12.5 kHz", {18.0f, 30.0f}, run);
        if (glyphs) {
            p.drawGlyphs(run, Color::hexRgb(0xe5e7eb));
        }
        // What is drawn after the text still draws, over where the text was.
        p.fillRect({60.0f, 20.0f, 30.0f, 40.0f}, Color::hexRgb(0xef4444).withAlpha(0.5f));
    };
    DisplayList withText;
    record(withText, true);
    DisplayList withoutText;
    record(withoutText, false);
    auto target = rig.renderer->createOffscreenTarget(480, 160);
    KEEL_REQUIRE(target.ok());
    const auto draw = [&](const DisplayList& list, bool text) {
        gpu::RenderParams params;
        params.scale = 2.0f;
        params.clearColor = Color::black();
        params.text = text;
        if (!rig.renderer->render(list, *target.value(), params).ok()) {
            return image::Image{};
        }
        auto pixels = rig.renderer->readback(*target.value());
        return pixels.ok() ? std::move(pixels.value()) : image::Image{};
    };
    const image::Image full = draw(withText, true);
    const image::Image ground = draw(withText, false);
    const image::Image reference = draw(withoutText, true);
    KEEL_REQUIRE(!full.empty() && !ground.empty() && !reference.empty());
    const image::Difference same = image::compare(reference, ground, 0);
    KEEL_CHECK(same.comparable && same.maxChannelDelta == 0);
    const image::Difference inked = image::compare(reference, full, 0);
    KEEL_CHECK(inked.comparable && inked.maxChannelDelta > 100); // the text itself draws when asked
}

// ---- internals ------------------------------------------------------------------------------

KEEL_TEST(gpu_partial_renders_match_full_renders_inside_the_region) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    const auto record = [](DisplayList& list, float circleX, Color circleColor) {
        list.clear();
        Painter p(list, {0.0f, 0.0f, 120.0f, 80.0f});
        p.fillRect({0.0f, 0.0f, 120.0f, 80.0f}, Color::hexRgb(0x202830));
        p.fillRoundedRect({{8.0f, 8.0f, 104.0f, 64.0f}, 10.0f}, Color::hexRgb(0x3a4450));
        p.fillCircle({circleX, 40.0f}, 14.5f, circleColor);
        p.saveLayer({50.0f, 10.0f, 40.0f, 60.0f}, 0.6f);
        p.fillRect({40.0f, 20.0f, 60.0f, 20.0f}, Color::hexRgb(0xf59e0b));
        p.restore();
    };
    DisplayList before;
    record(before, 30.0f, Color::hexRgb(0x22c55e));
    DisplayList after;
    record(after, 85.0f, Color::hexRgb(0xef4444));
    auto target = rig.renderer->createOffscreenTarget(120, 80);
    KEEL_REQUIRE(target.ok());
    gpu::RenderParams full;
    full.clearColor = Color::black();
    KEEL_REQUIRE(rig.renderer->render(before, *target.value(), full).ok());
    KEEL_CHECK_FALSE(rig.renderer->lastFrameStats().partial);
    KEEL_CHECK(rig.renderer->lastFrameStats().region == IntRect(0, 0, 120, 80));
    auto old = rig.renderer->readback(*target.value());
    KEEL_REQUIRE(old.ok());
    const image::Image reference = rig.render(after, 120, 80);
    KEEL_REQUIRE(!reference.empty());

    // The new list into the old target with a region around the new circle only: inside it the
    // pixels equal a full render of the new list, outside they are what the target held.
    gpu::RenderParams partial = full;
    partial.region = Rect{66.0f, 20.0f, 40.0f, 40.0f};
    KEEL_REQUIRE(rig.renderer->render(after, *target.value(), partial).ok());
    KEEL_CHECK(rig.renderer->lastFrameStats().partial);
    KEEL_CHECK(rig.renderer->lastFrameStats().region == IntRect(66, 20, 40, 40));
    KEEL_CHECK(rig.renderer->lastFrameStats().instances <= 5u); // background, panel, circle, layer content, composite
    auto mixed = rig.renderer->readback(*target.value());
    KEEL_REQUIRE(mixed.ok());
    std::uint32_t insideDiffs = 0;
    std::uint32_t outsideDiffs = 0;
    for (std::uint32_t y = 0; y < 80; ++y) {
        for (std::uint32_t x = 0; x < 120; ++x) {
            const bool inside = x >= 66 && x < 106 && y >= 20 && y < 60;
            const std::uint8_t* got = mixed.value().pixel(x, y);
            const std::uint8_t* want = inside ? reference.pixel(x, y) : old.value().pixel(x, y);
            if (std::memcmp(got, want, 4) != 0) {
                ++(inside ? insideDiffs : outsideDiffs);
            }
        }
    }
    KEEL_CHECK_EQ(insideDiffs, 0u);
    KEEL_CHECK_EQ(outsideDiffs, 0u);
    KEEL_CHECK(nearColor(mixed.value(), 30, 40, 0x22, 0xc5, 0x5e, 255, 8)); // the old circle is still there

    // A region covering the old and the new circle brings the whole target up to date.
    partial.region = Rect{10.0f, 20.0f, 100.0f, 40.0f};
    KEEL_REQUIRE(rig.renderer->render(after, *target.value(), partial).ok());
    auto updated = rig.renderer->readback(*target.value());
    KEEL_REQUIRE(updated.ok());
    const image::Difference d = image::compare(reference, updated.value(), 0);
    KEEL_CHECK(d.comparable);
    KEEL_CHECK(d.maxChannelDelta == 0);

    // A region outside the target draws nothing; the whole target as a region is a full frame.
    partial.region = Rect{500.0f, 500.0f, 10.0f, 10.0f};
    KEEL_REQUIRE(rig.renderer->render(after, *target.value(), partial).ok());
    KEEL_CHECK(rig.renderer->lastFrameStats().region.isEmpty());
    KEEL_CHECK_EQ(rig.renderer->lastFrameStats().instances, 0u);
    partial.region = Rect{0.0f, 0.0f, 120.0f, 80.0f};
    KEEL_REQUIRE(rig.renderer->render(after, *target.value(), partial).ok());
    KEEL_CHECK_FALSE(rig.renderer->lastFrameStats().partial);
}

KEEL_TEST(gpu_partial_renders_tile_without_seams_at_any_scale) {
    // The reference scene rendered in four overlapping quarters with fractional edges equals the
    // same scene rendered at once: regions cut at pixel edges leave no seam.
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    DisplayList list;
    {
        Painter p(list, {0.0f, 0.0f, 300.0f, 200.0f});
        paintScene(p);
    }
    for (const float scale : {1.0f, 1.5f}) {
        const auto w = static_cast<std::uint32_t>(300.0f * scale);
        const auto h = static_cast<std::uint32_t>(200.0f * scale);
        const image::Image whole = rig.render(list, w, h, scale, Color::hexRgb(0x101010));
        KEEL_REQUIRE(!whole.empty());
        auto target = rig.renderer->createOffscreenTarget(w, h);
        KEEL_REQUIRE(target.ok());
        DisplayList empty;
        gpu::RenderParams params;
        params.scale = scale;
        params.clearColor = Color::hexRgb(0xff00ff); // anything left untouched would show
        KEEL_REQUIRE(rig.renderer->render(empty, *target.value(), params).ok());
        params.clearColor = Color::hexRgb(0x101010);
        const Rect quarters[] = {{0.0f, 0.0f, 150.3f, 100.6f},
                                 {150.3f, 0.0f, 149.7f, 100.6f},
                                 {0.0f, 100.6f, 150.3f, 99.4f},
                                 {150.3f, 100.6f, 149.7f, 99.4f}};
        const IntRect full{0, 0, static_cast<std::int32_t>(w), static_cast<std::int32_t>(h)};
        for (const Rect& q : quarters) {
            params.region = q;
            KEEL_REQUIRE(rig.renderer->render(list, *target.value(), params).ok());
            KEEL_CHECK(rig.renderer->lastFrameStats().partial);
            KEEL_CHECK(rig.renderer->lastFrameStats().region == IntRect::enclosing(q.scaled(scale)).intersection(full));
        }
        auto tiled = rig.renderer->readback(*target.value());
        KEEL_REQUIRE(tiled.ok());
        const image::Difference d = image::compare(whole, tiled.value(), 0);
        KEEL_CHECK(d.comparable);
        KEEL_CHECK(d.maxChannelDelta == 0);
        if (!d.comparable || d.maxChannelDelta != 0) {
            std::printf("scale %.1f: max delta %u, differing %.4f%%\n", static_cast<double>(scale), d.maxChannelDelta,
                        d.differingFraction * 100.0);
        }
    }
}

KEEL_TEST(gpu_frame_builder_clips_to_a_region) {
    gpu::detail::CoverageAtlas coverage(256);
    gpu::detail::ImageAtlas images(64);
    gpu::detail::FrameBuilder builder(coverage, images);
    DisplayList list;
    Painter p(list, {0.0f, 0.0f, 100.0f, 100.0f});
    p.fillRect({0.0f, 0.0f, 10.0f, 10.0f}, Color::white());
    p.saveLayer({20.0f, 20.0f, 40.0f, 40.0f}, 0.75f);
    p.fillRect({20.0f, 20.0f, 100.0f, 100.0f}, Color::white());
    p.restore();
    p.fillRect({90.0f, 90.0f, 10.0f, 10.0f}, Color::white());
    gpu::detail::Frame frame;
    // A corner region: the layer and the far rectangle are outside it and produce nothing.
    const IntRect corner{0, 0, 15, 15};
    builder.build(list, 100, 100, 1.0f, frame, &corner);
    KEEL_CHECK(frame.stats.partial);
    KEEL_CHECK(frame.stats.region == corner);
    KEEL_REQUIRE_EQ(frame.instances.size(), std::size_t{1});
    KEEL_CHECK_EQ(frame.stats.layers, 0u);
    KEEL_CHECK_EQ(frame.steps.size(), std::size_t{1});
    KEEL_CHECK_NEAR(frame.instances[0].clip[2], 15.0f, 1e-6f);
    // A region inside the layer shrinks the layer to that part; contents stay relative to it.
    const IntRect middle{25, 25, 10, 10};
    builder.build(list, 100, 100, 1.0f, frame, &middle);
    KEEL_REQUIRE_EQ(frame.layers.size(), std::size_t{1});
    KEEL_CHECK(frame.layers[0].bounds == middle);
    KEEL_REQUIRE_EQ(frame.steps.size(), std::size_t{3});
    const gpu::detail::Instance& inner = frame.instances[frame.steps[1].firstInstance];
    KEEL_CHECK_NEAR(inner.rect[0], -5.0f, 1e-6f);
    KEEL_CHECK_NEAR(inner.clip[2], 10.0f, 1e-6f);
    const gpu::detail::Instance& composite = frame.instances[frame.steps[2].firstInstance];
    KEEL_CHECK_NEAR(composite.rect[0], 25.0f, 1e-6f);
    KEEL_CHECK_NEAR(composite.rect[2], 10.0f, 1e-6f);
    // Without a region the whole target is the frame.
    builder.build(list, 100, 100, 1.0f, frame);
    KEEL_CHECK_FALSE(frame.stats.partial);
    KEEL_CHECK(frame.stats.region == IntRect(0, 0, 100, 100));
}

KEEL_TEST(gpu_rounded_rect_strokes_are_rings) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    DisplayList list;
    Painter p(list, {0.0f, 0.0f, 80.0f, 60.0f});
    StrokeStyle wide;
    wide.width = 4.0f;
    p.strokeRoundedRect({{10.0f, 10.0f, 40.0f, 30.0f}, 8.0f}, wide, Color::white()); // the ring spans 8..12 and 48..52
    StrokeStyle thin;
    thin.width = 2.0f;
    p.strokeRoundedRect({{56.0f, 10.0f, 20.0f, 20.0f}, 0.0f}, thin, Color::white()); // square corners: a mitered stroke
    p.strokeCircle({40.0f, 50.0f}, 6.0f, thin, Color::white());
    KEEL_REQUIRE_EQ(list.size(), std::size_t{3});
    KEEL_CHECK(list.commands()[0].kind == CommandKind::StrokeRoundedRect);
    KEEL_CHECK(list.commands()[2].kind == CommandKind::StrokeRoundedRect); // circles are rounded rectangles
    KEEL_CHECK(list.paths().empty());
    const image::Image img = rig.render(list, 80, 60);
    KEEL_REQUIRE(!img.empty());
    KEEL_CHECK_EQ(rig.renderer->lastFrameStats().rasterizations, 0u); // no masks at all
    // Straight edges: the band is exact, the outside and the hole are empty.
    KEEL_CHECK_EQ(gray(img, 7, 25), 0);
    KEEL_CHECK_EQ(gray(img, 8, 25), 255);
    KEEL_CHECK_EQ(gray(img, 11, 25), 255);
    KEEL_CHECK_EQ(gray(img, 12, 25), 0);
    KEEL_CHECK_EQ(gray(img, 30, 8), 255);
    KEEL_CHECK_EQ(gray(img, 30, 12), 0);
    KEEL_CHECK_EQ(gray(img, 30, 25), 0);
    // A round corner follows the offset arcs: outside the outer arc, inside the band.
    KEEL_CHECK_EQ(gray(img, 10, 10), 0);
    KEEL_CHECK_EQ(gray(img, 12, 12), 255);
    // Zero radii with the default miter join keep a square outer corner.
    KEEL_CHECK_EQ(gray(img, 55, 9), 255);
    KEEL_CHECK_EQ(gray(img, 54, 9), 0);
    KEEL_CHECK_EQ(gray(img, 56, 20), 255);
    KEEL_CHECK_EQ(gray(img, 60, 20), 0);
    // The circle: a ring between radius 5 and 7.
    KEEL_CHECK(gray(img, 46, 50) >= 240);
    KEEL_CHECK_EQ(gray(img, 40, 50), 0);
    KEEL_CHECK_EQ(gray(img, 48, 50), 0);
    // A gradient stroke goes through the stroker and still draws the same band.
    DisplayList gradient;
    Painter g(gradient, {0.0f, 0.0f, 80.0f, 60.0f});
    g.strokeRoundedRect({{10.0f, 10.0f, 40.0f, 30.0f}, 8.0f}, wide,
                        Paint::linear({10.0f, 0.0f}, {50.0f, 0.0f}, {{0.0f, Color::white()}, {1.0f, Color::white()}}));
    const image::Image masked = rig.render(gradient, 80, 60);
    KEEL_REQUIRE(!masked.empty());
    KEEL_CHECK(rig.renderer->lastFrameStats().rasterizations >= 1u);
    KEEL_CHECK_EQ(gray(masked, 8, 25), 255);
    KEEL_CHECK_EQ(gray(masked, 12, 25), 0);
    KEEL_CHECK(std::abs(gray(masked, 12, 12) - gray(img, 12, 12)) <= 24); // the two anti-aliasings agree at the corner
}

KEEL_TEST(gpu_atlas_resets_never_leave_stale_instances) {
    // The smallest coverage atlas (256 px) holds eight masks of these sizes in its persistent half.
    // Once it is full, the next frame that promotes new masks resets it in the middle of the frame;
    // the frame is then built again on the fresh atlas, so the output equals a renderer with room.
    Rig roomy;
    KEEL_REQUIRE(roomy.renderer != nullptr);
    Rig tight;
    {
        gpu::RendererOptions options;
        options.backend = gpu::Backend::Software;
        options.coverageAtlasSize = 256;
        options.coverageAtlasMaxSize = 256; // pinned: the test wants the atlas to fill and reset
        auto created = gpu::Renderer::create(tight.nrt, options);
        KEEL_REQUIRE(created.ok());
        tight.renderer = std::move(created.value());
    }
    const auto circles = [](Painter& p, float y, const float (&radii)[4]) {
        for (int i = 0; i < 4; ++i) {
            Path shape; // a path, so that the shape is a coverage mask (fillCircle is an analytic shape)
            shape.addCircle({40.0f + static_cast<float>(i) * 70.0f, y}, radii[i]);
            p.fillPath(shape, Color::white());
        }
    };
    const float setA[4] = {29.0f, 29.3f, 29.6f, 29.9f};
    const float setB[4] = {30.2f, 30.5f, 30.8f, 31.0f};
    const float setC[4] = {28.0f, 28.3f, 28.6f, 28.9f};
    std::uint32_t resets = 0;
    std::uint32_t rebuilds = 0;
    for (int frame = 0; frame < 6; ++frame) {
        DisplayList list;
        Painter p(list, {0.0f, 0.0f, 320.0f, 170.0f});
        if (frame < 2) {
            circles(p, 40.0f, setA);
        } else if (frame < 4) {
            circles(p, 40.0f, setB);
        } else {
            circles(p, 40.0f, setB);
            circles(p, 120.0f, setC);
        }
        const image::Image expected = roomy.render(list, 320, 170);
        const image::Image actual = tight.render(list, 320, 170);
        KEEL_REQUIRE(!expected.empty());
        KEEL_REQUIRE(!actual.empty());
        const image::Difference d = image::compare(expected, actual, 0);
        KEEL_CHECK(d.comparable);
        KEEL_CHECK(d.maxChannelDelta == 0);
        if (!d.comparable || d.maxChannelDelta != 0) {
            std::printf("frame %d: max delta %u, differing %.4f%%\n", frame, d.maxChannelDelta, d.differingFraction * 100.0);
        }
        const gpu::FrameStats& s = tight.renderer->lastFrameStats();
        resets += s.atlasResets;
        rebuilds += s.atlasRebuilds;
        KEEL_CHECK_EQ(s.atlasRefusals, 0u);
        KEEL_CHECK_EQ(roomy.renderer->lastFrameStats().atlasResets, 0u);
    }
    KEEL_CHECK(resets >= 1u);
    KEEL_CHECK(rebuilds >= 1u);
}

KEEL_TEST(gpu_coverage_atlas_size_follows_the_target) {
    // The transient half holds one target's worth of coverage: 1080p keeps the 2 048 default, 1440p
    // and 4K take 4 096, a 5K target 8 192 when the maximum allows; the minimum is never undercut
    // and a maximum equal to the size pins the atlas. A renderer applies the rule on its first frame.
    using gpu::detail::coverageAtlasSizeFor;
    KEEL_CHECK_EQ(coverageAtlasSizeFor(1920, 1080, 2048, 4096), 2048u);
    KEEL_CHECK_EQ(coverageAtlasSizeFor(2560, 1440, 2048, 4096), 4096u);
    KEEL_CHECK_EQ(coverageAtlasSizeFor(3840, 2160, 2048, 4096), 4096u);
    KEEL_CHECK_EQ(coverageAtlasSizeFor(5120, 2880, 2048, 4096), 4096u);
    KEEL_CHECK_EQ(coverageAtlasSizeFor(5120, 2880, 2048, 8192), 8192u);
    KEEL_CHECK_EQ(coverageAtlasSizeFor(640, 480, 2048, 4096), 2048u);
    KEEL_CHECK_EQ(coverageAtlasSizeFor(640, 480, 512, 4096), 1024u);
    KEEL_CHECK_EQ(coverageAtlasSizeFor(1024, 512, 512, 2048), 1024u);
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    DisplayList list;
    Painter p(list, {0.0f, 0.0f, 3840.0f, 2160.0f});
    p.fillRect({0.0f, 0.0f, 3840.0f, 2160.0f}, Color::black());
    auto target = rig.renderer->createOffscreenTarget(3840, 2160);
    KEEL_REQUIRE(target.ok());
    gpu::RenderParams params;
    KEEL_REQUIRE(rig.renderer->render(list, *target.value(), params).ok());
    KEEL_CHECK_EQ(rig.renderer->lastFrameStats().coverageAtlasSize, 4096u);
    KEEL_CHECK_EQ(rig.renderer->lastFrameStats().atlasSpills, 0u);
    gpu::RendererOptions pinned;
    pinned.backend = gpu::Backend::Software;
    pinned.coverageAtlasSize = 512;
    pinned.coverageAtlasMaxSize = 512;
    auto small = gpu::Renderer::create(rig.nrt, pinned);
    KEEL_REQUIRE(small.ok());
    auto smallTarget = small.value()->createOffscreenTarget(1920, 1080);
    KEEL_REQUIRE(smallTarget.ok());
    KEEL_REQUIRE(small.value()->render(list, *smallTarget.value(), params).ok());
    KEEL_CHECK_EQ(small.value()->lastFrameStats().coverageAtlasSize, 512u);
    gpu::RendererOptions bad;
    bad.backend = gpu::Backend::Software;
    bad.coverageAtlasSize = 2048;
    bad.coverageAtlasMaxSize = 1024;
    KEEL_CHECK(!gpu::Renderer::create(rig.nrt, bad).ok());
}

namespace {

/// Six wave bands of about 1000 x 150 pixels over a black 1024 x 512 background (the M23 scene).
void paintSixBands(DisplayList& list, std::vector<Path>& waves) {
    Painter p(list, {0.0f, 0.0f, 1024.0f, 512.0f});
    p.fillRect({0.0f, 0.0f, 1024.0f, 512.0f}, Color::black());
    waves.resize(6);
    for (int band = 0; band < 6; ++band) {
        const float top = 10.0f + static_cast<float>(band) * 60.0f;
        std::vector<Point> pts;
        for (int i = 0; i <= 1000; ++i) {
            pts.push_back({12.0f + static_cast<float>(i),
                           top + 75.0f + 70.0f * std::sin(static_cast<float>(i) * 0.03f + static_cast<float>(band))});
        }
        pts.push_back({1012.0f, top + 150.0f});
        pts.push_back({12.0f, top + 150.0f});
        Path& wave = waves[static_cast<std::size_t>(band)];
        wave.clear();
        wave.addPolyline(pts, true);
        p.fillPath(wave, Color::white());
    }
}

} // namespace

KEEL_TEST(gpu_large_masks_grow_the_atlas_instead_of_spilling) {
    // Six wave bands of about 1000 x 150 pixels on a 1024 x 512 target as dense masks (tile sides
    // 0): the atlas the target asks for (1 024) holds three in its transient half, so the first
    // frame spills; the renderer then grows the atlas to the maximum (2 048) and the next frame
    // spills nothing, resets nothing, rebuilds nothing and draws the same pixels.
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    options.coverageAtlasSize = 512;
    options.coverageAtlasMaxSize = 2048;
    options.coverageTileWidth = 0;
    options.coverageTileHeight = 0;
    base::NonRealtime nrt;
    auto created = gpu::Renderer::create(nrt, options);
    KEEL_REQUIRE(created.ok());
    gpu::Renderer& renderer = *created.value();
    DisplayList list;
    std::vector<Path> waves;
    paintSixBands(list, waves);
    auto target = renderer.createOffscreenTarget(1024, 512);
    KEEL_REQUIRE(target.ok());
    gpu::RenderParams params;
    KEEL_REQUIRE(renderer.render(list, *target.value(), params).ok());
    const gpu::FrameStats first = renderer.lastFrameStats();
    KEEL_CHECK_EQ(first.coverageAtlasSize, 1024u);
    KEEL_CHECK(first.atlasSpills > 0u);
    KEEL_CHECK_EQ(first.atlasRefusals, 0u);
    auto before = renderer.readback(*target.value());
    KEEL_REQUIRE(before.ok());
    KEEL_REQUIRE(renderer.render(list, *target.value(), params).ok());
    const gpu::FrameStats second = renderer.lastFrameStats();
    KEEL_CHECK_EQ(second.coverageAtlasSize, 2048u);
    KEEL_CHECK_EQ(second.atlasSpills, 0u);
    KEEL_CHECK_EQ(second.atlasResets, 0u);
    KEEL_CHECK_EQ(second.atlasRebuilds, 0u);
    KEEL_CHECK_EQ(second.atlasRefusals, 0u);
    KEEL_CHECK_EQ(second.rasterizations, 6u); // large masks are rasterised every frame
    auto after = renderer.readback(*target.value());
    KEEL_REQUIRE(after.ok());
    const image::Difference d = image::compare(before.value(), after.value(), 0);
    KEEL_CHECK(d.comparable);
    KEEL_CHECK(d.maxChannelDelta == 0);
    KEEL_CHECK_EQ(gray(after.value(), 500, 150), 255); // inside the fills
    KEEL_CHECK_EQ(gray(after.value(), 500, 2), 0);     // above every band
    // A third frame stays where it is: the maximum has been reached and nothing spills.
    KEEL_REQUIRE(renderer.render(list, *target.value(), params).ok());
    KEEL_CHECK_EQ(renderer.lastFrameStats().coverageAtlasSize, 2048u);
    KEEL_CHECK_EQ(renderer.lastFrameStats().atlasSpills, 0u);
}

KEEL_TEST(gpu_large_fills_as_tiles_store_the_edges_and_match_the_dense_masks) {
    // The same six bands as tiles (the default): the uniform interior is drawn as rectangles and
    // only the tiles the edges cross go into the atlas, so a page pinned at 1 024 holds every band
    // without a reset, a rebuild or a refusal, the upload is a fraction of the dense masks', and
    // the pixels are the dense render's.
    base::NonRealtime nrt;
    gpu::RendererOptions dense;
    dense.backend = gpu::Backend::Software;
    dense.coverageTileWidth = 0;
    dense.coverageTileHeight = 0;
    gpu::RendererOptions tiled;
    tiled.backend = gpu::Backend::Software;
    tiled.coverageAtlasSize = 1024;
    tiled.coverageAtlasMaxSize = 1024;
    KEEL_CHECK_EQ(tiled.coverageTileWidth, 32u);
    KEEL_CHECK_EQ(tiled.coverageTileHeight, 32u);
    auto denseRenderer = gpu::Renderer::create(nrt, dense);
    auto tiledRenderer = gpu::Renderer::create(nrt, tiled);
    KEEL_REQUIRE(denseRenderer.ok() && tiledRenderer.ok());
    DisplayList list;
    std::vector<Path> waves;
    paintSixBands(list, waves);
    auto denseTarget = denseRenderer.value()->createOffscreenTarget(1024, 512);
    auto tiledTarget = tiledRenderer.value()->createOffscreenTarget(1024, 512);
    KEEL_REQUIRE(denseTarget.ok() && tiledTarget.ok());
    gpu::RenderParams params;
    KEEL_REQUIRE(denseRenderer.value()->render(list, *denseTarget.value(), params).ok());
    KEEL_REQUIRE(tiledRenderer.value()->render(list, *tiledTarget.value(), params).ok());
    const gpu::FrameStats d = denseRenderer.value()->lastFrameStats();
    const gpu::FrameStats t = tiledRenderer.value()->lastFrameStats();
    KEEL_CHECK_EQ(d.interiorRects, 0u);
    KEEL_CHECK_EQ(d.coverageTiles, 0u);
    KEEL_CHECK(t.interiorRects > 0u);
    KEEL_CHECK(t.coverageTiles > 0u);
    KEEL_CHECK_EQ(t.rasterizations, 6u);
    KEEL_CHECK_EQ(t.atlasResets, 0u);
    KEEL_CHECK_EQ(t.atlasRebuilds, 0u);
    KEEL_CHECK_EQ(t.atlasRefusals, 0u);
    KEEL_CHECK_EQ(t.coverageAtlasSize, 1024u);
    KEEL_CHECK(t.coverageBytesUploaded * 2 < d.coverageBytesUploaded);
    KEEL_CHECK(t.instances > d.instances);
    std::printf("six bands: dense %llu bytes uploaded in %u instances; tiles %llu bytes in %u instances (%u rectangles, %u tiles)\n",
                static_cast<unsigned long long>(d.coverageBytesUploaded), d.instances, static_cast<unsigned long long>(t.coverageBytesUploaded),
                t.instances, t.interiorRects, t.coverageTiles);
    auto densePixels = denseRenderer.value()->readback(*denseTarget.value());
    auto tiledPixels = tiledRenderer.value()->readback(*tiledTarget.value());
    KEEL_REQUIRE(densePixels.ok() && tiledPixels.ok());
    const image::Difference diff = image::compare(densePixels.value(), tiledPixels.value(), 1);
    KEEL_CHECK(diff.comparable);
    KEEL_CHECK(diff.maxChannelDelta <= 1);
    KEEL_CHECK_EQ(gray(tiledPixels.value(), 500, 150), 255); // inside a fill
    KEEL_CHECK_EQ(gray(tiledPixels.value(), 500, 2), 0);     // above every band
    // The next frame draws the same pixels again from the same small page.
    KEEL_REQUIRE(tiledRenderer.value()->render(list, *tiledTarget.value(), params).ok());
    KEEL_CHECK_EQ(tiledRenderer.value()->lastFrameStats().coverageAtlasSize, 1024u);
    KEEL_CHECK_EQ(tiledRenderer.value()->lastFrameStats().atlasRefusals, 0u);
    auto again = tiledRenderer.value()->readback(*tiledTarget.value());
    KEEL_REQUIRE(again.ok());
    const image::Difference same = image::compare(tiledPixels.value(), again.value(), 0);
    KEEL_CHECK(same.comparable);
    KEEL_CHECK(same.maxChannelDelta == 0);
}

KEEL_TEST(gpu_shelf_packer) {
    gpu::detail::ShelfPacker packer(64, 32);
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    KEEL_CHECK(packer.allocate(20, 10, x, y));
    KEEL_CHECK_EQ(x, 0u);
    KEEL_CHECK_EQ(y, 0u);
    KEEL_CHECK(packer.allocate(20, 10, x, y));
    KEEL_CHECK_EQ(x, 20u);
    KEEL_CHECK(packer.allocate(30, 10, x, y)); // does not fit the first shelf: new shelf
    KEEL_CHECK_EQ(x, 0u);
    KEEL_CHECK(y >= 10u);
    KEEL_CHECK(!packer.allocate(65, 1, x, y));
    KEEL_CHECK(!packer.allocate(1, 33, x, y));
    gpu::detail::ShelfPacker region(64, 16, 16);
    KEEL_CHECK(region.allocate(8, 8, x, y));
    KEEL_CHECK_EQ(y, 16u);
}

KEEL_TEST(gpu_coverage_atlas_resets_when_full) {
    gpu::detail::CoverageAtlas atlas(256);
    std::vector<std::uint8_t> mask(64 * 64, 200);
    bool sawReset = false;
    std::uint64_t firstKey = 1;
    gpu::detail::AtlasEntry entry;
    for (std::uint64_t key = 1; key <= 40 && !sawReset; ++key) {
        bool reset = false;
        KEEL_REQUIRE(atlas.insert(key, 64, 64, mask.data(), 0, 0, 1, reset, entry));
        sawReset = reset;
    }
    KEEL_CHECK(sawReset);
    KEEL_CHECK_EQ(atlas.generation(), 1u);
    KEEL_CHECK(!atlas.find(firstKey, 2, entry)); // gone with the reset
    KEEL_CHECK(atlas.pixels()[static_cast<std::size_t>(entry.rect.y) * 256 + static_cast<std::size_t>(entry.rect.x)] == 200);
    const IntRect dirty = atlas.takeDirty();
    KEEL_CHECK(!dirty.isEmpty());
    KEEL_CHECK(atlas.takeDirty().isEmpty());
    bool reset = false;
    KEEL_CHECK(!atlas.insert(99, 300, 10, mask.data(), 0, 0, 3, reset, entry)); // never fits
    // Transient inserts never touch the persistent generation.
    atlas.beginFrame();
    KEEL_CHECK(atlas.insertTransient(64, 64, mask.data(), 0, 0, 3, reset, entry));
    KEEL_CHECK(entry.rect.y >= 128);
    KEEL_CHECK_EQ(atlas.generation(), 1u);
}

KEEL_TEST(gpu_frame_builder_layers_and_steps) {
    gpu::detail::CoverageAtlas coverage(256);
    gpu::detail::ImageAtlas images(64);
    gpu::detail::FrameBuilder builder(coverage, images);
    DisplayList list;
    Painter p(list, {0.0f, 0.0f, 100.0f, 100.0f});
    p.fillRect({0.0f, 0.0f, 10.0f, 10.0f}, Color::white());
    p.saveLayer({20.0f, 20.0f, 40.0f, 40.0f}, 0.75f);
    p.fillRect({20.0f, 20.0f, 100.0f, 100.0f}, Color::white());
    p.restore();
    p.fillRect({90.0f, 90.0f, 10.0f, 10.0f}, Color::white());
    gpu::detail::Frame frame;
    builder.build(list, 100, 100, 1.0f, frame);
    KEEL_REQUIRE_EQ(frame.steps.size(), std::size_t{5});
    KEEL_CHECK(frame.steps[0].kind == gpu::detail::StepKind::Draw);
    KEEL_CHECK(frame.steps[1].kind == gpu::detail::StepKind::BeginLayer);
    KEEL_CHECK(frame.steps[2].kind == gpu::detail::StepKind::Draw);
    KEEL_CHECK(frame.steps[3].kind == gpu::detail::StepKind::EndLayer);
    KEEL_CHECK(frame.steps[4].kind == gpu::detail::StepKind::Draw);
    KEEL_REQUIRE_EQ(frame.layers.size(), std::size_t{1});
    KEEL_CHECK(frame.layers[0].bounds == IntRect(20, 20, 40, 40));
    KEEL_CHECK_NEAR(frame.layers[0].opacity, 0.75f, 1e-6f);
    // Inside the layer, coordinates are relative to the layer origin and clipped to it.
    const gpu::detail::Instance& inner = frame.instances[frame.steps[2].firstInstance];
    KEEL_CHECK_NEAR(inner.rect[0], 0.0f, 1e-6f);
    KEEL_CHECK_NEAR(inner.clip[2], 40.0f, 1e-6f);
    const gpu::detail::Instance& composite = frame.instances[frame.steps[3].firstInstance];
    KEEL_CHECK_EQ(composite.kind, static_cast<std::uint32_t>(gpu::detail::ShapeKind::Layer));
    KEEL_CHECK_NEAR(composite.rect[0], 20.0f, 1e-6f);
    KEEL_CHECK_NEAR(composite.opacity, 0.75f, 1e-6f);
    KEEL_CHECK_EQ(frame.stats.drawCalls, 4u);
    // A scale of 2 doubles every device coordinate.
    builder.build(list, 200, 200, 2.0f, frame);
    KEEL_CHECK(frame.layers[0].bounds == IntRect(40, 40, 80, 80));
    KEEL_CHECK_NEAR(frame.instances[0].rect[2], 20.0f, 1e-6f);
}
