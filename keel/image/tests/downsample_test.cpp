#include <keel/image/image.hpp>
#include <keel/testing/test.hpp>

using namespace keel;
KEEL_TEST(image_artwork_downsample_filters_alpha_without_hidden_rgb_bleed) {
    base::NonRealtime nrt;
    image::Image source(2, 1, image::PixelFormat::Rgba8);
    auto p = source.pixels();
    p[0] = 255;
    p[1] = 0;
    p[2] = 0;
    p[3] = 255;
    p[4] = 0;
    p[5] = 255;
    p[6] = 255;
    p[7] = 0;
    auto result = image::downsampleRgba(nrt, source, 1, 1);
    KEEL_REQUIRE(result.ok());
    const auto* out = result.value().pixel(0, 0);
    KEEL_CHECK_EQ(out[0], 255);
    KEEL_CHECK_EQ(out[1], 0);
    KEEL_CHECK_EQ(out[2], 0);
    KEEL_CHECK_EQ(out[3], 128);
    source.fill(0);
    source.pixel(0, 0)[0] = 255; // invisible red stays invisible and canonical transparent
    result = image::downsampleRgba(nrt, source, 1, 1);
    KEEL_REQUIRE(result.ok());
    for (auto v : result.value().pixels()) {
        KEEL_CHECK_EQ(v, 0);
    }
}

KEEL_TEST(image_artwork_downsample_has_independent_noninteger_area_reference) {
    base::NonRealtime nrt;
    image::Image source(3, 2, image::PixelFormat::Rgba8);
    // Red columns [0, 60, 240], blue rows [30, 150]; area 3/2 per destination column.
    for (std::uint32_t y = 0; y < 2; ++y) {
        for (std::uint32_t x = 0; x < 3; ++x) {
            auto* p = source.pixel(x, y);
            p[0] = x == 0 ? 0 : x == 1 ? 60 : 240;
            p[2] = y == 0 ? 30 : 150;
            p[3] = 255;
        }
    }
    auto result = image::downsampleRgba(nrt, source, 2, 1);
    KEEL_REQUIRE(result.ok());
    KEEL_CHECK_EQ(result.value().pixel(0, 0)[0], 20);
    KEEL_CHECK_EQ(result.value().pixel(1, 0)[0], 180);
    for (std::uint32_t x = 0; x < 2; ++x) {
        KEEL_CHECK_EQ(result.value().pixel(x, 0)[2], 90);
        KEEL_CHECK_EQ(result.value().pixel(x, 0)[3], 255);
    }
    auto same = image::downsampleRgba(nrt, source, 3, 2);
    KEEL_REQUIRE(same.ok());
    KEEL_CHECK_EQ(image::compare(source, same.value(), 0).differingFraction, 0.0);
}

KEEL_TEST(image_artwork_downsample_rejects_empty_gray_zero_and_enlargement) {
    base::NonRealtime nrt;
    const image::Image rgba(4, 4, image::PixelFormat::Rgba8), gray(4, 4, image::PixelFormat::Gray8);
    KEEL_CHECK(!image::downsampleRgba(nrt, {}, 1, 1).ok());
    KEEL_CHECK(!image::downsampleRgba(nrt, gray, 1, 1).ok());
    KEEL_CHECK(!image::downsampleRgba(nrt, rgba, 0, 1).ok());
    KEEL_CHECK(!image::downsampleRgba(nrt, rgba, 8, 1).ok());
    KEEL_CHECK(!image::downsampleRgba(nrt, rgba, 1, 8).ok());
    const image::Image tooWide(16385, 1, image::PixelFormat::Rgba8);
    auto excessive = image::downsampleRgba(nrt, tooWide, 16385, 1);
    KEEL_CHECK(!excessive.ok());
}
