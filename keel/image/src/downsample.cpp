#include <keel/image/image.hpp>

#include <algorithm>
#include <cmath>
#include <utility>

namespace keel::image {
base::Result<Image> downsampleRgba(const base::NonRealtime&, const Image& source, std::uint32_t width,
                                   std::uint32_t height) {
    if (source.empty() || source.format() != PixelFormat::Rgba8 || width == 0 || height == 0 ||
        width > source.width() || height > source.height()) {
        return base::baseError(base::BaseError::InvalidArgument,
                               "artwork downsample requires RGBA and a nonempty smaller size");
    }
    constexpr DecodeLimits limits;
    if (width > limits.maxWidth || height > limits.maxHeight ||
        static_cast<std::uint64_t>(width) * height > limits.maxPixels) {
        return base::baseError(base::BaseError::Capacity, "artwork downsample exceeds image limits");
    }
    Image out(width, height, PixelFormat::Rgba8);
    const double sx = static_cast<double>(source.width()) / width;
    const double sy = static_cast<double>(source.height()) / height;
    const auto byte = [](double v) {
        return static_cast<std::uint8_t>(std::clamp(std::lround(v), 0l, 255l));
    };
    for (std::uint32_t y = 0; y < height; ++y) {
        const double top = y * sy, bottom = (y + 1.0) * sy;
        const auto y0 = static_cast<std::uint32_t>(std::floor(top));
        const auto y1 = std::min(source.height(), static_cast<std::uint32_t>(std::ceil(bottom)));
        for (std::uint32_t x = 0; x < width; ++x) {
            const double left = x * sx, right = (x + 1.0) * sx;
            const auto x0 = static_cast<std::uint32_t>(std::floor(left));
            const auto x1 = std::min(source.width(), static_cast<std::uint32_t>(std::ceil(right)));
            double alpha = 0.0, rgb[3] = {};
            for (std::uint32_t iy = y0; iy < y1; ++iy) {
                const double wy =
                    std::max(0.0, std::min(bottom, iy + 1.0) - std::max(top, static_cast<double>(iy)));
                for (std::uint32_t ix = x0; ix < x1; ++ix) {
                    const double wx =
                        std::max(0.0, std::min(right, ix + 1.0) - std::max(left, static_cast<double>(ix)));
                    const auto* in = source.pixel(ix, iy);
                    const double a = wx * wy * in[3];
                    alpha += a;
                    for (int c = 0; c < 3; ++c) {
                        rgb[c] += a * in[c];
                    }
                }
            }
            auto* dest = out.pixel(x, y);
            dest[3] = byte(alpha / (sx * sy));
            for (int c = 0; c < 3; ++c) {
                dest[c] = alpha > 0.0 && dest[3] != 0 ? byte(rgb[c] / alpha) : 0;
            }
        }
    }
    return out;
}
} // namespace keel::image
