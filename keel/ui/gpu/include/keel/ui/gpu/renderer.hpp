#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/image/image.hpp>
#include <keel/ui/paint/display_list.hpp>
#include <keel/ui/text/font.hpp>

#include <cstdint>
#include <memory>
#include <optional>

// The renderer (docs/UI_DESIGN.md §4, docs/adr/0011): consumes display lists and paints them
// into targets. Shapes become anti-aliased coverage on the CPU (exact-area masks for paths and
// strokes, analytic edges for rectangles, signed distances for rounded rectangles) and the GPU
// composites instanced quads, so output is the same on every backend up to blending precision.
// Backends: Direct3D 11 (Windows); Metal follows (ROADMAP M11). Threads: Control (UI thread);
// a renderer and its targets belong to one thread.

namespace keel::ui::gpu {

enum class Backend : std::uint8_t {
    Default,    ///< the platform's hardware backend, and its software rasteriser when no hardware device can be made
    Direct3D11, ///< Windows, hardware or nothing
    Software,   ///< the platform's software rasteriser (WARP on Windows): deterministic, for tests
};

/// What a renderer's error means to whoever asked for the frame: base::Error::code in Domain::Ui.
enum class GpuFault : std::uint32_t {
    Failed = 1,     ///< a call failed; the target renders whole next time, and the next frame may well succeed
    DeviceLost = 2, ///< the graphics device was removed or reset and could not be made again yet (Renderer::recreateDevice)
};

/// Whether `error` is a renderer's DeviceLost.
[[nodiscard]] constexpr bool isDeviceLost(const base::Error& error) noexcept {
    return error.domain == base::Domain::Ui && error.code == static_cast<std::uint32_t>(GpuFault::DeviceLost);
}

struct RendererOptions {
    Backend backend = Backend::Default;
    bool debugLayer = false;           ///< API validation (development only)
    /// The smallest side of the 8-bit coverage atlas page (paths, strokes, glyphs). The page follows
    /// the target: its transient half holds one target's worth of coverage (1080p keeps 2 048, 4K
    /// takes 4 096), and a frame that still spills it grows it once more, up to the maximum
    /// (docs/UI_DESIGN.md §4). A maximum equal to the size pins it.
    std::uint32_t coverageAtlasSize = 2048;
    std::uint32_t coverageAtlasMaxSize = 4096; ///< 16 MB of coverage; 8 192 (64 MB) for 5K targets or many masks
    /// Side of the RGBA image atlas page. ImageStore::kMaxSide is this default less the border, so a
    /// smaller page can refuse an editor's image the store accepted (ImageStore::status).
    std::uint32_t imageAtlasSize = 2048;
    /// Large shapes (above 512 px) are rasterised as tiles this wide and this tall (M33,
    /// docs/UI_DESIGN.md §3): the tiles no edge crosses are drawn as rectangles, no mask and no
    /// upload, and the tiles an edge crosses alone go through the atlas. Square by default: along a
    /// steep edge the stored area grows with the width, along a shallow one with the height. 8 at
    /// least each; both 0 keeps the dense masks.
    std::uint32_t coverageTileWidth = 32;
    std::uint32_t coverageTileHeight = 32;
    /// The longest side a target may have: one asked for beyond it is refused before the device hears of
    /// it. The default is the most Direct3D 11 makes. It is a limit and not a formality: asked for a
    /// 40 000 pixel swap chain, the software device did not refuse - it was removed (DXGI_ERROR_DEVICE_REMOVED
    /// at the next present, measured 2026-11-12), which is how the device-loss test loses a device.
    std::uint32_t maxTargetSide = 16384;
};

struct RenderParams {
    float scale = 1.0f;      ///< device pixels per list unit
    Color clearColor;        ///< straight alpha; the target is cleared to it first
    bool clear = true;
    /// The part of the target to render, in list units; unset for the whole target. Only the
    /// region is cleared and drawn (every command is clipped to it, at its pixel edges) and the
    /// pixels outside keep what the target held, so a scene's damage rectangle makes a correct
    /// frame at the cost of that rectangle. A window target presents the region as its dirty
    /// rectangle. A new or resized target renders whole once first (docs/UI_DESIGN.md §4).
    std::optional<Rect> region;
    /// Whether glyph runs are drawn. Without them the frame is everything the text sits on, pixel for
    /// pixel: how text is measured against what is rendered under it (docs/VISUAL_SYSTEM.md §9).
    bool text = true;
};

struct FrameStats {
    std::uint32_t commands = 0;
    std::uint32_t instances = 0;
    std::uint32_t drawCalls = 0;
    std::uint32_t layers = 0;
    std::uint32_t rasterizations = 0; ///< coverage masks rasterised (atlas misses)
    std::uint32_t atlasResets = 0;    ///< coverage atlas full: every mask re-rasterised
    std::uint32_t atlasRebuilds = 0;  ///< the frame was built twice because the atlas reset in the middle of it
    std::uint32_t atlasRefusals = 0;  ///< masks left undrawn because the atlas could not hold them
    std::uint32_t atlasSpills = 0;    ///< large masks the transient half could not hold (they took persistent space; the atlas grows next frame while it may)
    std::uint32_t coverageAtlasSize = 0; ///< the coverage atlas side this frame drew from
    std::uint32_t interiorRects = 0;   ///< large shapes' uniform tile segments drawn as rectangles (M33)
    std::uint32_t coverageTiles = 0;   ///< large shapes' mixed tile segments stored in the atlas
    std::uint64_t coverageBytesUploaded = 0;
    std::uint32_t imagesUploaded = 0;  ///< image-store images written into the image atlas this frame, placed or rewritten
    std::uint32_t imagesHeld = 0;      ///< images the image atlas holds after this frame's upload, the renderer's own and every store's
    std::uint32_t imageRefusals = 0;   ///< image draws left out because the image atlas had no room for their image
    double buildMillis = 0.0;  ///< the list's images brought up to date, then display list to instances (CPU)
    double submitMillis = 0.0; ///< API calls (CPU)
    IntRect region;            ///< the device pixels this frame rendered (the whole target unless a region was given)
    bool partial = false;      ///< the frame rendered less than the whole target
};

/// A surface the renderer draws into: offscreen (readable back) or a window's swap chain.
class RenderTarget {
public:
    virtual ~RenderTarget() = default;
    [[nodiscard]] virtual std::uint32_t width() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t height() const noexcept = 0;
};

class Renderer {
public:
    [[nodiscard]] static base::Result<std::unique_ptr<Renderer>> create(const base::NonRealtime& nrt,
                                                                        const RendererOptions& options = {});
    virtual ~Renderer() = default;

    // ---- targets ---------------------------------------------------------------------------
    [[nodiscard]] virtual base::Result<std::unique_ptr<RenderTarget>> createOffscreenTarget(std::uint32_t width,
                                                                                            std::uint32_t height) = 0;
    /// `nativeWindow` is an HWND on Windows. The target presents with present().
    [[nodiscard]] virtual base::Result<std::unique_ptr<RenderTarget>> createWindowTarget(void* nativeWindow,
                                                                                         std::uint32_t width,
                                                                                         std::uint32_t height) = 0;
    [[nodiscard]] virtual base::Status resizeTarget(RenderTarget& target, std::uint32_t width, std::uint32_t height) = 0;

    // ---- images ----------------------------------------------------------------------------
    // Two kinds of image share one atlas. An editor's pictures belong in its scene's ImageStore
    // (Scene::images(), keel/ui/paint/image_store.hpp): render() uploads them from the store the
    // list names, so every renderer that draws the scene holds them. These three are the renderer's
    // own, for whoever owns the renderer: only this renderer can draw them, and they go with it.
    /// Copies `image` (straight alpha) into the image atlas; the id is used by Painter::drawImage.
    [[nodiscard]] virtual base::Result<ImageId> createImage(const image::Image& image) = 0;
    /// Refuses a store's id (isStoreImage): the store's images change through the store.
    [[nodiscard]] virtual base::Status updateImage(ImageId id, const image::Image& image) = 0;
    /// Ignores a store's id.
    virtual void destroyImage(ImageId id) = 0;

    // ---- text --------------------------------------------------------------------------------
    /// The rasteriser glyph runs are drawn with; runs are skipped while none is set. The
    /// renderer keeps the pointer; the owner keeps it alive.
    virtual void setGlyphRasterizer(text::GlyphRasterizer* rasterizer) noexcept = 0;

    // ---- frames ----------------------------------------------------------------------------
    /// Renders `list`. Before anything is drawn, the image atlas is brought up to date with the
    /// store the list names (DisplayList::imageStore): images this renderer has not seen are
    /// placed, changed ones written again, released ones and those of stores that no longer exist
    /// removed. A store's image the atlas has no room for draws as nothing, is counted in
    /// FrameStats::imageRefusals and reported to the store (ImageStore::status).
    [[nodiscard]] virtual base::Status render(const DisplayList& list, RenderTarget& target, const RenderParams& params) = 0;
    /// Shows the last render of a window target; no-op for offscreen targets. After a partial
    /// render only its region is presented (the dirty rectangle), and nothing at all when the
    /// region was empty.
    [[nodiscard]] virtual base::Status present(RenderTarget& target, bool vsync) = 0;
    /// Waits for the GPU and returns the target's pixels as straight-alpha RGBA.
    [[nodiscard]] virtual base::Result<image::Image> readback(RenderTarget& target) = 0;
    /// Blocks until every submitted command has executed (benchmarks and tests).
    virtual void finish() = 0;

    [[nodiscard]] virtual const FrameStats& lastFrameStats() const noexcept = 0;
    [[nodiscard]] virtual const char* adapterName() const noexcept = 0;
    /// The backend in use, which for Backend::Default is Software when it fell back.
    [[nodiscard]] virtual Backend backend() const noexcept = 0;

    // ---- a device that goes away -------------------------------------------------------------
    // A graphics device can be taken from a running program: a driver is updated or crashes, a laptop
    // changes adapter, a remote session connects. Every call on it then fails for good. The renderer
    // notices - at the start of each render, and from the result of each present, resize and map - and
    // makes the device again by itself, falling back from hardware to the software rasteriser under
    // Backend::Default. Nothing a caller holds becomes invalid: a target is made again at its next
    // render and draws whole, and every image, the renderer's own (createImage) and each store's, is
    // uploaded again from the copy the renderer keeps. While no device can be made, render() fails with
    // GpuFault::DeviceLost and tries again no more often than once a second (docs/adr/0059).
    /// Drops the device and everything made on it and makes them again, at once: what the renderer does
    /// by itself when the system reports the device gone. For an owner that knows better than the
    /// system, and for tests, which have no other way to lose a device. A target's pixels are not
    /// kept: read one back before, or render it again after.
    [[nodiscard]] virtual base::Status recreateDevice() { return {}; }
    /// How many times the device has been made again since the renderer was created.
    [[nodiscard]] virtual std::uint32_t deviceRecoveries() const noexcept { return 0; }
    /// The platform's own code for the last device loss (an HRESULT on Windows); 0 when there was none.
    [[nodiscard]] virtual std::uint32_t lastPlatformError() const noexcept { return 0; }
};

} // namespace keel::ui::gpu
