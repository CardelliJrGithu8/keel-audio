#include <keel/image/image.hpp>

#include <keel/base/file.hpp>

#include <stb_image.h>
#include <stb_image_write.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace keel::image {

// ---- Image -----------------------------------------------------------------------------------

Image::Image(std::uint32_t width, std::uint32_t height, PixelFormat format) { reset(width, height, format); }

void Image::fill(std::uint8_t value) noexcept { std::fill(pixels_.begin(), pixels_.end(), value); }

void Image::reset(std::uint32_t width, std::uint32_t height, PixelFormat format) {
    width_ = width;
    height_ = height;
    format_ = format;
    pixels_.assign(static_cast<std::size_t>(width) * height * image::bytesPerPixel(format), 0);
}

// ---- codecs ----------------------------------------------------------------------------------

namespace {

struct StbPixels {
    stbi_uc* data = nullptr;
    ~StbPixels() { stbi_image_free(data); }
};

base::Status checkLimits(int width, int height, const DecodeLimits& limits) noexcept {
    if (width <= 0 || height <= 0) {
        return base::baseError(base::BaseError::Corrupt, "image has no pixels");
    }
    const auto w = static_cast<std::uint64_t>(width);
    const auto h = static_cast<std::uint64_t>(height);
    if (w > limits.maxWidth || h > limits.maxHeight || w * h > limits.maxPixels) {
        return base::baseError(base::BaseError::Capacity, "image exceeds the decode limits");
    }
    return {};
}

void appendBytes(void* context, void* data, int size) {
    auto* out = static_cast<std::vector<std::byte>*>(context);
    const auto* bytes = static_cast<const std::byte*>(data);
    out->insert(out->end(), bytes, bytes + size);
}

} // namespace

base::Result<Image> decode(const base::NonRealtime&, std::span<const std::byte> encoded, PixelFormat format,
                           const DecodeLimits& limits) {
    if (encoded.empty() || encoded.size() > static_cast<std::size_t>(INT32_MAX)) {
        return base::baseError(base::BaseError::InvalidArgument, "image data is empty or too large");
    }
    const auto* bytes = reinterpret_cast<const stbi_uc*>(encoded.data());
    const int length = static_cast<int>(encoded.size());
    int width = 0;
    int height = 0;
    int channels = 0;
    if (stbi_info_from_memory(bytes, length, &width, &height, &channels) == 0) {
        return base::baseError(base::BaseError::Unsupported, "image format not recognised");
    }
    KEEL_TRY(checkLimits(width, height, limits));
    const int wanted = static_cast<int>(bytesPerPixel(format));
    StbPixels pixels;
    pixels.data = stbi_load_from_memory(bytes, length, &width, &height, &channels, wanted);
    if (pixels.data == nullptr) {
        return base::baseError(base::BaseError::Corrupt, "image data failed to decode");
    }
    KEEL_TRY(checkLimits(width, height, limits));
    Image image(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), format);
    std::memcpy(image.pixels().data(), pixels.data, image.sizeBytes());
    return image;
}

base::Status encodePng(const base::NonRealtime&, const Image& image, std::vector<std::byte>& out) {
    out.clear();
    if (image.empty() || image.width() > static_cast<std::uint32_t>(INT32_MAX) ||
        image.height() > static_cast<std::uint32_t>(INT32_MAX)) {
        return base::baseError(base::BaseError::InvalidArgument, "image is empty or too large to encode");
    }
    const int ok = stbi_write_png_to_func(&appendBytes, &out, static_cast<int>(image.width()),
                                          static_cast<int>(image.height()), static_cast<int>(image.bytesPerPixel()),
                                          image.pixels().data(), static_cast<int>(image.stride()));
    if (ok == 0) {
        out.clear();
        return base::baseError(base::BaseError::Unknown, "PNG encoding failed");
    }
    return {};
}

base::Result<Image> load(const base::NonRealtime& nrt, const char* path, PixelFormat format, const DecodeLimits& limits) {
    base::File file;
    KEEL_TRY(file.open(nrt, path, base::File::Mode::Read));
    auto size = file.size();
    KEEL_TRY(size);
    if (size.value() > (std::uint64_t{1} << 30)) {
        return base::baseError(base::BaseError::Capacity, "image file larger than 1 GB");
    }
    std::vector<std::byte> bytes(static_cast<std::size_t>(size.value()));
    std::size_t total = 0;
    while (total < bytes.size()) {
        auto read = file.read(std::span<std::byte>(bytes.data() + total, bytes.size() - total));
        KEEL_TRY(read);
        if (read.value() == 0) {
            break;
        }
        total += read.value();
    }
    bytes.resize(total);
    return decode(nrt, bytes, format, limits);
}

base::Status savePng(const base::NonRealtime& nrt, const char* path, const Image& image) {
    std::vector<std::byte> bytes;
    KEEL_TRY(encodePng(nrt, image, bytes));
    base::File file;
    KEEL_TRY(file.open(nrt, path, base::File::Mode::Write));
    std::size_t written = 0;
    while (written < bytes.size()) {
        auto n = file.write(std::span<const std::byte>(bytes.data() + written, bytes.size() - written));
        KEEL_TRY(n);
        if (n.value() == 0) {
            return base::baseError(base::BaseError::Io, "short write");
        }
        written += n.value();
    }
    return file.flush();
}

Difference compare(const Image& a, const Image& b, std::uint32_t channelTolerance) noexcept {
    Difference d;
    if (a.width() != b.width() || a.height() != b.height() || a.format() != b.format() || a.empty()) {
        d.differingFraction = 1.0;
        return d;
    }
    d.comparable = true;
    const std::span<const std::uint8_t> pa = a.pixels();
    const std::span<const std::uint8_t> pb = b.pixels();
    const std::uint32_t bpp = a.bytesPerPixel();
    std::uint64_t differing = 0;
    const std::size_t pixelCount = static_cast<std::size_t>(a.width()) * a.height();
    for (std::size_t i = 0; i < pixelCount; ++i) {
        std::uint32_t worst = 0;
        for (std::uint32_t c = 0; c < bpp; ++c) {
            const int delta = std::abs(static_cast<int>(pa[i * bpp + c]) - static_cast<int>(pb[i * bpp + c]));
            worst = std::max(worst, static_cast<std::uint32_t>(delta));
        }
        d.maxChannelDelta = std::max(d.maxChannelDelta, worst);
        if (worst > channelTolerance) {
            ++differing;
        }
    }
    d.differingFraction = static_cast<double>(differing) / static_cast<double>(pixelCount);
    return d;
}

} // namespace keel::image
