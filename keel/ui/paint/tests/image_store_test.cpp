// The image store an editor's pictures live in (keel/ui/paint/image_store.hpp): the copy it keeps,
// ids no two images in the process share, updates in place, what it refuses at once, what it is told
// by renderers, and the display list naming the store and recording where each image lands.
// Rendering is keel_ui_gpu_tests' and keel_ui_core_tests' business.

#include <keel/image/image.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/paint/image_store.hpp>
#include <keel/ui/paint/painter.hpp>

#include <cstdint>
#include <memory>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

image::Image filled(std::uint32_t width, std::uint32_t height, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    image::Image img(width, height, image::PixelFormat::Rgba8);
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            std::uint8_t* p = img.pixel(x, y);
            p[0] = r;
            p[1] = g;
            p[2] = b;
            p[3] = 255;
        }
    }
    return img;
}

} // namespace

KEEL_TEST(ui_image_store_keeps_a_copy_under_an_id_nothing_else_carries) {
    ImageStore store;
    image::Image picture = filled(3, 2, 10, 20, 30);
    auto first = store.create(picture);
    KEEL_REQUIRE(first.ok());
    const ImageId a = first.value();
    KEEL_CHECK(isStoreImage(a));
    KEEL_CHECK(store.contains(a));
    KEEL_CHECK_EQ(store.size(), std::size_t{1});
    KEEL_CHECK_EQ(store.bytes(), std::size_t{3 * 2 * 4});
    KEEL_CHECK(store.status(a).ok());
    // The store holds a copy: what the editor does to its own bitmap afterwards changes nothing here.
    picture.pixel(0, 0)[0] = 99;
    KEEL_REQUIRE(store.pixels(a) != nullptr);
    KEEL_CHECK_EQ(static_cast<int>(store.pixels(a)->pixel(0, 0)[0]), 10);
    KEEL_CHECK_EQ(static_cast<int>(store.pixels(a)->pixel(2, 1)[2]), 30);

    const std::uint64_t before = store.version();
    auto second = store.create(filled(1, 1, 1, 2, 3)); // an rvalue is taken, not copied
    KEEL_REQUIRE(second.ok());
    const ImageId b = second.value();
    KEEL_CHECK(b != a);
    KEEL_CHECK(b > a); // ids only grow, so the store's entries stay in id order by appending
    KEEL_CHECK(store.version() != before);
    KEEL_CHECK_EQ(store.entries().size(), std::size_t{2});
    KEEL_CHECK_EQ(store.entries()[0].id, a);
    KEEL_CHECK_EQ(store.entries()[1].id, b);

    // Another store never hands out an id this one did, so an id carried to the wrong scene names
    // nothing there, and a renderer tells the two stores apart by their serials.
    ImageStore other;
    auto elsewhere = other.create(filled(1, 1, 0, 0, 0));
    KEEL_REQUIRE(elsewhere.ok());
    KEEL_CHECK(elsewhere.value() != a && elsewhere.value() != b);
    KEEL_CHECK_FALSE(store.contains(elsewhere.value()));
    KEEL_CHECK_FALSE(other.contains(a));
    KEEL_CHECK(other.serial() != store.serial());
}

KEEL_TEST(ui_image_store_updates_in_place_and_says_what_changed) {
    ImageStore store;
    std::vector<ImageId> told;
    store.setChangeHandler([&told](ImageId id) { told.push_back(id); });
    auto created = store.create(filled(4, 2, 255, 0, 0));
    KEEL_REQUIRE(created.ok());
    const ImageId id = created.value();
    KEEL_CHECK(told.empty()); // nothing has drawn a new image yet
    const std::uint64_t generation = store.entries()[0].generation;
    const std::uint8_t* storage = store.pixels(id)->pixels().data();

    // Same size: the kept copy's storage is reused, the generation moves, the owner hears of it.
    const std::uint64_t version = store.version();
    KEEL_REQUIRE(store.update(id, filled(4, 2, 0, 255, 0)).ok());
    KEEL_CHECK(store.pixels(id)->pixels().data() == storage);
    KEEL_CHECK_EQ(static_cast<int>(store.pixels(id)->pixel(3, 1)[1]), 255);
    KEEL_CHECK_EQ(static_cast<int>(store.pixels(id)->pixel(3, 1)[0]), 0);
    KEEL_CHECK(store.entries()[0].generation != generation);
    KEEL_CHECK(store.version() != version);
    KEEL_REQUIRE_EQ(told.size(), std::size_t{1});
    KEEL_CHECK_EQ(told[0], id);

    // Another size is allowed.
    KEEL_REQUIRE(store.update(id, filled(6, 3, 0, 0, 255)).ok());
    KEEL_CHECK_EQ(store.pixels(id)->width(), 6u);
    KEEL_CHECK_EQ(store.pixels(id)->height(), 3u);
    KEEL_CHECK_EQ(told.size(), std::size_t{2});

    // A refused update leaves the old pixels, the generation and the owner alone.
    const std::uint64_t kept = store.entries()[0].generation;
    const auto gray = store.update(id, image::Image(6, 3, image::PixelFormat::Gray8));
    KEEL_CHECK(gray.error().is(base::BaseError::InvalidArgument));
    KEEL_CHECK_EQ(store.entries()[0].generation, kept);
    KEEL_CHECK_EQ(static_cast<int>(store.pixels(id)->pixel(5, 2)[2]), 255);
    KEEL_CHECK_EQ(told.size(), std::size_t{2});
    KEEL_CHECK(store.update(id ^ 1u, filled(1, 1, 0, 0, 0)).error().is(base::BaseError::InvalidArgument));

    // Released: gone, said so once, and its id is never handed out again.
    store.release(id);
    KEEL_CHECK_FALSE(store.contains(id));
    KEEL_CHECK(store.pixels(id) == nullptr);
    KEEL_CHECK(store.status(id).error().is(base::BaseError::InvalidArgument));
    KEEL_CHECK_EQ(store.size(), std::size_t{0});
    KEEL_REQUIRE_EQ(told.size(), std::size_t{3});
    KEEL_CHECK_EQ(told[2], id);
    store.release(id);
    KEEL_CHECK_EQ(told.size(), std::size_t{3});
    auto again = store.create(filled(4, 2, 255, 0, 0));
    KEEL_REQUIRE(again.ok());
    KEEL_CHECK(again.value() != id);
}

KEEL_TEST(ui_image_store_refuses_at_once_what_no_editor_window_could_draw) {
    ImageStore store;
    KEEL_CHECK(store.create(image::Image{}).error().is(base::BaseError::InvalidArgument));
    KEEL_CHECK(store.create(image::Image(4, 4, image::PixelFormat::Gray8)).error().is(base::BaseError::InvalidArgument));
    // The default image atlas is 2 048 a side and keeps a pixel of border around every image.
    KEEL_CHECK(store.create(filled(ImageStore::kMaxSide + 1, 1, 0, 0, 0)).error().is(base::BaseError::Capacity));
    KEEL_CHECK(store.create(filled(1, ImageStore::kMaxSide + 1, 0, 0, 0)).error().is(base::BaseError::Capacity));
    auto widest = store.create(filled(ImageStore::kMaxSide, 1, 0, 0, 0));
    KEEL_REQUIRE(widest.ok());
    KEEL_CHECK(store.update(widest.value(), filled(ImageStore::kMaxSide + 1, 1, 0, 0, 0)).error().is(base::BaseError::Capacity));
    KEEL_CHECK_EQ(store.size(), std::size_t{1});

    // What fits on its own can still find a renderer's atlas full: the renderer says so, and the
    // store answers Capacity until one places it. Each change is passed on once.
    std::vector<ImageId> told;
    store.setChangeHandler([&told](ImageId id) { told.push_back(id); });
    const ImageId id = widest.value();
    KEEL_CHECK(store.status(id).ok());
    store.reportPlacement(id, false);
    KEEL_CHECK(store.status(id).error().is(base::BaseError::Capacity));
    store.reportPlacement(id, false);
    KEEL_CHECK_EQ(told.size(), std::size_t{1});
    store.reportPlacement(id, true);
    KEEL_CHECK(store.status(id).ok());
    KEEL_CHECK_EQ(told.size(), std::size_t{2});
    store.reportPlacement(id ^ 1u, false); // not this store's: ignored
    KEEL_CHECK_EQ(told.size(), std::size_t{2});
}

KEEL_TEST(ui_display_list_names_its_image_store_and_where_each_image_lands) {
    auto store = std::make_shared<ImageStore>();
    auto created = store->create(filled(8, 4, 1, 2, 3));
    KEEL_REQUIRE(created.ok());
    DisplayList list;
    KEEL_CHECK(list.imageStore() == nullptr);
    list.setImageStore(store);
    Painter p(list, {0.0f, 0.0f, 100.0f, 50.0f});
    p.translate(10.0f, 5.0f);
    p.clipRect({0.0f, 0.0f, 30.0f, 100.0f});
    p.drawImage(created.value(), {4.0f, 2.0f, 40.0f, 20.0f}, {0.0f, 0.0f, 8.0f, 4.0f});
    KEEL_REQUIRE_EQ(list.images().size(), std::size_t{1});
    const ImageDraw& draw = list.images()[0];
    KEEL_CHECK_EQ(draw.image, created.value());
    // In list space: moved by (10, 5), cut at the clip's right edge, x = 40.
    KEEL_CHECK_NEAR(draw.bounds.x, 14.0f, 1e-5f);
    KEEL_CHECK_NEAR(draw.bounds.y, 7.0f, 1e-5f);
    KEEL_CHECK_NEAR(draw.bounds.width, 26.0f, 1e-5f);
    KEEL_CHECK_NEAR(draw.bounds.height, 20.0f, 1e-5f);
    // A cleared list keeps the store it names: the next recording draws the same images.
    list.clear();
    KEEL_CHECK(list.imageStore() == store);
    KEEL_CHECK_EQ(list.images().size(), std::size_t{0});
}
