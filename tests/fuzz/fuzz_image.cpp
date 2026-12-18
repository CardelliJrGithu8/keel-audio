// Fuzz target: the image decoders (PNG, JPEG, BMP, TGA, GIF, PSD, PNM) on arbitrary bytes, with
// limits small enough that a lying header cannot ask for gigabytes.
#include <keel/image/image.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace keel;
    static const base::NonRealtime nrt;
    image::DecodeLimits limits;
    limits.maxWidth = 4096;
    limits.maxHeight = 4096;
    limits.maxPixels = std::uint64_t{4} << 20;
    const std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(data), size);
    static_cast<void>(image::decode(nrt, bytes, image::PixelFormat::Rgba8, limits));
    static_cast<void>(image::decode(nrt, bytes, image::PixelFormat::Gray8, limits));
    return 0;
}
