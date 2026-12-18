#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// CPU bitmaps and their codecs (docs/DEPENDENCIES.md: stb_image behind a Keel interface, size
// limits enforced before any decode). Rows are top-down and tightly packed. Threads: Control and
// workers; nothing here is realtime.

namespace keel::image {

enum class PixelFormat : std::uint8_t {
    Gray8 = 1, ///< one byte per pixel: coverage or luminance
    Rgba8 = 4, ///< four bytes per pixel: sRGB with straight (non-premultiplied) alpha
};

[[nodiscard]] constexpr std::uint32_t bytesPerPixel(PixelFormat format) noexcept {
    return static_cast<std::uint32_t>(format);
}

class Image {
public:
    Image() = default;
    /// A zero-filled image.
    Image(std::uint32_t width, std::uint32_t height, PixelFormat format);

    [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
    [[nodiscard]] std::uint32_t height() const noexcept { return height_; }
    [[nodiscard]] PixelFormat format() const noexcept { return format_; }
    [[nodiscard]] std::uint32_t bytesPerPixel() const noexcept { return image::bytesPerPixel(format_); }
    [[nodiscard]] std::size_t stride() const noexcept { return static_cast<std::size_t>(width_) * bytesPerPixel(); }
    [[nodiscard]] bool empty() const noexcept { return pixels_.empty(); }
    [[nodiscard]] std::size_t sizeBytes() const noexcept { return pixels_.size(); }

    [[nodiscard]] std::span<std::uint8_t> pixels() noexcept { return pixels_; }
    [[nodiscard]] std::span<const std::uint8_t> pixels() const noexcept { return pixels_; }
    [[nodiscard]] std::uint8_t* row(std::uint32_t y) noexcept { return pixels_.data() + y * stride(); }
    [[nodiscard]] const std::uint8_t* row(std::uint32_t y) const noexcept { return pixels_.data() + y * stride(); }
    [[nodiscard]] std::uint8_t* pixel(std::uint32_t x, std::uint32_t y) noexcept { return row(y) + x * bytesPerPixel(); }
    [[nodiscard]] const std::uint8_t* pixel(std::uint32_t x, std::uint32_t y) const noexcept {
        return row(y) + x * bytesPerPixel();
    }

    void fill(std::uint8_t value) noexcept;
    /// Reallocates to a new size and format; contents are zero.
    void reset(std::uint32_t width, std::uint32_t height, PixelFormat format);

private:
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    PixelFormat format_ = PixelFormat::Rgba8;
    std::vector<std::uint8_t> pixels_;
};

struct DecodeLimits {
    std::uint32_t maxWidth = 16384;
    std::uint32_t maxHeight = 16384;
    std::uint64_t maxPixels = std::uint64_t{64} << 20; ///< 64 million (256 MB of RGBA)
};

/// Decodes PNG, JPEG, BMP, TGA, GIF (first frame), PSD or PNM into `format`. Untrusted input:
/// dimensions are checked against `limits` before any pixel is allocated; malformed data yields
/// BaseError::Corrupt, unknown formats BaseError::Unsupported, oversize BaseError::Capacity.
[[nodiscard]] base::Result<Image> decode(const base::NonRealtime& nrt, std::span<const std::byte> encoded,
                                         PixelFormat format = PixelFormat::Rgba8, const DecodeLimits& limits = {});

/// Encodes as PNG (lossless) into `out`, which is cleared first.
[[nodiscard]] base::Status encodePng(const base::NonRealtime& nrt, const Image& image, std::vector<std::byte>& out);

[[nodiscard]] base::Result<Image> load(const base::NonRealtime& nrt, const char* path,
                                       PixelFormat format = PixelFormat::Rgba8, const DecodeLimits& limits = {});
[[nodiscard]] base::Status savePng(const base::NonRealtime& nrt, const char* path, const Image& image);

/// Control-thread artwork preparation: area-filter an Rgba8 image to a smaller size. Filters
/// alpha-weighted sRGB channels, then returns straight alpha; hidden RGB in transparent pixels
/// cannot bleed into an edge. No gamma conversion. No enlargement. Zero/invalid format/size gives
/// InvalidArgument, output beyond the default DecodeLimits gives Capacity. Allocates one output.
[[nodiscard]] base::Result<Image> downsampleRgba(const base::NonRealtime& nrt, const Image& source,
                                               std::uint32_t width, std::uint32_t height);

/// Maximum absolute channel difference and the fraction of pixels differing by more than
/// `channelTolerance`; images of different size or format compare as entirely different.
struct Difference {
    std::uint32_t maxChannelDelta = 0;
    double differingFraction = 0.0;
    bool comparable = false;
};
[[nodiscard]] Difference compare(const Image& a, const Image& b, std::uint32_t channelTolerance) noexcept;

} // namespace keel::image
