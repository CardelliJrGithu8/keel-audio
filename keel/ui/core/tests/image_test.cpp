// An editor's pictures from CPU pixels (Scene::images(), docs/UI_DESIGN.md §4): a scene's element
// draws an image through Painter::drawImage, the scene is rendered offscreen through the software
// backend as an editor-shot tool renders it, and the pixels are read back and checked where the
// image was drawn - colour by colour, not "something is there". Then the image is updated, drawn by
// a renderer made afterwards (a reopened window's), released, and changed without being drawn.

#include <keel/image/image.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/gpu/renderer.hpp>

#include <cstdint>
#include <cstdio>
#include <memory>

using namespace keel;
using namespace keel::ui;

namespace {

struct Rgba {
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;
    std::uint8_t a = 255;
};

constexpr Rgba kRed{255, 0, 0, 255};
constexpr Rgba kGreen{0, 255, 0, 255};
constexpr Rgba kBlue{0, 0, 255, 255};
constexpr Rgba kYellow{255, 255, 0, 255};
constexpr Rgba kMagenta{255, 0, 255, 255};
constexpr Rgba kCyan{0, 255, 255, 255};
constexpr Rgba kWhite{255, 255, 255, 255};
constexpr Rgba kGray{128, 128, 128, 255};
constexpr Rgba kClear{0, 0, 0, 255}; ///< what every render here clears to

/// An 8 x 4 picture in four 4 x 2 quadrants, so a check can tell a flipped or shifted image from a
/// right one: top left, top right, bottom left, bottom right.
image::Image quadrants(Rgba tl, Rgba tr, Rgba bl, Rgba br) {
    image::Image img(8, 4, image::PixelFormat::Rgba8);
    for (std::uint32_t y = 0; y < 4; ++y) {
        for (std::uint32_t x = 0; x < 8; ++x) {
            const Rgba c = y < 2 ? (x < 4 ? tl : tr) : (x < 4 ? bl : br);
            std::uint8_t* p = img.pixel(x, y);
            p[0] = c.r;
            p[1] = c.g;
            p[2] = c.b;
            p[3] = c.a;
        }
    }
    return img;
}

/// Draws one picture twice: 1:1 at its origin, and four times as large 16 dips to the right. Both
/// land on whole pixels, so every pixel inside a quadrant (away from its edge in the enlarged copy,
/// where the filter blends neighbours) is exactly the quadrant's colour.
class Picture final : public Element {
public:
    explicit Picture(Point at) {
        LayoutStyle style;
        style.position = Positioning::Absolute;
        style.offset = at;
        style.width = 48.0f;
        style.height = 16.0f;
        setLayout(style);
    }
    void paint(Painter& painter) override {
        painter.drawImage(image, {0.0f, 0.0f, 8.0f, 4.0f}, {0.0f, 0.0f, 8.0f, 4.0f});
        painter.drawImage(image, {16.0f, 0.0f, 32.0f, 16.0f}, {0.0f, 0.0f, 8.0f, 4.0f});
    }
    ImageId image = kNoImage;
};

/// The offset of the picture in these scenes, which is where its 1:1 copy's top left pixel lands.
constexpr float kAtX = 20.0f;
constexpr float kAtY = 10.0f;

std::unique_ptr<gpu::Renderer> softwareRenderer(const base::NonRealtime& nrt) {
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto created = gpu::Renderer::create(nrt, options);
    return created.ok() ? std::move(created.value()) : nullptr;
}

/// Paints the scene and renders the list whole, as an editor-shot tool does; empty on failure.
image::Image shoot(Scene& scene, gpu::Renderer& renderer) {
    DisplayList list;
    static_cast<void>(scene.paint(list));
    auto target = renderer.createOffscreenTarget(static_cast<std::uint32_t>(scene.size().width),
                                                 static_cast<std::uint32_t>(scene.size().height));
    if (!target.ok()) {
        return {};
    }
    gpu::RenderParams params;
    params.clearColor = Color::black();
    if (!renderer.render(list, *target.value(), params).ok()) {
        return {};
    }
    auto pixels = renderer.readback(*target.value());
    return pixels.ok() ? std::move(pixels.value()) : image::Image{};
}

/// The pixel at (x, y), compared exactly; a mismatch prints what is there.
bool pixelIs(const image::Image& img, std::uint32_t x, std::uint32_t y, Rgba want, const char* what) {
    const std::uint8_t* p = img.pixel(x, y);
    const bool same = p[0] == want.r && p[1] == want.g && p[2] == want.b && p[3] == want.a;
    if (!same) {
        std::printf("    %s at (%u, %u): %u %u %u %u, expected %u %u %u %u\n", what, x, y, p[0], p[1], p[2], p[3], want.r,
                    want.g, want.b, want.a);
    }
    return same;
}

/// Every quadrant of both copies, and the pixels just outside them.
bool drawnAs(const image::Image& img, Rgba tl, Rgba tr, Rgba bl, Rgba br) {
    const auto x0 = static_cast<std::uint32_t>(kAtX);
    const auto y0 = static_cast<std::uint32_t>(kAtY);
    bool ok = true;
    // The 1:1 copy: every pixel of the 8 x 4.
    for (std::uint32_t y = 0; y < 4; ++y) {
        for (std::uint32_t x = 0; x < 8; ++x) {
            ok = pixelIs(img, x0 + x, y0 + y, y < 2 ? (x < 4 ? tl : tr) : (x < 4 ? bl : br), "1:1 copy") && ok;
        }
    }
    // The 4x copy, 16 dips to the right: a quadrant is 16 x 8 pixels; its middle 12 x 4 is exact.
    const std::uint32_t x4 = x0 + 16;
    for (std::uint32_t y = 2; y < 6; ++y) {
        for (std::uint32_t x = 2; x < 14; ++x) {
            ok = pixelIs(img, x4 + x, y0 + y, tl, "4x copy, top left") && ok;
            ok = pixelIs(img, x4 + 16 + x, y0 + y, tr, "4x copy, top right") && ok;
            ok = pixelIs(img, x4 + x, y0 + 8 + y, bl, "4x copy, bottom left") && ok;
            ok = pixelIs(img, x4 + 16 + x, y0 + 8 + y, br, "4x copy, bottom right") && ok;
        }
    }
    // Its outer edge is the image's too: the replicated border keeps the colour to the last pixel.
    ok = pixelIs(img, x4, y0, tl, "4x copy, corner") && ok;
    ok = pixelIs(img, x4 + 31, y0 + 15, br, "4x copy, far corner") && ok;
    return ok;
}

/// Nothing where the picture is drawn: both copies' pixels are the clear colour.
bool drawnAsNothing(const image::Image& img) {
    const auto x0 = static_cast<std::uint32_t>(kAtX);
    const auto y0 = static_cast<std::uint32_t>(kAtY);
    bool ok = true;
    for (std::uint32_t y = 0; y < 16; ++y) {
        for (std::uint32_t x = 0; x < 48; ++x) {
            ok = pixelIs(img, x0 + x, y0 + y, kClear, "where the image was") && ok;
            if (!ok) {
                return false;
            }
        }
    }
    return ok;
}

} // namespace

KEEL_TEST(ui_scene_draws_an_image_computed_from_cpu_pixels) {
    base::NonRealtime nrt;
    auto renderer = softwareRenderer(nrt);
    KEEL_REQUIRE(renderer != nullptr);
    Scene scene;
    scene.setSize({96.0f, 40.0f});
    Picture& picture = scene.root().emplace<Picture>(Point{kAtX, kAtY});
    auto created = scene.images().create(quadrants(kRed, kGreen, kBlue, kYellow));
    KEEL_REQUIRE(created.ok());
    picture.image = created.value();

    const image::Image shot = shoot(scene, *renderer);
    KEEL_REQUIRE(!shot.empty());
    KEEL_CHECK(drawnAs(shot, kRed, kGreen, kBlue, kYellow));
    // Nothing spills past the copies: the pixels beside them are the clear colour.
    KEEL_CHECK(pixelIs(shot, 19, 10, kClear, "left of the 1:1 copy"));
    KEEL_CHECK(pixelIs(shot, 28, 10, kClear, "right of the 1:1 copy"));
    KEEL_CHECK(pixelIs(shot, 20, 14, kClear, "below the 1:1 copy"));
    KEEL_CHECK(pixelIs(shot, 35, 12, kClear, "left of the 4x copy"));
    KEEL_CHECK(pixelIs(shot, 68, 12, kClear, "right of the 4x copy"));
    KEEL_CHECK(pixelIs(shot, 40, 26, kClear, "below the 4x copy"));
    const gpu::FrameStats& first = renderer->lastFrameStats();
    KEEL_CHECK_EQ(first.imagesUploaded, 1u);
    KEEL_CHECK_EQ(first.imagesHeld, 1u);
    KEEL_CHECK_EQ(first.imageRefusals, 0u);
    KEEL_CHECK(scene.images().status(picture.image).ok());

    // Drawn again with nothing changed: nothing is uploaded again.
    const image::Image again = shoot(scene, *renderer);
    KEEL_CHECK(drawnAs(again, kRed, kGreen, kBlue, kYellow));
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesUploaded, 0u);
}

KEEL_TEST(ui_scene_an_updated_image_draws_its_new_pixels) {
    base::NonRealtime nrt;
    auto renderer = softwareRenderer(nrt);
    KEEL_REQUIRE(renderer != nullptr);
    Scene scene;
    scene.setSize({96.0f, 40.0f});
    Picture& picture = scene.root().emplace<Picture>(Point{kAtX, kAtY});
    auto created = scene.images().create(quadrants(kRed, kGreen, kBlue, kYellow));
    KEEL_REQUIRE(created.ok());
    picture.image = created.value();
    KEEL_CHECK(drawnAs(shoot(scene, *renderer), kRed, kGreen, kBlue, kYellow));

    // The product refills its bitmap at its own pace; the id stays.
    KEEL_REQUIRE(scene.images().update(picture.image, quadrants(kMagenta, kCyan, kWhite, kGray)).ok());
    KEEL_CHECK(scene.needsPaint()); // what drew it is repainted
    const image::Image shot = shoot(scene, *renderer);
    KEEL_CHECK(drawnAs(shot, kMagenta, kCyan, kWhite, kGray));
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesUploaded, 1u);
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesHeld, 1u);

    // A new size under the same id takes a new place in the atlas and draws as the new picture.
    image::Image wide(16, 4, image::PixelFormat::Rgba8);
    for (std::uint32_t y = 0; y < 4; ++y) {
        for (std::uint32_t x = 0; x < 16; ++x) {
            std::uint8_t* p = wide.pixel(x, y);
            p[0] = x < 8 ? 255 : 0;
            p[1] = 0;
            p[2] = x < 8 ? 0 : 255;
            p[3] = 255;
        }
    }
    KEEL_REQUIRE(scene.images().update(picture.image, wide).ok());
    const image::Image resized = shoot(scene, *renderer);
    // The 1:1 copy draws the source rectangle's 8 x 4, the left half of the new picture: all red.
    KEEL_CHECK(pixelIs(resized, 21, 11, kRed, "resized, 1:1 copy"));
    KEEL_CHECK(pixelIs(resized, 27, 13, kRed, "resized, 1:1 copy"));
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesUploaded, 1u);
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesHeld, 1u);
}

KEEL_TEST(ui_scene_a_renderer_made_later_draws_the_current_image_without_being_told) {
    base::NonRealtime nrt;
    Scene scene;
    scene.setSize({96.0f, 40.0f});
    Picture& picture = scene.root().emplace<Picture>(Point{kAtX, kAtY});
    auto created = scene.images().create(quadrants(kRed, kGreen, kBlue, kYellow));
    KEEL_REQUIRE(created.ok());
    picture.image = created.value();
    {
        // The window as it was first opened.
        auto first = softwareRenderer(nrt);
        KEEL_REQUIRE(first != nullptr);
        KEEL_CHECK(drawnAs(shoot(scene, *first), kRed, kGreen, kBlue, kYellow));
    } // closed: its renderer, and the atlas that held the image, are gone

    // Reopened: a new renderer, and nothing done by the product. It uploads from the store's copy.
    auto second = softwareRenderer(nrt);
    KEEL_REQUIRE(second != nullptr);
    KEEL_CHECK(drawnAs(shoot(scene, *second), kRed, kGreen, kBlue, kYellow));
    KEEL_CHECK_EQ(second->lastFrameStats().imagesUploaded, 1u);
    // Closed again, the picture changed while no window was open, and reopened: the current pixels.
    second.reset();
    KEEL_REQUIRE(scene.images().update(picture.image, quadrants(kMagenta, kCyan, kWhite, kGray)).ok());
    second = softwareRenderer(nrt);
    KEEL_REQUIRE(second != nullptr);
    KEEL_CHECK(drawnAs(shoot(scene, *second), kMagenta, kCyan, kWhite, kGray));
    KEEL_CHECK_EQ(second->lastFrameStats().imagesUploaded, 1u);

    // Two renderers drawing the same scene by turns - a window and an offscreen shot - each bring
    // their own atlas up to date with every change.
    auto shot = softwareRenderer(nrt);
    KEEL_REQUIRE(shot != nullptr);
    KEEL_CHECK(drawnAs(shoot(scene, *shot), kMagenta, kCyan, kWhite, kGray));
    KEEL_REQUIRE(scene.images().update(picture.image, quadrants(kBlue, kYellow, kRed, kGreen)).ok());
    KEEL_CHECK(drawnAs(shoot(scene, *second), kBlue, kYellow, kRed, kGreen));
    KEEL_CHECK(drawnAs(shoot(scene, *shot), kBlue, kYellow, kRed, kGreen));
}

KEEL_TEST(ui_scene_a_released_image_draws_nothing_and_leaves_the_atlas) {
    base::NonRealtime nrt;
    auto renderer = softwareRenderer(nrt);
    KEEL_REQUIRE(renderer != nullptr);
    Scene scene;
    scene.setSize({96.0f, 40.0f});
    Picture& picture = scene.root().emplace<Picture>(Point{kAtX, kAtY});
    auto created = scene.images().create(quadrants(kRed, kGreen, kBlue, kYellow));
    KEEL_REQUIRE(created.ok());
    picture.image = created.value();
    KEEL_CHECK(drawnAs(shoot(scene, *renderer), kRed, kGreen, kBlue, kYellow));
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesHeld, 1u);

    scene.images().release(picture.image);
    KEEL_CHECK(scene.needsPaint());
    // The element still draws the id it kept: it draws nothing, and the atlas no longer holds it.
    const image::Image shot = shoot(scene, *renderer);
    KEEL_CHECK(drawnAsNothing(shot));
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesHeld, 0u);
    KEEL_CHECK_EQ(renderer->lastFrameStats().imageRefusals, 0u); // released, not refused
}

KEEL_TEST(ui_scene_repaints_where_an_image_was_drawn_when_it_changes) {
    Scene scene;
    scene.setSize({96.0f, 40.0f});
    Picture& picture = scene.root().emplace<Picture>(Point{kAtX, kAtY});
    auto created = scene.images().create(quadrants(kRed, kGreen, kBlue, kYellow));
    auto undrawn = scene.images().create(quadrants(kRed, kGreen, kBlue, kYellow));
    KEEL_REQUIRE(created.ok() && undrawn.ok());
    picture.image = created.value();
    DisplayList list;
    static_cast<void>(scene.paint(list));
    KEEL_CHECK(list.imageStore().get() == &scene.images());
    KEEL_CHECK(scene.damage().isEmpty());

    // An image drawn nowhere changes: nothing to repaint.
    KEEL_REQUIRE(scene.images().update(undrawn.value(), quadrants(kWhite, kWhite, kWhite, kWhite)).ok());
    KEEL_CHECK(scene.damage().isEmpty());

    // The drawn one: both places it was drawn, with the scene's usual slack, and nothing else.
    const float slack = scene.damageSlack();
    const Rect drawn = Rect{kAtX, kAtY, 8.0f, 4.0f}.unionWith(Rect{kAtX + 16.0f, kAtY, 32.0f, 16.0f});
    const Rect expected = drawn.outset(slack, slack).intersection(scene.bounds());
    KEEL_REQUIRE(scene.images().update(picture.image, quadrants(kWhite, kWhite, kWhite, kWhite)).ok());
    std::printf("    damage after the update: %.1f %.1f %.1f x %.1f (expected %.1f %.1f %.1f x %.1f)\n",
                static_cast<double>(scene.damage().x), static_cast<double>(scene.damage().y),
                static_cast<double>(scene.damage().width), static_cast<double>(scene.damage().height),
                static_cast<double>(expected.x), static_cast<double>(expected.y), static_cast<double>(expected.width),
                static_cast<double>(expected.height));
    KEEL_CHECK(scene.damage() == expected);

    // A renderer that finds no room for it, and one that later does, repaint it too; so does a release.
    static_cast<void>(scene.paint(list));
    scene.images().reportPlacement(picture.image, false);
    KEEL_CHECK(scene.damage() == expected);
    static_cast<void>(scene.paint(list));
    scene.images().reportPlacement(picture.image, true);
    KEEL_CHECK(scene.damage() == expected);
    static_cast<void>(scene.paint(list));
    scene.images().release(picture.image);
    KEEL_CHECK(scene.damage() == expected);
}
