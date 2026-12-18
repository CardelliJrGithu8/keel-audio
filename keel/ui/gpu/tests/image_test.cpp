// Images from an ImageStore in the renderer (docs/UI_DESIGN.md §4): the atlas packing itself again
// to reuse the space released images leave, a released image's space going to one that did not fit,
// an image no atlas room can hold drawing as nothing and saying so, a destroyed store's images leaving
// a renderer that lives on, and a renderer's own images beside a store's. Scenes are
// keel_ui_core_tests' business; these lists name a store directly, as a scene's paint does.

#include "atlas.hpp"

#include <keel/image/image.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/paint/image_store.hpp>
#include <keel/ui/paint/painter.hpp>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

struct Rgb {
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;
};

/// A solid image whose first and last pixels carry markers, so a block moved in the atlas can be
/// checked for orientation as well as colour.
image::Image solid(std::uint32_t width, std::uint32_t height, Rgb c) {
    image::Image img(width, height, image::PixelFormat::Rgba8);
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            std::uint8_t* p = img.pixel(x, y);
            p[0] = c.r;
            p[1] = c.g;
            p[2] = c.b;
            p[3] = 255;
        }
    }
    img.pixel(0, 0)[0] = 1;
    img.pixel(width - 1, height - 1)[0] = 2;
    return img;
}

std::unique_ptr<gpu::Renderer> softwareRenderer(const base::NonRealtime& nrt, std::uint32_t imageAtlas = 2048) {
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    options.imageAtlasSize = imageAtlas;
    auto created = gpu::Renderer::create(nrt, options);
    return created.ok() ? std::move(created.value()) : nullptr;
}

image::Image render(gpu::Renderer& renderer, const DisplayList& list, std::uint32_t width, std::uint32_t height) {
    auto target = renderer.createOffscreenTarget(width, height);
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

/// The interior of a solid image drawn 1:1 at (x0, y0), sampled on a grid clear of the markers.
bool solidAt(const image::Image& img, std::uint32_t x0, std::uint32_t y0, std::uint32_t width, std::uint32_t height, Rgb c,
             const char* what) {
    for (std::uint32_t y = y0 + 2; y + 2 < y0 + height; y += 7) {
        for (std::uint32_t x = x0 + 2; x + 2 < x0 + width; x += 13) {
            const std::uint8_t* p = img.pixel(x, y);
            if (p[0] != c.r || p[1] != c.g || p[2] != c.b || p[3] != 255) {
                std::printf("    %s at (%u, %u): %u %u %u %u, expected %u %u %u 255\n", what, x, y, p[0], p[1], p[2], p[3], c.r,
                            c.g, c.b);
                return false;
            }
        }
    }
    return true;
}

/// Every pixel of a rectangle is the clear colour: nothing, and certainly no other image, was drawn.
bool nothingAt(const image::Image& img, std::uint32_t x0, std::uint32_t y0, std::uint32_t width, std::uint32_t height,
               const char* what) {
    for (std::uint32_t y = y0; y < y0 + height; ++y) {
        for (std::uint32_t x = x0; x < x0 + width; ++x) {
            const std::uint8_t* p = img.pixel(x, y);
            if (p[0] != 0 || p[1] != 0 || p[2] != 0 || p[3] != 255) {
                std::printf("    %s at (%u, %u): %u %u %u %u, expected the clear colour 0 0 0 255\n", what, x, y, p[0], p[1], p[2],
                            p[3]);
                return false;
            }
        }
    }
    return true;
}

/// The atlas page's premultiplied RGBA at (x, y), compared whole (the images here are opaque, so it
/// is their own colour); a mismatch prints what is there. A marker is its image's colour with red
/// set to 1 or 2, so a marker from another image never passes for this one's.
bool texelIs(const gpu::detail::ImageAtlas& atlas, std::int32_t x, std::int32_t y, Rgb c, const char* what) {
    const std::uint8_t* p = atlas.pixels().data() + (static_cast<std::size_t>(y) * atlas.size() + static_cast<std::size_t>(x)) * 4;
    if (p[0] != c.r || p[1] != c.g || p[2] != c.b || p[3] != 255) {
        std::printf("    %s, atlas (%d, %d): %u %u %u %u, expected %u %u %u 255\n", what, x, y, p[0], p[1], p[2], p[3], c.r, c.g, c.b);
        return false;
    }
    return true;
}

} // namespace

KEEL_TEST(gpu_image_atlas_packs_again_to_reuse_what_images_left) {
    gpu::detail::ImageAtlas atlas(256);
    const image::Image a = solid(200, 100, {200, 0, 0});
    const image::Image b = solid(200, 100, {0, 200, 0});
    const image::Image c = solid(200, 100, {0, 0, 200});
    // Two shelves of 104 rows take 208 of the 256: a third 200 x 100 has no room.
    const std::uint32_t own = atlas.add(a.width(), a.height(), a.pixels().data(), a.stride());
    KEEL_REQUIRE(own != 0);
    KEEL_CHECK(own < kStoreImageBit);
    const ImageId bId = kStoreImageBit | 7u;
    const ImageId cId = kStoreImageBit | 9u;
    KEEL_REQUIRE(atlas.place(bId, b.width(), b.height(), b.pixels().data(), b.stride()));
    KEEL_CHECK_FALSE(atlas.place(cId, c.width(), c.height(), c.pixels().data(), c.stride()));
    KEEL_CHECK(atlas.find(cId) == nullptr);
    KEEL_CHECK_EQ(atlas.repacks(), 0u); // nothing had left: nothing to pack again
    KEEL_CHECK_FALSE(atlas.place(bId, b.width(), b.height(), b.pixels().data(), b.stride())); // already held

    // A leaves; C does not fit where A was (the shelf is spent) until the page is packed again.
    atlas.remove(own);
    KEEL_CHECK_EQ(atlas.freed(), std::uint64_t{1});
    const IntRect bBefore = *atlas.find(bId);
    KEEL_REQUIRE(atlas.place(cId, c.width(), c.height(), c.pixels().data(), c.stride()));
    KEEL_CHECK_EQ(atlas.repacks(), 1u);
    KEEL_CHECK_EQ(atlas.count(), std::size_t{2});
    const IntRect bAfter = *atlas.find(bId);
    const IntRect cAt = *atlas.find(cId);
    std::printf("    B moved from (%d, %d) to (%d, %d); C placed at (%d, %d)\n", bBefore.x, bBefore.y, bAfter.x, bAfter.y, cAt.x,
                cAt.y);
    KEEL_CHECK(bAfter != bBefore); // B was the second shelf; tallest-first puts it first
    KEEL_CHECK_EQ(bAfter.width, 200);
    KEEL_CHECK_EQ(bAfter.height, 100);
    KEEL_CHECK(bAfter.outsetBy(1).intersection(cAt.outsetBy(1)).isEmpty()); // borders included
    // B's pixels came with it, markers and border included.
    KEEL_CHECK(texelIs(atlas, bAfter.x, bAfter.y, {1, 200, 0}, "B's first pixel"));
    KEEL_CHECK(texelIs(atlas, bAfter.x - 1, bAfter.y - 1, {1, 200, 0}, "B's border beside it"));
    KEEL_CHECK(texelIs(atlas, bAfter.x + 199, bAfter.y + 99, {2, 200, 0}, "B's last pixel"));
    KEEL_CHECK(texelIs(atlas, bAfter.x + 200, bAfter.y + 100, {2, 200, 0}, "B's border beside it"));
    KEEL_CHECK(texelIs(atlas, bAfter.x + 100, bAfter.y + 50, {0, 200, 0}, "B's middle"));
    KEEL_CHECK(texelIs(atlas, cAt.x, cAt.y, {1, 0, 200}, "C's first pixel"));
    KEEL_CHECK(texelIs(atlas, cAt.x + 100, cAt.y + 50, {0, 0, 200}, "C's middle"));
    const IntRect dirty = atlas.takeDirty();
    KEEL_CHECK(dirty.intersection(bAfter) == bAfter); // the moved block is uploaded again

    // A trial that cannot fit everything moves nothing.
    atlas.remove(bId);
    const image::Image wide = solid(300, 10, {9, 9, 9});
    KEEL_CHECK_FALSE(atlas.place(kStoreImageBit | 11u, wide.width(), wide.height(), wide.pixels().data(), wide.stride()));
    KEEL_CHECK(*atlas.find(cId) == cAt);
    KEEL_CHECK_EQ(atlas.repacks(), 1u);
    // An emptied page starts over at once: the whole of it is there for the next image.
    atlas.remove(cId);
    const image::Image big = solid(250, 250, {5, 5, 5});
    KEEL_CHECK(atlas.place(kStoreImageBit | 13u, big.width(), big.height(), big.pixels().data(), big.stride()));
}

KEEL_TEST(gpu_a_released_store_image_gives_its_atlas_space_to_one_that_did_not_fit) {
    base::NonRealtime nrt;
    auto renderer = softwareRenderer(nrt, 256); // room for two 200 x 100 images, not three
    KEEL_REQUIRE(renderer != nullptr);
    auto store = std::make_shared<ImageStore>();
    auto a = store->create(solid(200, 100, {220, 30, 30}));
    auto b = store->create(solid(200, 100, {30, 220, 30}));
    KEEL_REQUIRE(a.ok() && b.ok());
    DisplayList list;
    list.setImageStore(store);
    ImageId c = kNoImage;
    const auto record = [&] {
        list.clear();
        Painter p(list, {0.0f, 0.0f, 600.0f, 100.0f});
        p.drawImage(a.value(), {0.0f, 0.0f, 200.0f, 100.0f}, {0.0f, 0.0f, 200.0f, 100.0f});
        p.drawImage(b.value(), {200.0f, 0.0f, 200.0f, 100.0f}, {0.0f, 0.0f, 200.0f, 100.0f});
        p.drawImage(c, {400.0f, 0.0f, 200.0f, 100.0f}, {0.0f, 0.0f, 200.0f, 100.0f});
    };
    record();
    image::Image shot = render(*renderer, list, 600, 100);
    KEEL_REQUIRE(!shot.empty());
    KEEL_CHECK(solidAt(shot, 0, 0, 200, 100, {220, 30, 30}, "A"));
    KEEL_CHECK(solidAt(shot, 200, 0, 200, 100, {30, 220, 30}, "B"));
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesUploaded, 2u);
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesHeld, 2u);

    auto made = store->create(solid(200, 100, {30, 30, 220}));
    KEEL_REQUIRE(made.ok());
    c = made.value();
    record();
    shot = render(*renderer, list, 600, 100);
    KEEL_CHECK(nothingAt(shot, 400, 0, 200, 100, "C, refused"));
    KEEL_CHECK(solidAt(shot, 0, 0, 200, 100, {220, 30, 30}, "A beside a refused C"));
    KEEL_CHECK(solidAt(shot, 200, 0, 200, 100, {30, 220, 30}, "B beside a refused C"));
    KEEL_CHECK_EQ(renderer->lastFrameStats().imageRefusals, 1u);
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesHeld, 2u);
    KEEL_CHECK(store->status(c).error().is(base::BaseError::Capacity));

    // A is released: its space goes to C at the next render, and B, moved to make room, still draws.
    store->release(a.value());
    record();
    shot = render(*renderer, list, 600, 100);
    KEEL_CHECK(nothingAt(shot, 0, 0, 200, 100, "A, released"));
    KEEL_CHECK(solidAt(shot, 200, 0, 200, 100, {30, 220, 30}, "B after the repack"));
    KEEL_CHECK(solidAt(shot, 400, 0, 200, 100, {30, 30, 220}, "C in A's space"));
    KEEL_CHECK_EQ(renderer->lastFrameStats().imageRefusals, 0u);
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesHeld, 2u);
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesUploaded, 1u);
    KEEL_CHECK(store->status(c).ok());
}

KEEL_TEST(gpu_an_image_the_atlas_has_no_room_for_draws_nothing_and_says_so) {
    base::NonRealtime nrt;
    auto renderer = softwareRenderer(nrt, 256);
    KEEL_REQUIRE(renderer != nullptr);
    auto store = std::make_shared<ImageStore>();
    std::vector<ImageId> told;
    store->setChangeHandler([&told](ImageId id) { told.push_back(id); });
    // The store takes it (it is within kMaxSide); this renderer's 256 page cannot hold 300 across.
    auto made = store->create(solid(300, 40, {250, 250, 250}));
    KEEL_REQUIRE(made.ok());
    const ImageId id = made.value();
    auto other = std::make_shared<ImageStore>();
    auto foreign = other->create(solid(8, 8, {250, 250, 250}));
    KEEL_REQUIRE(foreign.ok());
    DisplayList list;
    list.setImageStore(store);
    {
        Painter p(list, {0.0f, 0.0f, 320.0f, 60.0f});
        p.drawImage(id, {0.0f, 0.0f, 300.0f, 40.0f}, {0.0f, 0.0f, 300.0f, 40.0f});
        // Another store's id in this list names nothing here: nothing drawn, and no refusal.
        p.drawImage(foreign.value(), {300.0f, 40.0f, 8.0f, 8.0f}, {0.0f, 0.0f, 8.0f, 8.0f});
    }
    image::Image shot = render(*renderer, list, 320, 60);
    KEEL_REQUIRE(!shot.empty());
    KEEL_CHECK(nothingAt(shot, 0, 0, 320, 60, "a refused image and a foreign id"));
    KEEL_CHECK_EQ(renderer->lastFrameStats().imageRefusals, 1u);
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesHeld, 0u);
    KEEL_CHECK(store->status(id).error().is(base::BaseError::Capacity));
    KEEL_REQUIRE_EQ(told.size(), std::size_t{1}); // whatever drew it is repainted, and can draw something else
    KEEL_CHECK_EQ(told[0], id);
    shot = render(*renderer, list, 320, 60); // unchanged: still nothing, and nothing new to say
    KEEL_CHECK(nothingAt(shot, 0, 0, 320, 60, "a refused image, again"));
    KEEL_CHECK_EQ(renderer->lastFrameStats().imageRefusals, 1u);
    KEEL_CHECK_EQ(told.size(), std::size_t{1});

    // The product makes it smaller: placed at the next render, drawn, and said so.
    KEEL_REQUIRE(store->update(id, solid(100, 40, {250, 250, 250})).ok());
    shot = render(*renderer, list, 320, 60);
    const std::uint8_t* inside = shot.pixel(150, 20);
    std::printf("    after the update, at (150, 20): %u %u %u %u\n", inside[0], inside[1], inside[2], inside[3]);
    KEEL_CHECK(inside[0] == 250 && inside[1] == 250 && inside[2] == 250 && inside[3] == 255);
    KEEL_CHECK_EQ(renderer->lastFrameStats().imageRefusals, 0u);
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesUploaded, 1u);
    KEEL_CHECK(store->status(id).ok());
    KEEL_CHECK_EQ(told.size(), std::size_t{3}); // the update, then the placement

    // The atlas holds it now, and still only a list naming its store draws it: one that names no store,
    // or another store, draws the id as nothing.
    DisplayList bare;
    {
        Painter p(bare, {0.0f, 0.0f, 320.0f, 60.0f});
        p.drawImage(id, {0.0f, 0.0f, 300.0f, 40.0f}, {0.0f, 0.0f, 100.0f, 40.0f});
    }
    KEEL_CHECK(nothingAt(render(*renderer, bare, 320, 60), 0, 0, 320, 60, "a store's id in a list that names no store"));
    DisplayList wrongStore;
    wrongStore.setImageStore(other);
    {
        Painter p(wrongStore, {0.0f, 0.0f, 320.0f, 60.0f});
        p.drawImage(id, {0.0f, 0.0f, 300.0f, 40.0f}, {0.0f, 0.0f, 100.0f, 40.0f});
    }
    KEEL_CHECK(nothingAt(render(*renderer, wrongStore, 320, 60), 0, 0, 320, 60, "a store's id in a list that names another store"));
}

KEEL_TEST(gpu_a_destroyed_store_takes_its_images_out_of_a_renderer_that_lives_on) {
    base::NonRealtime nrt;
    auto renderer = softwareRenderer(nrt, 256); // one 200 x 200 image at a time
    KEEL_REQUIRE(renderer != nullptr);
    {
        auto store = std::make_shared<ImageStore>();
        auto made = store->create(solid(200, 200, {240, 10, 10}));
        KEEL_REQUIRE(made.ok());
        DisplayList list;
        list.setImageStore(store);
        Painter p(list, {0.0f, 0.0f, 200.0f, 200.0f});
        p.drawImage(made.value(), {0.0f, 0.0f, 200.0f, 200.0f}, {0.0f, 0.0f, 200.0f, 200.0f});
        KEEL_CHECK(solidAt(render(*renderer, list, 200, 200), 0, 0, 200, 200, {240, 10, 10}, "the first scene's image"));
        KEEL_CHECK_EQ(renderer->lastFrameStats().imagesHeld, 1u);
    } // the scene closed: its store and its lists are gone, the renderer is not
    auto store = std::make_shared<ImageStore>();
    auto made = store->create(solid(200, 200, {10, 240, 10}));
    KEEL_REQUIRE(made.ok());
    DisplayList list;
    list.setImageStore(store);
    {
        Painter p(list, {0.0f, 0.0f, 200.0f, 200.0f});
        p.drawImage(made.value(), {0.0f, 0.0f, 200.0f, 200.0f}, {0.0f, 0.0f, 200.0f, 200.0f});
    }
    KEEL_CHECK(solidAt(render(*renderer, list, 200, 200), 0, 0, 200, 200, {10, 240, 10}, "the next scene's image"));
    KEEL_CHECK_EQ(renderer->lastFrameStats().imageRefusals, 0u);
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesHeld, 1u);
    KEEL_CHECK(store->status(made.value()).ok());
}

KEEL_TEST(gpu_a_renderer_s_own_images_and_a_store_s_share_the_atlas) {
    base::NonRealtime nrt;
    auto renderer = softwareRenderer(nrt);
    KEEL_REQUIRE(renderer != nullptr);
    auto own = renderer->createImage(solid(16, 16, {200, 100, 0}));
    KEEL_REQUIRE(own.ok());
    KEEL_CHECK_FALSE(isStoreImage(own.value()));
    auto store = std::make_shared<ImageStore>();
    auto stored = store->create(solid(16, 16, {0, 100, 200}));
    KEEL_REQUIRE(stored.ok());
    DisplayList list;
    list.setImageStore(store);
    {
        Painter p(list, {0.0f, 0.0f, 40.0f, 20.0f});
        p.drawImage(own.value(), {0.0f, 0.0f, 16.0f, 16.0f}, {0.0f, 0.0f, 16.0f, 16.0f});
        p.drawImage(stored.value(), {20.0f, 0.0f, 16.0f, 16.0f}, {0.0f, 0.0f, 16.0f, 16.0f});
    }
    image::Image shot = render(*renderer, list, 40, 20);
    KEEL_REQUIRE(!shot.empty());
    KEEL_CHECK(solidAt(shot, 0, 0, 16, 16, {200, 100, 0}, "the renderer's own"));
    KEEL_CHECK(solidAt(shot, 20, 0, 16, 16, {0, 100, 200}, "the store's"));
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesHeld, 2u);
    // The store's image changes only through the store: the renderer's calls leave it alone.
    KEEL_CHECK(renderer->updateImage(stored.value(), solid(16, 16, {1, 1, 1})).error().is(base::BaseError::InvalidArgument));
    renderer->destroyImage(stored.value());
    shot = render(*renderer, list, 40, 20);
    KEEL_CHECK(solidAt(shot, 20, 0, 16, 16, {0, 100, 200}, "the store's, after the renderer was asked to drop it"));
    KEEL_CHECK_EQ(renderer->lastFrameStats().imagesHeld, 2u);
}
