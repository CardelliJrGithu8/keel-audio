// Light, shade and blur on the software backend (docs/VISUAL_SYSTEM.md §2-§3). Every effect is
// checked against a reference computed here on the CPU from first principles, pixel by pixel:
// emission adds instead of covering; soft shapes match a brute-force Gaussian of the exact shape;
// patterns follow their period, angle, weight and seed (the grain bit for bit through a copy of the
// shader's hash); layer effects spread what they should where they should; a backdrop blurs what
// lies beneath it and nothing else; a partial frame that touches an effect takes it whole; nested
// layers keep their own textures.

#include "frame.hpp"

#include <keel/image/image.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/paint/painter.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

struct Rig {
    base::NonRealtime nrt;
    std::unique_ptr<gpu::Renderer> renderer;

    Rig() {
        gpu::RendererOptions options;
        options.backend = gpu::Backend::Software;
        auto created = gpu::Renderer::create(nrt, options);
        if (created.ok()) {
            renderer = std::move(created.value());
        }
    }

    image::Image render(const DisplayList& list, std::uint32_t w, std::uint32_t h, Color clear = Color::black()) {
        auto target = renderer->createOffscreenTarget(w, h);
        if (!target.ok()) {
            return {};
        }
        gpu::RenderParams params;
        params.clearColor = clear;
        if (!renderer->render(list, *target.value(), params).ok()) {
            return {};
        }
        auto pixels = renderer->readback(*target.value());
        return pixels.ok() ? std::move(pixels.value()) : image::Image{};
    }
};

int at(const image::Image& img, int x, int y, int channel) {
    return img.pixel(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y))[channel];
}

using Field = std::vector<double>;

// The exact area of a rounded rectangle (uniform radius) inside each pixel of a w x h grid, by
// 8 x 8 supersampling: the reference every soft shape and effect is measured against.
Field shapeCoverage(int w, int h, Rect r, float radius) {
    Field out(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0.0);
    const auto inside = [&](double x, double y) {
        if (x < r.x || y < r.y || x >= r.right() || y >= r.bottom()) {
            return false;
        }
        const double cx = std::clamp(x, static_cast<double>(r.x + radius), static_cast<double>(r.right() - radius));
        const double cy = std::clamp(y, static_cast<double>(r.y + radius), static_cast<double>(r.bottom() - radius));
        return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= static_cast<double>(radius) * radius;
    };
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int hits = 0;
            for (int j = 0; j < 8; ++j) {
                for (int i = 0; i < 8; ++i) {
                    hits += inside(x + (i + 0.5) / 8.0, y + (j + 0.5) / 8.0) ? 1 : 0;
                }
            }
            out[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] = hits / 64.0;
        }
    }
    return out;
}

// A rounded rectangle's coverage as the renderer anti-aliases a hard one: half a pixel either
// side of the edge by the signed distance from the pixel's centre (ui.hlsl roundedCoverage).
Field distanceCoverage(int w, int h, Rect r, float radius) {
    Field out(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0.0);
    const double hx = r.width * 0.5;
    const double hy = r.height * 0.5;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const double qx = std::abs(x + 0.5 - (r.x + hx)) - hx + radius;
            const double qy = std::abs(y + 0.5 - (r.y + hy)) - hy + radius;
            const double d = std::hypot(std::max(qx, 0.0), std::max(qy, 0.0)) + std::min(std::max(qx, qy), 0.0) - radius;
            out[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] = std::clamp(0.5 - d, 0.0, 1.0);
        }
    }
    return out;
}

// `in` convolved with a sampled Gaussian of `sigma` pixels reaching `reach` sigmas, normalised
// over its taps; beyond the grid is zero, or the nearest edge pixel when `clamp`.
Field gaussian(const Field& in, int w, int h, double sigma, double reach = 4.0, bool clamp = false) {
    const int radius = static_cast<int>(std::ceil(reach * sigma));
    std::vector<double> k(static_cast<std::size_t>(2 * radius + 1));
    double total = 0.0;
    for (int i = -radius; i <= radius; ++i) {
        k[static_cast<std::size_t>(i + radius)] = std::exp(-(i * i) / (2.0 * sigma * sigma));
        total += k[static_cast<std::size_t>(i + radius)];
    }
    for (double& v : k) {
        v /= total;
    }
    const auto sample = [&](const Field& f, int x, int y) {
        if (clamp) {
            x = std::clamp(x, 0, w - 1);
            y = std::clamp(y, 0, h - 1);
        } else if (x < 0 || y < 0 || x >= w || y >= h) {
            return 0.0;
        }
        return f[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)];
    };
    Field across(in.size(), 0.0);
    Field out(in.size(), 0.0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            double s = 0.0;
            for (int i = -radius; i <= radius; ++i) {
                s += k[static_cast<std::size_t>(i + radius)] * sample(in, x + i, y);
            }
            across[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] = s;
        }
    }
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            double s = 0.0;
            for (int i = -radius; i <= radius; ++i) {
                s += k[static_cast<std::size_t>(i + radius)] * sample(across, x, y + i);
            }
            out[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] = s;
        }
    }
    return out;
}

double field(const Field& f, int w, int x, int y) {
    return f[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)];
}

// The shader's lattice hash (ui.hlsl hashCell), copied so the grain can be checked bit for bit.
std::uint32_t hashCell(std::int32_t x, std::int32_t y, std::uint32_t seed) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 0x8da6b343u ^ static_cast<std::uint32_t>(y) * 0xd8163841u ^ seed * 0xcb1ab31fu;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return h;
}

double cellRandom(std::int32_t x, std::int32_t y, std::uint32_t seed) {
    return static_cast<double>(hashCell(x, y, seed) >> 8) / 16777216.0;
}

bool rgbNear(const image::Image& img, int x, int y, int r, int g, int b, int tolerance) {
    return std::abs(at(img, x, y, 0) - r) <= tolerance && std::abs(at(img, x, y, 1) - g) <= tolerance &&
           std::abs(at(img, x, y, 2) - b) <= tolerance;
}

} // namespace

KEEL_TEST(gpu_emission_adds_light_instead_of_covering) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    DisplayList list;
    Painter p(list, {0.0f, 0.0f, 64.0f, 16.0f});
    p.fillRect({0.0f, 0.0f, 64.0f, 16.0f}, Color::gray(0.25f));
    const Color c{0.5f, 0.25f, 0.0f, 1.0f};
    p.fillRect({0.0f, 0.0f, 16.0f, 16.0f}, c);                                      // covers
    p.fillRect({16.0f, 0.0f, 16.0f, 16.0f}, Paint(c).withEmission(1.0f));           // adds
    p.fillRect({32.0f, 0.0f, 16.0f, 16.0f}, Paint(c).withEmission(0.5f));           // half of each
    p.fillRect({48.0f, 0.0f, 16.0f, 16.0f}, Paint(c.withAlpha(0.5f)).withEmission(1.0f)); // half the light
    const image::Image img = rig.render(list, 64, 16);
    KEEL_REQUIRE(!img.empty());
    // The background is 0.25; light adds to it, paint replaces it, and emission 0.5 is the mean of the two.
    KEEL_CHECK(rgbNear(img, 8, 8, 128, 64, 0, 2));
    KEEL_CHECK(rgbNear(img, 24, 8, 191, 128, 64, 2));
    KEEL_CHECK(rgbNear(img, 40, 8, 159, 96, 32, 2));
    KEEL_CHECK(rgbNear(img, 56, 8, 128, 96, 64, 2));
    KEEL_CHECK(!Paint(c).withEmission(1.0f).isOpaque());
    KEEL_CHECK(Paint(c).isOpaque());
}

KEEL_TEST(gpu_soft_rounded_rects_match_a_brute_force_gaussian) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    constexpr int kW = 160;
    constexpr int kH = 140;
    const Rect shape{40.0f, 40.0f, 80.0f, 60.0f};
    constexpr float kRadius = 14.0f;
    {
        // A soft shadow: the exact shape convolved with the Gaussian, at every pixel.
        DisplayList list;
        Painter p(list, {0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)});
        SoftShape soft;
        soft.sigma = 6.0f;
        p.fillSoftRoundedRect({shape, kRadius}, soft, Color::white());
        const image::Image img = rig.render(list, kW, kH);
        KEEL_REQUIRE(!img.empty());
        const Field reference = gaussian(shapeCoverage(kW, kH, shape, kRadius), kW, kH, 6.0);
        int worst = 0;
        for (int y = 0; y < kH; ++y) {
            for (int x = 0; x < kW; ++x) {
                const int expected = static_cast<int>(std::lround(255.0 * field(reference, kW, x, y)));
                worst = std::max(worst, std::abs(at(img, x, y, 0) - expected));
            }
        }
        std::printf("    soft shadow: worst difference from the brute-force Gaussian %d/255\n", worst);
        KEEL_CHECK(worst <= 3);
        KEEL_CHECK_EQ(at(img, 80, 70, 0), 255); // deep inside
        KEEL_CHECK_EQ(at(img, 2, 2, 0), 0);     // beyond three sigma
    }
    {
        // Inset: a well lit from the top left, its shade where the displaced hole's blur is not.
        DisplayList list;
        Painter p(list, {0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)});
        SoftShape well;
        well.sigma = 4.0f;
        well.offset = {3.0f, 3.0f};
        well.inset = true;
        p.fillSoftRoundedRect({shape, kRadius}, well, Color::white());
        const image::Image img = rig.render(list, kW, kH);
        KEEL_REQUIRE(!img.empty());
        // The well's own edge is the renderer's hard rounded rectangle, anti-aliased by its signed
        // distance as every rounded rectangle is; that model is reproduced here, so the comparison
        // measures the blur alone.
        const Field outer = distanceCoverage(kW, kH, shape, kRadius);
        const Field hole = gaussian(shapeCoverage(kW, kH, shape.translated(3.0f, 3.0f), kRadius), kW, kH, 4.0);
        int worst = 0;
        for (int y = 0; y < kH; ++y) {
            for (int x = 0; x < kW; ++x) {
                const double v = field(outer, kW, x, y) * (1.0 - field(hole, kW, x, y));
                worst = std::max(worst, std::abs(at(img, x, y, 0) - static_cast<int>(std::lround(255.0 * v))));
            }
        }
        std::printf("    inset shade: worst difference from the brute-force Gaussian %d/255\n", worst);
        KEEL_CHECK(worst <= 3);
        KEEL_CHECK(at(img, 42, 70, 0) > 60);  // the lit side's edge carries the shade
        KEEL_CHECK(at(img, 110, 70, 0) < 6);  // the far side is clear of it
    }
}

KEEL_TEST(gpu_patterns_follow_period_angle_weight_and_seed) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    const auto draw = [&](const Pattern& pattern, Color first = Color::white()) {
        DisplayList list;
        Painter p(list, {0.0f, 0.0f, 64.0f, 64.0f});
        p.fillRect({0.0f, 0.0f, 64.0f, 64.0f}, Paint::patterned(first, pattern));
        return rig.render(list, 64, 64);
    };
    Pattern stripes;
    stripes.kind = PatternKind::Stripes;
    stripes.other = Color::black();
    stripes.period = 8.0f;
    stripes.weight = 0.5f;
    {
        // Bands 8 apart, the first four rows of each in the first colour.
        const image::Image img = draw(stripes);
        KEEL_REQUIRE(!img.empty());
        int wrong = 0;
        for (int y = 0; y < 64; ++y) {
            wrong += std::abs(at(img, 10, y, 0) - ((y % 8) < 4 ? 255 : 0)) > 1 ? 1 : 0;
        }
        KEEL_CHECK_EQ(wrong, 0);
    }
    {
        // A quarter turn stands them up: the first colour in the last four columns of each period.
        Pattern turned = stripes;
        turned.angle = std::numbers::pi_v<float> * 0.5f;
        const image::Image img = draw(turned);
        int wrong = 0;
        for (int x = 0; x < 64; ++x) {
            wrong += std::abs(at(img, x, 10, 0) - ((x % 8) >= 4 ? 255 : 0)) > 1 ? 1 : 0;
        }
        KEEL_CHECK_EQ(wrong, 0);
    }
    {
        // Weight is the first colour's share of each period.
        Pattern thin = stripes;
        thin.weight = 0.25f;
        const image::Image img = draw(thin);
        int wrong = 0;
        for (int y = 0; y < 64; ++y) {
            wrong += std::abs(at(img, 10, y, 0) - ((y % 8) < 2 ? 255 : 0)) > 1 ? 1 : 0;
        }
        KEEL_CHECK_EQ(wrong, 0);
    }
    {
        // Discs 8 across every 16: full at a lattice point, empty between, anti-aliased at the rim.
        Pattern dots;
        dots.kind = PatternKind::Dots;
        dots.other = Color::black();
        dots.period = 16.0f;
        dots.weight = 0.5f;
        const image::Image img = draw(dots);
        KEEL_CHECK_EQ(at(img, 16, 16, 0), 255);
        KEEL_CHECK_EQ(at(img, 24, 24, 0), 0);
        // Pixel (19, 16) has its centre 3.54 px from the lattice point: 0.96 of it inside the 4-px rim.
        KEEL_CHECK(std::abs(at(img, 19, 16, 0) - 246) <= 3);
    }
    {
        // Squares of the period, the first colour where column and row differ in parity.
        Pattern checker;
        checker.kind = PatternKind::Checker;
        checker.other = Color::black();
        checker.period = 10.0f;
        const image::Image img = draw(checker);
        KEEL_CHECK_EQ(at(img, 2, 2, 0), 0);
        KEEL_CHECK_EQ(at(img, 12, 2, 0), 255);
        KEEL_CHECK_EQ(at(img, 2, 12, 0), 255);
        KEEL_CHECK_EQ(at(img, 12, 12, 0), 0);
    }
    {
        // Grain: each one-pixel cell mixes the two colours by the shader's hash of cell and seed.
        Pattern grain;
        grain.kind = PatternKind::Grain;
        grain.other = Color::black();
        grain.period = 1.0f;
        grain.seed = 7;
        const image::Image img = draw(grain);
        int wrong = 0;
        for (int y = 0; y < 64; ++y) {
            for (int x = 0; x < 64; ++x) {
                const int expected = static_cast<int>(std::lround(255.0 * cellRandom(x, y, 7)));
                wrong += std::abs(at(img, x, y, 0) - expected) > 1 ? 1 : 0;
            }
        }
        KEEL_CHECK_EQ(wrong, 0);
        grain.seed = 8;
        const image::Image other = draw(grain);
        int same = 0;
        for (int x = 0; x < 64; ++x) {
            same += at(img, x, 5, 0) == at(other, x, 5, 0) ? 1 : 0;
        }
        KEEL_CHECK(same < 8); // another seed is another field
    }
    {
        // Noise, cells and brushed metal: deterministic, between their two colours, and not flat.
        for (const PatternKind kind : {PatternKind::Noise, PatternKind::Cells, PatternKind::Brushed}) {
            Pattern pattern;
            pattern.kind = kind;
            pattern.other = Color::black();
            pattern.period = 12.0f;
            pattern.weight = 0.3f;
            pattern.seed = 3;
            const image::Image a = draw(pattern);
            const image::Image b = draw(pattern);
            int differ = 0;
            int lo = 255;
            int hi = 0;
            for (int y = 0; y < 64; ++y) {
                for (int x = 0; x < 64; ++x) {
                    differ += at(a, x, y, 0) != at(b, x, y, 0) ? 1 : 0;
                    lo = std::min(lo, at(a, x, y, 0));
                    hi = std::max(hi, at(a, x, y, 0));
                }
            }
            KEEL_CHECK_EQ(differ, 0);
            KEEL_CHECK(hi - lo > 64);
        }
    }
}

namespace {

// The worst difference between a channel of `img` and 255 * `expected`, over the pixels `where`
// picks.
template <class Where>
int worstDifference(const image::Image& img, int w, int h, int channel, const Field& expected, Where where) {
    int worst = 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (where(x, y)) {
                const int e = static_cast<int>(std::lround(255.0 * std::clamp(field(expected, w, x, y), 0.0, 1.0)));
                worst = std::max(worst, std::abs(at(img, x, y, channel) - e));
            }
        }
    }
    return worst;
}

} // namespace

KEEL_TEST(gpu_layer_glow_shadow_and_blur_spread_what_they_should) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    constexpr int kW = 128;
    constexpr int kH = 128;
    const Rect square{54.0f, 54.0f, 20.0f, 20.0f};
    const auto outside = [&](int x, int y) { return !square.contains({x + 0.5f, y + 0.5f}); };
    {
        // A red glow around a white square: light beyond the square as its blur, the square itself white.
        DisplayList list;
        Painter p(list, {0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)});
        p.saveLayer(square, 1.0f, LayerEffect::glow(4.0f, Color{1.0f, 0.0f, 0.0f, 1.0f}));
        p.fillRect(square, Color::white());
        p.restore();
        const image::Image img = rig.render(list, kW, kH);
        KEEL_REQUIRE(!img.empty());
        const Field halo = gaussian(shapeCoverage(kW, kH, square, 0.0f), kW, kH, 4.0, 3.0);
        const int worst = worstDifference(img, kW, kH, 0, halo, outside);
        std::printf("    glow: worst difference from the reference halo %d/255\n", worst);
        KEEL_CHECK(worst <= 3);
        KEEL_CHECK(at(img, 78, 64, 0) > 20);                 // 4 px beyond the edge: light
        KEEL_CHECK_EQ(at(img, 78, 64, 1), 0);                // and only red light
        KEEL_CHECK(rgbNear(img, 64, 64, 255, 255, 255, 1));  // the square itself, over its glow
    }
    {
        // A black shadow six pixels down and right, on white: the displaced square's blur, not the square's.
        DisplayList list;
        Painter p(list, {0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)});
        p.fillRect({0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)}, Color::white());
        p.saveLayer(square, 1.0f, LayerEffect::shadow(3.0f, {6.0f, 6.0f}, Color::black()));
        p.fillRect(square, Color{0.0f, 0.0f, 1.0f, 1.0f});
        p.restore();
        const image::Image img = rig.render(list, kW, kH);
        KEEL_REQUIRE(!img.empty());
        Field lit = gaussian(shapeCoverage(kW, kH, square.translated(6.0f, 6.0f), 0.0f), kW, kH, 3.0, 3.0);
        for (double& v : lit) {
            v = 1.0 - v;
        }
        const int worst = worstDifference(img, kW, kH, 0, lit, outside);
        std::printf("    shadow: worst difference from the reference %d/255\n", worst);
        KEEL_CHECK(worst <= 3);
        KEEL_CHECK(at(img, 77, 77, 0) < 128);               // under the displaced corner: dark
        KEEL_CHECK_EQ(at(img, 50, 50, 0), 255);             // the side it moved away from: untouched
        KEEL_CHECK(rgbNear(img, 64, 64, 0, 0, 255, 1));     // the content, over its shadow
    }
    {
        // Blur replaces the content with its blur, and conserves its light.
        DisplayList list;
        Painter p(list, {0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)});
        p.saveLayer(square, 1.0f, LayerEffect::blur(5.0f));
        p.fillRect(square, Color::white());
        p.restore();
        const image::Image img = rig.render(list, kW, kH);
        KEEL_REQUIRE(!img.empty());
        const Field reference = gaussian(shapeCoverage(kW, kH, square, 0.0f), kW, kH, 5.0, 3.0);
        const int worst = worstDifference(img, kW, kH, 0, reference, [](int, int) { return true; });
        double light = 0.0;
        for (int y = 0; y < kH; ++y) {
            for (int x = 0; x < kW; ++x) {
                light += at(img, x, y, 0) / 255.0;
            }
        }
        std::printf("    blur: worst difference %d/255, light %.1f of 400\n", worst, light);
        KEEL_CHECK(worst <= 3);
        KEEL_CHECK(std::abs(light - 400.0) < 8.0);
        KEEL_CHECK(at(img, 54, 54, 0) < 128); // the corner is soft
    }
    {
        // A wide glow is taken at a quarter of the size and still lands where the full-size one would.
        // The square's sides (21 and 17) leave a layer whose sides are no multiple of four, so the
        // reduced texture is rounded up and its mapping back is tested, not assumed.
        constexpr int kBig = 256;
        const Rect small{118.0f, 118.0f, 21.0f, 17.0f};
        DisplayList list;
        Painter p(list, {0.0f, 0.0f, static_cast<float>(kBig), static_cast<float>(kBig)});
        p.saveLayer(small, 1.0f, LayerEffect::glow(20.0f, Color{0.0f, 1.0f, 0.0f, 1.0f}, 4.0f));
        p.fillRect(small, Color::white());
        p.restore();
        const image::Image img = rig.render(list, kBig, kBig);
        KEEL_REQUIRE(!img.empty());
        Field halo = gaussian(shapeCoverage(kBig, kBig, small, 0.0f), kBig, kBig, 20.0, 3.0);
        for (double& v : halo) {
            v = std::min(v * 4.0, 1.0);
        }
        const int worst = worstDifference(img, kBig, kBig, 1, halo, [&](int x, int y) { return !small.contains({x + 0.5f, y + 0.5f}); });
        std::printf("    wide glow (reduced 4x): worst difference %d/255\n", worst);
        KEEL_CHECK(worst <= 5);
        KEEL_CHECK(at(img, 128, 128 - 10 - 40, 1) > 4); // 40 px beyond the edge, still lit
        KEEL_CHECK_EQ(rig.renderer->lastFrameStats().layers, 1u);
    }
}

KEEL_TEST(gpu_pixelate_and_chromatic_rework_the_content_in_place) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    {
        // Every 8 x 8 block shows one colour: the mean of its content.
        DisplayList list;
        Painter p(list, {0.0f, 0.0f, 64.0f, 64.0f});
        p.saveLayer({0.0f, 0.0f, 64.0f, 64.0f}, 1.0f, LayerEffect::pixelate(8.0f));
        p.fillCircle({32.0f, 32.0f}, 20.0f, Color::white());
        p.restore();
        const image::Image img = rig.render(list, 64, 64);
        KEEL_REQUIRE(!img.empty());
        int uneven = 0;
        for (int by = 0; by < 8; ++by) {
            for (int bx = 0; bx < 8; ++bx) {
                const int first = at(img, bx * 8, by * 8, 0);
                for (int y = 0; y < 8; ++y) {
                    for (int x = 0; x < 8; ++x) {
                        uneven += at(img, bx * 8 + x, by * 8 + y, 0) != first ? 1 : 0;
                    }
                }
            }
        }
        KEEL_CHECK_EQ(uneven, 0);
        KEEL_CHECK_EQ(at(img, 32, 32, 0), 255); // a block inside the disc
        KEEL_CHECK_EQ(at(img, 2, 2, 0), 0);     // one outside it
    }
    {
        // Red is taken three pixels ahead and blue three behind: fringes either side of a white bar.
        DisplayList list;
        Painter p(list, {0.0f, 0.0f, 64.0f, 16.0f});
        p.saveLayer({20.0f, 0.0f, 24.0f, 16.0f}, 1.0f, LayerEffect::chromatic(3.0f));
        p.fillRect({30.0f, 0.0f, 4.0f, 16.0f}, Color::white());
        p.restore();
        const image::Image img = rig.render(list, 64, 16);
        KEEL_REQUIRE(!img.empty());
        KEEL_CHECK(rgbNear(img, 28, 8, 255, 0, 0, 1));
        KEEL_CHECK(rgbNear(img, 30, 8, 255, 255, 0, 1));
        KEEL_CHECK(rgbNear(img, 31, 8, 0, 255, 0, 1));
        KEEL_CHECK(rgbNear(img, 33, 8, 0, 255, 255, 1));
        KEEL_CHECK(rgbNear(img, 35, 8, 0, 0, 255, 1));
    }
}

KEEL_TEST(gpu_a_colour_vision_layer_shows_each_pixel_as_the_model_sees_it) {
    // Every pixel of a layer seen with a dichromacy is what seenWith makes of the same pixel drawn
    // plainly (docs/VISUAL_SYSTEM.md §13): the 216 colours of a 6-step cube and a gradient, for each
    // of the three. The renderer and the model share their numbers (visionTransform).
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    constexpr int kW = 96;
    constexpr int kH = 112;
    const Rect bounds{0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)};
    const auto paintSwatches = [](Painter& p) {
        for (int i = 0; i < 216; ++i) {
            const Color c{static_cast<float>(i % 6) / 5.0f, static_cast<float>((i / 6) % 6) / 5.0f, static_cast<float>(i / 36) / 5.0f, 1.0f};
            p.fillRect({static_cast<float>((i % 12) * 8), static_cast<float>((i / 12) * 5), 8.0f, 5.0f}, c);
        }
        p.fillRect({0.0f, 90.0f, 96.0f, 22.0f},
                   Paint::linear({0.0f, 0.0f}, {96.0f, 0.0f}, {{0.0f, Color{1.0f, 0.1f, 0.0f, 1.0f}}, {1.0f, Color{0.0f, 0.4f, 1.0f, 1.0f}}}));
    };
    DisplayList plainList;
    {
        Painter p(plainList, bounds);
        paintSwatches(p);
    }
    const image::Image plain = rig.render(plainList, kW, kH);
    KEEL_REQUIRE(!plain.empty());
    for (const ColorVision vision : {ColorVision::Protanopia, ColorVision::Deuteranopia, ColorVision::Tritanopia}) {
        DisplayList list;
        Painter p(list, bounds);
        p.saveLayer(bounds, 1.0f, LayerEffect::colorVision(vision));
        paintSwatches(p);
        p.restore();
        const image::Image img = rig.render(list, kW, kH);
        KEEL_REQUIRE(!img.empty());
        int worst = 0;
        int changed = 0;
        for (int y = 0; y < kH; ++y) {
            for (int x = 0; x < kW; ++x) {
                const Color drawn = Color::rgba8(static_cast<std::uint8_t>(at(plain, x, y, 0)), static_cast<std::uint8_t>(at(plain, x, y, 1)),
                                                 static_cast<std::uint8_t>(at(plain, x, y, 2)));
                const std::uint32_t expected = seenWith(drawn, vision).toRgba8();
                bool moved = false;
                for (int c = 0; c < 3; ++c) {
                    const int e = static_cast<int>((expected >> (24 - 8 * c)) & 0xffu);
                    worst = std::max(worst, std::abs(at(img, x, y, c) - e));
                    moved = moved || at(img, x, y, c) != at(plain, x, y, c);
                }
                changed += moved ? 1 : 0;
                KEEL_CHECK_EQ(at(img, x, y, 3), 255);
            }
        }
        std::printf("    %s: worst difference from the model %d/255; %d of %d pixels changed\n", std::string(colorVisionName(vision)).c_str(), worst,
                    changed, kW * kH);
        KEEL_CHECK(worst <= 1);
        KEEL_CHECK(changed > kW * kH * 3 / 4);
    }
    {
        // Each pixel depends on that pixel alone, so a partial frame inside the layer redraws its
        // region and nothing more, and matches a whole frame.
        const Rect swatch{40.0f, 40.0f, 8.0f, 5.0f};
        const auto scene = [&](DisplayList& list, bool recoloured) {
            list.clear();
            Painter p(list, bounds);
            p.saveLayer(bounds, 1.0f, LayerEffect::colorVision(ColorVision::Deuteranopia));
            paintSwatches(p);
            if (recoloured) {
                // No channel on a half step: 0.9 is 229.5 of 255, and the software rasteriser rounds
                // a tie one way in a whole frame and the other in a partial one.
                p.fillRect(swatch, Color{0.86f, 0.22f, 0.58f, 1.0f});
            }
            p.restore();
        };
        DisplayList before;
        DisplayList after;
        scene(before, false);
        scene(after, true);
        const image::Image whole = rig.render(after, kW, kH);
        KEEL_REQUIRE(!whole.empty());
        auto target = rig.renderer->createOffscreenTarget(kW, kH);
        KEEL_REQUIRE(target.ok());
        gpu::RenderParams params;
        KEEL_REQUIRE(rig.renderer->render(before, *target.value(), params).ok());
        params.region = swatch;
        KEEL_REQUIRE(rig.renderer->render(after, *target.value(), params).ok());
        const IntRect drawn = rig.renderer->lastFrameStats().region;
        std::printf("    region 40,40 8x5 inside a deuteranopia layer was drawn as %d,%d %dx%d\n", drawn.x, drawn.y, drawn.width, drawn.height);
        KEEL_CHECK(drawn.width <= 10 && drawn.height <= 7);
        auto pixels = rig.renderer->readback(*target.value());
        KEEL_REQUIRE(pixels.ok());
        int worst = 0;
        int wx = -1;
        int wy = -1;
        for (int y = 0; y < kH; ++y) {
            for (int x = 0; x < kW; ++x) {
                for (int c = 0; c < 3; ++c) {
                    const int d = std::abs(at(pixels.value(), x, y, c) - at(whole, x, y, c));
                    if (d > worst) {
                        worst = d;
                        wx = x;
                        wy = y;
                    }
                }
            }
        }
        std::printf("    the partial frame against a whole one: worst difference %d/255\n", worst);
        if (wx >= 0) {
            std::printf("      at %d,%d: partial %d,%d,%d, whole %d,%d,%d\n", wx, wy, at(pixels.value(), wx, wy, 0), at(pixels.value(), wx, wy, 1),
                        at(pixels.value(), wx, wy, 2), at(whole, wx, wy, 0), at(whole, wx, wy, 1), at(whole, wx, wy, 2));
        }
        KEEL_CHECK_EQ(worst, 0);
        const IntRect full{0, 0, kW, kH};
        KEEL_CHECK(gpu::detail::FrameBuilder::expandRegion(after, 1.0f, IntRect{40, 40, 8, 5}, full) == (IntRect{40, 40, 8, 5}));
    }
}

KEEL_TEST(gpu_backdrops_blur_what_lies_beneath_inside_their_shape) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    constexpr int kW = 128;
    constexpr int kH = 96;
    const RoundedRect glass{{24.0f, 24.0f, 80.0f, 48.0f}, 10.0f};
    Pattern bars;
    bars.kind = PatternKind::Stripes;
    bars.other = Color::black();
    bars.period = 8.0f;
    bars.angle = std::numbers::pi_v<float> * 0.5f; // white in the last four columns of every eight
    {
        DisplayList list;
        Painter p(list, {0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)});
        p.fillRect({0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)}, Paint::patterned(Color::white(), bars));
        p.fillBackdrop(glass, Backdrop{6.0f, 1.0f, 1.0f});
        const image::Image img = rig.render(list, kW, kH);
        KEEL_REQUIRE(!img.empty());
        Field beneath(static_cast<std::size_t>(kW * kH), 0.0);
        for (int y = 0; y < kH; ++y) {
            for (int x = 0; x < kW; ++x) {
                beneath[static_cast<std::size_t>(y * kW + x)] = (x % 8) >= 4 ? 1.0 : 0.0;
            }
        }
        const Field blurred = gaussian(beneath, kW, kH, 6.0, 3.0, true);
        const Rect core = glass.rect.inset(10.0f, 10.0f); // clear of the rounded corners' anti-aliasing
        const int worst = worstDifference(img, kW, kH, 0, blurred, [&](int x, int y) { return core.contains({x + 0.5f, y + 0.5f}); });
        std::printf("    backdrop: worst difference from the blurred bars inside the glass %d/255\n", worst);
        KEEL_CHECK(worst <= 3);
        KEEL_CHECK(std::abs(at(img, 64, 48, 0) - 128) <= 3); // the bars become their mean
        KEEL_CHECK_EQ(at(img, 10, 48, 0), 0);                // outside the glass they are untouched
        KEEL_CHECK_EQ(at(img, 13, 48, 0), 255);
        KEEL_CHECK_EQ(at(img, 25, 25, 0), 0); // the rounded corner is not glass
    }
    {
        // Saturation 0 turns what lies beneath grey: red becomes its luma.
        DisplayList list;
        Painter p(list, {0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)});
        p.fillRect({0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)}, Color{1.0f, 0.0f, 0.0f, 1.0f});
        p.fillBackdrop(glass, Backdrop{4.0f, 0.0f, 1.0f});
        const image::Image img = rig.render(list, kW, kH);
        KEEL_REQUIRE(!img.empty());
        KEEL_CHECK(rgbNear(img, 64, 48, 54, 54, 54, 2));
        KEEL_CHECK(rgbNear(img, 4, 4, 255, 0, 0, 0));
    }
}

KEEL_TEST(gpu_partial_frames_take_whole_every_effect_they_touch) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    constexpr std::uint32_t kW = 160;
    constexpr std::uint32_t kH = 96;
    const Rect bounds{0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)};
    const Rect lamp{30.0f, 38.0f, 20.0f, 20.0f};
    const RoundedRect glass{{96.0f, 24.0f, 48.0f, 48.0f}, 8.0f};
    const auto paintScene = [&](DisplayList& list, bool effects) {
        list.clear();
        Painter p(list, bounds);
        Pattern checks;
        checks.kind = PatternKind::Checker;
        checks.other = Color::gray(0.2f);
        checks.period = 6.0f;
        p.fillRect(bounds, Paint::patterned(Color::gray(0.6f), checks));
        if (effects) {
            p.saveLayer(lamp, 1.0f, LayerEffect::glow(6.0f, Color{0.0f, 1.0f, 1.0f, 1.0f}, 2.0f));
            p.fillRect(lamp, Color::white());
            p.restore();
            p.fillBackdrop(glass, Backdrop{8.0f, 1.0f, 1.0f});
        }
    };
    DisplayList before;
    DisplayList after;
    paintScene(before, false);
    paintScene(after, true);
    const image::Image whole = rig.render(after, kW, kH);
    KEEL_REQUIRE(!whole.empty());

    auto target = rig.renderer->createOffscreenTarget(kW, kH);
    KEEL_REQUIRE(target.ok());
    gpu::RenderParams params;
    KEEL_REQUIRE(rig.renderer->render(before, *target.value(), params).ok());
    // Two tiny regions, one in the glow's halo and one in the band the backdrop reads beyond its
    // shape. Each must pull its whole effect into the frame, or the frame shows seams.
    for (const Rect region : {Rect{56.0f, 46.0f, 4.0f, 4.0f}, Rect{90.0f, 46.0f, 3.0f, 3.0f}}) {
        params.region = region;
        KEEL_REQUIRE(rig.renderer->render(after, *target.value(), params).ok());
        const IntRect drawn = rig.renderer->lastFrameStats().region;
        std::printf("    region %.0f,%.0f %.0fx%.0f was drawn as %d,%d %dx%d\n", region.x, region.y, region.width, region.height,
                    drawn.x, drawn.y, drawn.width, drawn.height);
        KEEL_CHECK(drawn.width > 30 && drawn.height > 30);
    }
    auto pixels = rig.renderer->readback(*target.value());
    KEEL_REQUIRE(pixels.ok());
    const image::Image& partial = pixels.value();
    int worst = 0;
    for (int y = 0; y < static_cast<int>(kH); ++y) {
        for (int x = 0; x < static_cast<int>(kW); ++x) {
            for (int c = 0; c < 3; ++c) {
                worst = std::max(worst, std::abs(at(partial, x, y, c) - at(whole, x, y, c)));
            }
        }
    }
    std::printf("    two partial frames against one whole frame: worst difference %d/255\n", worst);
    KEEL_CHECK(worst <= 1);

    // The region test alone, on the builder: a region clear of every effect stays as it was.
    const IntRect full{0, 0, static_cast<std::int32_t>(kW), static_cast<std::int32_t>(kH)};
    const IntRect clear{2, 2, 4, 4};
    KEEL_CHECK(gpu::detail::FrameBuilder::expandRegion(after, 1.0f, clear, full) == clear);
    const IntRect touched = gpu::detail::FrameBuilder::expandRegion(after, 1.0f, IntRect{56, 46, 4, 4}, full);
    KEEL_CHECK(touched.x <= 12 && touched.right() >= 68); // the lamp's layer grown by three sigma
}

KEEL_TEST(gpu_nested_layers_and_effects_keep_their_own_textures) {
    // A fresh renderer's pool grows while the outer layers are still being drawn: each must keep
    // its own texture to the end (the pool once held them by value, and growing it moved them).
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    DisplayList list;
    Painter p(list, {0.0f, 0.0f, 64.0f, 64.0f});
    p.saveLayer({0.0f, 0.0f, 64.0f, 64.0f}, 1.0f);
    p.fillRect({0.0f, 0.0f, 64.0f, 64.0f}, Color{1.0f, 0.0f, 0.0f, 1.0f});
    p.saveLayer({8.0f, 8.0f, 40.0f, 40.0f}, 1.0f);
    p.fillRect({8.0f, 8.0f, 40.0f, 40.0f}, Color{0.0f, 1.0f, 0.0f, 1.0f});
    p.saveLayer({20.0f, 20.0f, 12.0f, 12.0f}, 1.0f, LayerEffect::glow(2.0f));
    p.fillRect({20.0f, 20.0f, 12.0f, 12.0f}, Color{0.0f, 0.0f, 1.0f, 1.0f});
    p.restore();
    p.restore();
    p.restore();
    for (int pass = 0; pass < 2; ++pass) {
        const image::Image img = rig.render(list, 64, 64);
        KEEL_REQUIRE(!img.empty());
        KEEL_CHECK(rgbNear(img, 3, 3, 255, 0, 0, 1));
        KEEL_CHECK(rgbNear(img, 10, 10, 0, 255, 0, 1));
        KEEL_CHECK(rgbNear(img, 26, 26, 0, 0, 255, 1));
        KEEL_CHECK(at(img, 18, 26, 2) > 40); // the blue bloom reaches the green around it
        KEEL_CHECK_EQ(at(img, 18, 26, 1), 255);
    }
}

namespace {

// The area of any shape inside each pixel, by 8 x 8 supersampling of `inside`.
template <class Inside>
Field coverageOf(int w, int h, Inside inside) {
    Field out(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0.0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int hits = 0;
            for (int j = 0; j < 8; ++j) {
                for (int i = 0; i < 8; ++i) {
                    hits += inside(x + (i + 0.5) / 8.0, y + (j + 0.5) / 8.0) ? 1 : 0;
                }
            }
            out[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] = hits / 64.0;
        }
    }
    return out;
}

} // namespace

KEEL_TEST(gpu_soft_lines_and_arcs_match_a_brute_force_gaussian) {
    Rig rig;
    KEEL_REQUIRE(rig.renderer != nullptr);
    constexpr int kW = 160;
    constexpr int kH = 140;
    const auto render = [&](auto draw) {
        DisplayList list;
        Painter p(list, {0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)});
        draw(p);
        return rig.render(list, kW, kH);
    };
    const auto all = [](int, int) { return true; };
    {
        // A diagonal stroke with flat ends is a rotated rectangle: its blur is exact.
        const Point a{30.0f, 30.0f};
        const Point b{130.0f, 100.0f};
        SoftStroke stroke;
        stroke.width = 6.0f;
        stroke.sigma = 3.0f;
        stroke.cap = LineCap::Butt;
        const image::Image img = render([&](Painter& p) { p.fillSoftLine(a, b, stroke, Color::white()); });
        KEEL_REQUIRE(!img.empty());
        const double len = std::hypot(b.x - a.x, b.y - a.y);
        const double dx = (b.x - a.x) / len;
        const double dy = (b.y - a.y) / len;
        const Field reference = gaussian(coverageOf(kW, kH, [&](double x, double y) {
                                             const double u = (x - a.x) * dx + (y - a.y) * dy;
                                             const double v = -(x - a.x) * dy + (y - a.y) * dx;
                                             return u >= 0.0 && u <= len && std::abs(v) <= 3.0;
                                         }),
                                         kW, kH, 3.0);
        const int worst = worstDifference(img, kW, kH, 0, reference, all);
        std::printf("    soft line, flat ends: worst difference %d/255\n", worst);
        KEEL_CHECK(worst <= 3);
    }
    {
        // Round ends: exact along the body; each end carries a round cap's area as a flat extension,
        // within a few levels of a true half-disc once the blur is near the half width (here 3 of 4).
        const Point a{40.0f, 70.0f};
        const Point b{120.0f, 70.0f};
        SoftStroke stroke;
        stroke.width = 8.0f;
        stroke.sigma = 3.0f;
        const image::Image img = render([&](Painter& p) { p.fillSoftLine(a, b, stroke, Color::white()); });
        const Field reference = gaussian(coverageOf(kW, kH, [&](double x, double y) {
                                             const double u = std::clamp(x, 40.0, 120.0);
                                             return (x - u) * (x - u) + (y - 70.0) * (y - 70.0) <= 16.0;
                                         }),
                                         kW, kH, 3.0);
        const int body = worstDifference(img, kW, kH, 0, reference, [](int x, int) { return x >= 53 && x <= 107; });
        const int ends = worstDifference(img, kW, kH, 0, reference, all);
        std::printf("    soft line, round ends: body %d/255, ends %d/255\n", body, ends);
        KEEL_CHECK(body <= 3);
        KEEL_CHECK(ends <= 10);
    }
    {
        // A knob's value arc: three quarters of a turn from the lower left, flat ends.
        const Point c{80.0f, 70.0f};
        constexpr double kR = 40.0;
        constexpr double kStart = std::numbers::pi * 0.75;
        constexpr double kSweep = std::numbers::pi * 1.5;
        SoftStroke stroke;
        stroke.width = 4.0f;
        stroke.sigma = 3.0f;
        stroke.cap = LineCap::Butt;
        const image::Image img = render([&](Painter& p) {
            p.fillSoftArc(c, static_cast<float>(kR), static_cast<float>(kStart), static_cast<float>(kSweep), stroke, Color::white());
        });
        const Field reference = gaussian(coverageOf(kW, kH, [&](double x, double y) {
                                             const double r = std::hypot(x - c.x, y - c.y);
                                             double angle = std::atan2(y - c.y, x - c.x) - kStart;
                                             angle -= 2.0 * std::numbers::pi * std::floor(angle / (2.0 * std::numbers::pi));
                                             return std::abs(r - kR) <= 2.0 && angle <= kSweep;
                                         }),
                                         kW, kH, 3.0);
        const int worst = worstDifference(img, kW, kH, 0, reference, all);
        std::printf("    soft arc: worst difference %d/255\n", worst);
        KEEL_CHECK(worst <= 4);
        KEEL_CHECK_EQ(at(img, 80, 110, 0), 0); // the gap at the bottom is dark
    }
    {
        // A whole ring, as light: it adds to what is below.
        const Point c{80.0f, 70.0f};
        SoftStroke stroke;
        stroke.width = 2.0f;
        stroke.sigma = 4.0f;
        const image::Image img = render([&](Painter& p) {
            p.fillRect({0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)}, Color::gray(0.25f));
            p.fillSoftArc(c, 30.0f, 0.0f, 2.0f * std::numbers::pi_v<float>, stroke, Paint(Color{0.0f, 1.0f, 0.0f, 1.0f}).withEmission(1.0f));
        });
        const Field reference = gaussian(coverageOf(kW, kH, [&](double x, double y) {
                                             return std::abs(std::hypot(x - c.x, y - c.y) - 30.0) <= 1.0;
                                         }),
                                         kW, kH, 4.0);
        Field lit = reference;
        for (double& v : lit) {
            v = std::min(0.25 + v, 1.0); // light added to the grey beneath
        }
        const int worst = worstDifference(img, kW, kH, 1, lit, all);
        std::printf("    soft ring as light: worst difference %d/255\n", worst);
        KEEL_CHECK(worst <= 3);
        KEEL_CHECK(std::abs(at(img, 80, 70, 0) - 64) <= 1); // red untouched: light adds, never covers
    }
}
