// A graphics device that goes away (docs/adr/0059, renderer.hpp). Three tests lose it the way a program
// may: Renderer::recreateDevice(), which drops the device and everything made on it and makes them again,
// and is what the renderer runs by itself when the system reports the device removed. What they check is
// what has to be true afterwards: every target a caller holds still works and draws what it drew, with
// the atlases' contents - masks, images, gradient ramps - back on the new device, and a window's swap
// chain made again for the same window. The fourth loses a device for real (its own comment says how),
// which is the only evidence here that a removal is noticed. All of it is the software device's: no
// hardware device was removed.

#include <keel/image/image.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/paint/painter.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>

#include <windows.h>

using namespace keel;
using namespace keel::ui;

namespace {

std::unique_ptr<gpu::Renderer> softwareRenderer(const base::NonRealtime& nrt) {
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto created = gpu::Renderer::create(nrt, options);
    return created.ok() ? std::move(created.value()) : nullptr;
}

/// Something of everything the renderer keeps on the device: an analytic rectangle, a rounded one, a
/// path (a mask in the coverage atlas), a stroke, a gradient (a ramp row), a layer, and an image of the
/// renderer's own (the image atlas).
void drawEverything(DisplayList& list, ImageId image) {
    Painter p(list, {0.0f, 0.0f, 96.0f, 64.0f});
    p.fillRect({2.0f, 2.0f, 20.0f, 12.0f}, Color{0.9f, 0.2f, 0.1f, 1.0f});
    p.fillRoundedRect({26.0f, 2.0f, 24.0f, 14.0f}, 5.0f, Color{0.1f, 0.6f, 0.9f, 1.0f});
    Path triangle;
    triangle.moveTo({6.0f, 22.0f}).lineTo({40.0f, 26.0f}).lineTo({14.0f, 58.0f}).close();
    p.fillPath(triangle, Color::white());
    p.strokeLine({44.0f, 24.0f}, {90.0f, 30.0f}, 3.0f, Color{0.2f, 0.9f, 0.3f, 1.0f});
    p.fillRect({44.0f, 36.0f, 48.0f, 10.0f},
               Paint::linear({44.0f, 0.0f}, {92.0f, 0.0f}, {{0.0f, Color::black()}, {1.0f, Color::white()}}));
    p.saveLayer({54.0f, 2.0f, 30.0f, 16.0f}, 0.5f);
    p.fillRect({54.0f, 2.0f, 30.0f, 16.0f}, Color::white());
    p.restore();
    p.drawImage(image, {60.0f, 50.0f, 16.0f, 8.0f}, {0.0f, 0.0f, 4.0f, 4.0f});
}

image::Image checker() {
    image::Image image(4, 4, image::PixelFormat::Rgba8);
    for (std::uint32_t i = 0; i < 16; ++i) {
        const bool on = ((i % 4) + (i / 4)) % 2 == 0;
        image.pixels()[i * 4 + 0] = on ? 255 : 30;
        image.pixels()[i * 4 + 1] = on ? 200 : 30;
        image.pixels()[i * 4 + 2] = 40;
        image.pixels()[i * 4 + 3] = 255;
    }
    return image;
}

/// How many pixels differ, and whether the picture is anything but one colour.
struct Difference {
    std::size_t pixels = 0;
    bool drawn = false;
};

Difference compare(const image::Image& a, const image::Image& b) {
    Difference d;
    if (a.empty() || b.empty() || a.width() != b.width() || a.height() != b.height()) {
        d.pixels = static_cast<std::size_t>(-1);
        return d;
    }
    const std::uint8_t* first = a.pixel(0, 0);
    for (std::uint32_t y = 0; y < a.height(); ++y) {
        for (std::uint32_t x = 0; x < a.width(); ++x) {
            d.pixels += std::memcmp(a.pixel(x, y), b.pixel(x, y), 4) != 0 ? 1u : 0u;
            d.drawn = d.drawn || std::memcmp(a.pixel(x, y), first, 4) != 0;
        }
    }
    return d;
}

} // namespace

KEEL_TEST(gpu_a_device_made_again_draws_what_it_drew_before) {
    const base::NonRealtime nrt;
    std::unique_ptr<gpu::Renderer> renderer = softwareRenderer(nrt);
    KEEL_REQUIRE(renderer != nullptr);
    auto image = renderer->createImage(checker());
    KEEL_REQUIRE(image.ok());
    DisplayList list;
    drawEverything(list, image.value());
    auto target = renderer->createOffscreenTarget(96, 64);
    KEEL_REQUIRE(target.ok());
    gpu::RenderParams params;

    // Three frames, so that the path's mask is in the atlas for good and no later frame rasterises it:
    // what comes back after the device does is then what the renderer kept, not what a frame redid.
    for (int i = 0; i < 3; ++i) {
        KEEL_REQUIRE(renderer->render(list, *target.value(), params).ok());
    }
    KEEL_CHECK_EQ(renderer->lastFrameStats().rasterizations, 0u);
    auto before = renderer->readback(*target.value());
    KEEL_REQUIRE(before.ok());
    KEEL_CHECK_EQ(renderer->deviceRecoveries(), 0u);

    KEEL_REQUIRE(renderer->recreateDevice().ok());
    KEEL_CHECK_EQ(renderer->deviceRecoveries(), 1u);
    KEEL_CHECK(renderer->backend() == gpu::Backend::Software);

    // The target a caller holds is still a target. Read before anything is drawn it is an empty one,
    // not a crash; rendered, it is the picture it was, pixel for pixel, with nothing rasterised again.
    auto empty = renderer->readback(*target.value());
    KEEL_REQUIRE(empty.ok());
    KEEL_CHECK_EQ(empty.value().width(), 96u);
    KEEL_REQUIRE(renderer->render(list, *target.value(), params).ok());
    KEEL_CHECK_EQ(renderer->lastFrameStats().rasterizations, 0u);
    auto after = renderer->readback(*target.value());
    KEEL_REQUIRE(after.ok());
    const Difference same = compare(before.value(), after.value());
    std::printf("    after the device was made again: %zu of %u pixels differ\n", same.pixels, 96u * 64u);
    KEEL_CHECK(same.drawn); // the premise: there was a picture to lose
    KEEL_CHECK_EQ(same.pixels, std::size_t{0});

    // A target made again holds nothing, so the first frame on it is whole whatever region is asked
    // for; the one after that may be partial again.
    KEEL_REQUIRE(renderer->recreateDevice().ok());
    gpu::RenderParams part = params;
    part.region = Rect{4.0f, 4.0f, 8.0f, 8.0f};
    KEEL_REQUIRE(renderer->render(list, *target.value(), part).ok());
    KEEL_CHECK(!renderer->lastFrameStats().partial);
    auto whole = renderer->readback(*target.value());
    KEEL_REQUIRE(whole.ok());
    KEEL_CHECK_EQ(compare(before.value(), whole.value()).pixels, std::size_t{0});
    KEEL_REQUIRE(renderer->render(list, *target.value(), part).ok());
    KEEL_CHECK(renderer->lastFrameStats().partial);
    KEEL_CHECK_EQ(renderer->deviceRecoveries(), 2u);

    // A target made after, a target resized after, an image made after: all as ever.
    auto second = renderer->createOffscreenTarget(96, 64);
    KEEL_REQUIRE(second.ok());
    KEEL_REQUIRE(renderer->render(list, *second.value(), params).ok());
    auto other = renderer->readback(*second.value());
    KEEL_REQUIRE(other.ok());
    KEEL_CHECK_EQ(compare(before.value(), other.value()).pixels, std::size_t{0});
    KEEL_CHECK(renderer->resizeTarget(*target.value(), 48, 32).ok());
    KEEL_CHECK(renderer->render(list, *target.value(), params).ok());
    KEEL_CHECK(renderer->createImage(checker()).ok());
}

KEEL_TEST(gpu_a_window_target_is_made_again_for_the_same_window_and_survives_a_resize_that_fails) {
    const base::NonRealtime nrt;
    std::unique_ptr<gpu::Renderer> renderer = softwareRenderer(nrt);
    KEEL_REQUIRE(renderer != nullptr);
    const HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"keel device loss test", WS_POPUP,
                                        -20000, -20000, 200, 120, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    KEEL_REQUIRE(window != nullptr);
    auto image = renderer->createImage(checker());
    KEEL_REQUIRE(image.ok());
    DisplayList list;
    drawEverything(list, image.value());
    gpu::RenderParams params;
    {
        auto target = renderer->createWindowTarget(window, 200, 120);
        KEEL_REQUIRE(target.ok());
        KEEL_CHECK(renderer->render(list, *target.value(), params).ok());
        KEEL_CHECK(renderer->present(*target.value(), false).ok());

        // A window takes one swap chain at a time, and the one it has belongs to the device that went:
        // the renderer lets it go before it drops the device, and makes another for the same window.
        KEEL_REQUIRE(renderer->recreateDevice().ok());
        KEEL_CHECK(renderer->render(list, *target.value(), params).ok());
        KEEL_CHECK(renderer->present(*target.value(), false).ok());
        KEEL_CHECK_EQ(target.value()->width(), 200u);

        // Presenting what was never rendered since the device came back is an error, not a picture.
        KEEL_REQUIRE(renderer->recreateDevice().ok());
        KEEL_CHECK(!renderer->present(*target.value(), false).ok());
        KEEL_CHECK(renderer->render(list, *target.value(), params).ok());
        KEEL_CHECK(renderer->present(*target.value(), false).ok());

        // A size past what a target may be is refused before the device hears of it, and the target is
        // as it was: it still renders and presents at the size it had.
        KEEL_CHECK(renderer->resizeTarget(*target.value(), 300, 180).ok());
        KEEL_CHECK(renderer->render(list, *target.value(), params).ok());
        const base::Status refused = renderer->resizeTarget(*target.value(), 40000, 40000);
        KEEL_CHECK(!refused.ok());
        KEEL_CHECK(refused.error().is(base::BaseError::InvalidArgument));
        KEEL_CHECK_EQ(target.value()->width(), 300u);
        KEEL_CHECK(renderer->render(list, *target.value(), params).ok());
        KEEL_CHECK(renderer->present(*target.value(), false).ok());
        KEEL_CHECK(!renderer->createWindowTarget(window, 40000, 40000).ok());
        KEEL_CHECK_EQ(renderer->deviceRecoveries(), 2u); // the two asked for above, and none the renderer needed
    }
    // The target is gone before the renderer here; the other order is the last test's.
    DestroyWindow(window);
}

// The one way found to take a device from a running program without the machine's help: ask the
// software device for a swap chain no machine can hold. It does not refuse - on this machine it is
// REMOVED, and says so at the next present (DXGI_ERROR_DEVICE_REMOVED, 0x887A0005; found on 2026-11-12
// by a test that expected only a failed resize). That is a real loss, noticed by the renderer's own
// reading of a real result, and it is what RendererOptions::maxTargetSide now keeps an editor from
// ever asking for; the limit is lifted here to ask. Whether a device answers the impossible by going
// away is its own business, so the test does not require the loss: it requires that whatever happens,
// the target is mended and frames come back within a few attempts - and prints what did happen.
KEEL_TEST(gpu_a_device_that_is_really_removed_is_noticed_and_made_again) {
    const base::NonRealtime nrt;
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    options.maxTargetSide = 65536;
    auto made = gpu::Renderer::create(nrt, options);
    KEEL_REQUIRE(made.ok());
    std::unique_ptr<gpu::Renderer> renderer = std::move(made.value());
    const HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"keel device removal test", WS_POPUP,
                                        -20000, -20000, 200, 120, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    KEEL_REQUIRE(window != nullptr);
    auto image = renderer->createImage(checker());
    KEEL_REQUIRE(image.ok());
    DisplayList list;
    drawEverything(list, image.value());
    gpu::RenderParams params;
    {
        auto target = renderer->createWindowTarget(window, 200, 120);
        KEEL_REQUIRE(target.ok());
        auto reference = renderer->createOffscreenTarget(96, 64);
        KEEL_REQUIRE(reference.ok());
        for (int i = 0; i < 3; ++i) {
            KEEL_REQUIRE(renderer->render(list, *reference.value(), params).ok());
        }
        auto before = renderer->readback(*reference.value());
        KEEL_REQUIRE(before.ok());
        KEEL_REQUIRE(renderer->render(list, *target.value(), params).ok());
        KEEL_REQUIRE(renderer->present(*target.value(), false).ok());

        // The impossible request. It fails; the target has no objects and the size it was asked to be,
        // and every use of it is an error and not a read through a null.
        KEEL_CHECK(!renderer->resizeTarget(*target.value(), 40000, 40000).ok());
        KEEL_CHECK_EQ(target.value()->width(), 40000u);
        KEEL_CHECK(!renderer->render(list, *target.value(), params).ok());
        KEEL_CHECK(!renderer->readback(*target.value()).ok());
        KEEL_CHECK(!renderer->present(*target.value(), false).ok());

        // Back to a size a machine can hold. Frames come back within a few attempts, the first of them
        // whole; if the device went on the way, the renderer said so, in the error and in its count.
        int attempts = 0;
        bool shown = false;
        bool lostSeen = false;
        while (!shown && attempts < 6) {
            ++attempts;
            const base::Status sized = renderer->resizeTarget(*target.value(), 300, 180);
            const base::Status drawn = sized.ok() ? renderer->render(list, *target.value(), params) : sized;
            const bool whole = drawn.ok() && !renderer->lastFrameStats().partial;
            const base::Status presented = drawn.ok() ? renderer->present(*target.value(), false) : drawn;
            lostSeen = lostSeen || (!presented.ok() && gpu::isDeviceLost(presented.error()));
            shown = presented.ok() && whole;
        }
        std::printf("    after the impossible swap chain: frames back at attempt %d; device lost seen %s, made again %u time(s), "
                    "platform error 0x%08x\n",
                    attempts, lostSeen ? "yes" : "no", renderer->deviceRecoveries(), renderer->lastPlatformError());
        KEEL_CHECK(shown);
        KEEL_CHECK_EQ(target.value()->width(), 300u);
        // A device is made again exactly when one was seen to go, and the system's own code for it is kept.
        KEEL_CHECK_EQ(renderer->lastPlatformError() != 0, renderer->deviceRecoveries() > 0);

        // Whatever happened, everything the renderer keeps is on the device now in use: the picture is
        // what it was before, in a target made before.
        KEEL_REQUIRE(renderer->render(list, *reference.value(), params).ok());
        auto after = renderer->readback(*reference.value());
        KEEL_REQUIRE(after.ok());
        KEEL_CHECK_EQ(compare(before.value(), after.value()).pixels, std::size_t{0});
        KEEL_CHECK(renderer->render(list, *target.value(), params).ok());
        KEEL_CHECK(renderer->present(*target.value(), false).ok());
    }
    DestroyWindow(window);
}

KEEL_TEST(gpu_a_target_may_outlive_its_renderer_and_a_renderer_its_targets) {
    const base::NonRealtime nrt;
    std::unique_ptr<gpu::Renderer> renderer = softwareRenderer(nrt);
    KEEL_REQUIRE(renderer != nullptr);
    auto kept = renderer->createOffscreenTarget(32, 32);
    KEEL_REQUIRE(kept.ok());
    {
        auto gone = renderer->createOffscreenTarget(16, 16);
        KEEL_REQUIRE(gone.ok());
    }
    // The renderer keeps a list of its targets, to let go of their device objects before the device.
    // One destroyed earlier is off the list; one that outlives the renderer finds the list, not the renderer.
    KEEL_CHECK(renderer->recreateDevice().ok());
    renderer.reset();
    KEEL_CHECK_EQ(kept.value()->width(), 32u);
    kept.value().reset();
}
