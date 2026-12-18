// keel::image: bitmaps, the PNG round trip through the vendored codecs, and the guards on
// untrusted input (size limits, corrupt data, unknown formats).

#include <keel/image/image.hpp>
#include <keel/testing/test.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

using namespace keel;
using namespace keel::image;

namespace {

Image gradientImage(std::uint32_t w, std::uint32_t h) {
    Image img(w, h, PixelFormat::Rgba8);
    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < w; ++x) {
            std::uint8_t* p = img.pixel(x, y);
            p[0] = static_cast<std::uint8_t>(x * 255 / (w - 1));
            p[1] = static_cast<std::uint8_t>(y * 255 / (h - 1));
            p[2] = static_cast<std::uint8_t>((x + y) & 0xff);
            p[3] = static_cast<std::uint8_t>(255 - (x & 0x7f));
        }
    }
    return img;
}

} // namespace

KEEL_TEST(image_layout) {
    Image img(3, 2, PixelFormat::Rgba8);
    KEEL_CHECK_EQ(img.stride(), std::size_t{12});
    KEEL_CHECK_EQ(img.sizeBytes(), std::size_t{24});
    KEEL_CHECK_EQ(img.pixel(2, 1) - img.pixels().data(), std::ptrdiff_t{20});
    Image gray(4, 4, PixelFormat::Gray8);
    KEEL_CHECK_EQ(gray.bytesPerPixel(), 1u);
    gray.fill(7);
    KEEL_CHECK_EQ(*gray.pixel(3, 3), std::uint8_t{7});
}

KEEL_TEST(image_png_round_trip_is_lossless) {
    base::NonRealtime nrt;
    const Image original = gradientImage(37, 23);
    std::vector<std::byte> png;
    KEEL_REQUIRE(encodePng(nrt, original, png).ok());
    KEEL_CHECK(png.size() > 8);
    KEEL_CHECK_EQ(static_cast<int>(png[1]), static_cast<int>('P'));
    auto decoded = decode(nrt, png);
    KEEL_REQUIRE(decoded.ok());
    const Difference d = compare(original, decoded.value(), 0);
    KEEL_CHECK(d.comparable);
    KEEL_CHECK_EQ(d.maxChannelDelta, 0u);
    KEEL_CHECK_EQ(d.differingFraction, 0.0);
}

KEEL_TEST(image_decode_to_gray_averages) {
    base::NonRealtime nrt;
    Image white(2, 2, PixelFormat::Rgba8);
    white.fill(255);
    std::vector<std::byte> png;
    KEEL_REQUIRE(encodePng(nrt, white, png).ok());
    auto gray = decode(nrt, png, PixelFormat::Gray8);
    KEEL_REQUIRE(gray.ok());
    KEEL_CHECK_EQ(gray.value().format() == PixelFormat::Gray8, true);
    KEEL_CHECK_EQ(*gray.value().pixel(1, 1), std::uint8_t{255});
}

KEEL_TEST(image_rejects_bad_input) {
    base::NonRealtime nrt;
    const std::byte garbage[] = {std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}, std::byte{5}, std::byte{6}};
    auto unknown = decode(nrt, garbage);
    KEEL_CHECK(!unknown.ok());
    KEEL_CHECK(unknown.error().is(base::BaseError::Unsupported));

    auto empty = decode(nrt, std::span<const std::byte>{});
    KEEL_CHECK(!empty.ok());

    // A valid header followed by truncated data.
    const Image original = gradientImage(16, 16);
    std::vector<std::byte> png;
    KEEL_REQUIRE(encodePng(nrt, original, png).ok());
    std::vector<std::byte> truncated(png.begin(), png.begin() + 40);
    auto corrupt = decode(nrt, truncated);
    KEEL_CHECK(!corrupt.ok());
}

KEEL_TEST(image_enforces_limits_before_decoding) {
    base::NonRealtime nrt;
    const Image original = gradientImage(64, 8);
    std::vector<std::byte> png;
    KEEL_REQUIRE(encodePng(nrt, original, png).ok());
    DecodeLimits limits;
    limits.maxWidth = 32;
    auto tooWide = decode(nrt, png, PixelFormat::Rgba8, limits);
    KEEL_CHECK(!tooWide.ok());
    KEEL_CHECK(tooWide.error().is(base::BaseError::Capacity));
    limits.maxWidth = 64;
    limits.maxPixels = 100;
    auto tooMany = decode(nrt, png, PixelFormat::Rgba8, limits);
    KEEL_CHECK(!tooMany.ok());
    limits.maxPixels = 512;
    KEEL_CHECK(decode(nrt, png, PixelFormat::Rgba8, limits).ok());
}

KEEL_TEST(image_compare_reports_differences) {
    Image a = gradientImage(8, 8);
    Image b = gradientImage(8, 8);
    b.pixel(3, 3)[0] = static_cast<std::uint8_t>(b.pixel(3, 3)[0] ^ 0x10);
    const Difference d = compare(a, b, 4);
    KEEL_CHECK(d.comparable);
    KEEL_CHECK_EQ(d.maxChannelDelta, 16u);
    KEEL_CHECK_NEAR(d.differingFraction, 1.0 / 64.0, 1e-12);
    const Difference sizes = compare(a, Image(4, 4, PixelFormat::Rgba8), 0);
    KEEL_CHECK(!sizes.comparable);
    KEEL_CHECK_EQ(sizes.differingFraction, 1.0);
}
