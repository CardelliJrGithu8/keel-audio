#include <keel/ui/gpu/renderer.hpp>

#include "renderer_backends.hpp"

#include <keel/base/platform.hpp>
#include <keel/ui/paint/image_store.hpp>

namespace keel::ui::gpu {

// An editor's image the store accepted must fit the atlas an editor window renders with.
static_assert(ImageStore::kMaxSide + 2 <= RendererOptions{}.imageAtlasSize,
              "ImageStore::kMaxSide must fit the default image atlas with its one-pixel border");

base::Result<std::unique_ptr<Renderer>> Renderer::create(const base::NonRealtime& nrt, const RendererOptions& options) {
    static_cast<void>(nrt);
    if (options.coverageAtlasSize < 256 || options.imageAtlasSize < 256 || options.coverageAtlasSize > 8192 ||
        options.imageAtlasSize > 8192) {
        return base::baseError(base::BaseError::InvalidArgument, "atlas sizes must be within 256..8192");
    }
    if (options.coverageAtlasMaxSize < options.coverageAtlasSize || options.coverageAtlasMaxSize > 8192) {
        return base::baseError(base::BaseError::InvalidArgument, "the coverage atlas maximum must be within its size..8192");
    }
    const bool tiled = options.coverageTileWidth != 0 || options.coverageTileHeight != 0;
    if (tiled && (options.coverageTileWidth < 8 || options.coverageTileWidth > 256 || options.coverageTileHeight < 8 ||
                  options.coverageTileHeight > 256)) {
        return base::baseError(base::BaseError::InvalidArgument, "the coverage tile sides must both be 0 or within 8..256");
    }
#if KEEL_OS_WINDOWS
    switch (options.backend) {
    case Backend::Default:
    case Backend::Direct3D11:
    case Backend::Software:
        return createD3D11Renderer(options);
    }
#endif
    return base::baseError(base::BaseError::Unsupported, "no renderer backend for this platform");
}

} // namespace keel::ui::gpu
