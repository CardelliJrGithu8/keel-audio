#pragma once

#include "atlas.hpp"
#include "image_mirror.hpp"

#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/paint/raster.hpp>
#include <keel/ui/paint/stroke.hpp>

#include <cstdint>
#include <unordered_set>
#include <vector>

// Backend-independent frame building (docs/UI_DESIGN.md §4): a display list becomes a stream
// of instanced quads plus layer steps, atlas uploads and gradient ramps. A backend only has to
// draw instance ranges, switch render targets for layers and upload the dirty atlas regions.
// Threads: Control (UI thread).

namespace keel::ui::gpu::detail {

/// Mirrors the HLSL Instance structure exactly (128 bytes).
struct Instance {
    float rect[4];     ///< target pixels: x, y, width, height (the quad drawn)
    float extra[4];    ///< Coverage: atlas x, y; RoundedRect, SoftRoundedRect, Backdrop: radii tl, tr, br, bl;
                       ///< Image/Layer: source x, y, w, h; LayerEffect: uv scale x, y, content width, height
    float clip[4];     ///< target pixels: x, y, width, height
    float color[4];    ///< premultiplied colour (solid paint, a pattern's first colour, an effect's tint)
    float gradient[4]; ///< linear: x0, y0, x1, y1; radial: cx, cy, radius, 0; pattern: origin x, y, period, angle (target pixels)
    float aux[4];      ///< pattern: second colour, premultiplied; SoftRoundedRect: the shape (inset: the hole);
                       ///< LayerEffect: chromatic shift x, y; Backdrop: source origin x, y and uv scale x, y
    float params[4];   ///< per kind (see ui.hlsl); params[3] is the emission of every kind
    std::uint32_t kind;      ///< ShapeKind
    std::uint32_t paintKind; ///< 0 solid, 1 linear, 2 radial, 3 + PatternKind
    std::uint32_t ramp;      ///< gradient ramp row
    float opacity;
};
static_assert(sizeof(Instance) == 128, "Instance layout is shared with the shaders");

enum class ShapeKind : std::uint32_t {
    Rect = 0,
    RoundedRect = 1,
    Coverage = 2,
    Image = 3,
    Layer = 4,
    RoundedRectStroke = 5,
    SoftRoundedRect = 6, ///< a Gaussian-blurred rounded rectangle, analytic
    LayerEffect = 7,     ///< a layer's effect, composited from the effect texture or the layer itself
    Backdrop = 8,        ///< the blurred capture beneath a rounded rectangle
    SoftArc = 9,         ///< a Gaussian-blurred arc stroke, analytic
    SoftLine = 10,       ///< a Gaussian-blurred straight stroke, analytic
};

/// The first paintKind of the patterns: paintKind = kPatternPaint + PatternKind.
constexpr std::uint32_t kPatternPaint = 3;

constexpr std::uint32_t kRampWidth = 256;
constexpr std::uint32_t kMaxRamps = 256;

/// The side a blur's passes reduce their input by before blurring (1, 2, 4 or 8), so that the
/// blur itself never needs more than about eight texels of sigma: a wide glow costs about what a
/// narrow one does (docs/VISUAL_SYSTEM.md §3).
[[nodiscard]] std::uint32_t blurDownsample(float sigmaPixels) noexcept;
/// The widest blur in device pixels; wider requests are drawn at this width.
constexpr float kMaxBlurPixels = 128.0f;

struct LayerStep {
    IntRect bounds; ///< in the parent target's pixels (for an effect, grown by its reach)
    float opacity = 1.0f;
    LayerEffectKind effect = LayerEffectKind::None;
    float sigma = 0.0f;           ///< Blur, Glow, Shadow: device pixels
    std::uint32_t downsample = 1; ///< Blur, Glow, Shadow: see blurDownsample
};

/// A backdrop's capture: the pixels of the current target it reads, and how they are blurred.
struct BackdropStep {
    IntRect source; ///< in the current target's pixels
    float sigma = 0.0f;
    std::uint32_t downsample = 1;
};

enum class StepKind : std::uint8_t { Draw, BeginLayer, EndLayer, Backdrop };

struct Step {
    StepKind kind = StepKind::Draw;
    std::uint32_t firstInstance = 0;
    std::uint32_t instanceCount = 0; ///< Draw: the range; EndLayer: the effect instance (if any) then the content; Backdrop: one
    std::uint32_t layer = 0;         ///< BeginLayer/EndLayer: index into layers; Backdrop: index into backdrops
};

struct Frame {
    std::vector<Instance> instances;
    std::vector<Step> steps;
    std::vector<LayerStep> layers;
    std::vector<BackdropStep> backdrops;
    std::vector<std::uint8_t> ramps; ///< kRampWidth x rampRows RGBA8 premultiplied
    std::uint32_t rampRows = 0;
    IntRect coverageDirty;
    std::uint64_t coverageGeneration = 0;
    IntRect imageDirty;
    FrameStats stats;

    void clear() noexcept {
        instances.clear();
        steps.clear();
        layers.clear();
        backdrops.clear();
        ramps.clear();
        rampRows = 0;
        coverageDirty = {};
        imageDirty = {};
        stats = {};
    }
};

class FrameBuilder {
public:
    /// The tile large shapes are resolved as, width and height (both 0: dense masks).
    FrameBuilder(CoverageAtlas& coverage, ImageAtlas& images, std::int32_t tileWidth = 32, std::int32_t tileHeight = 32) noexcept
        : coverage_(&coverage), images_(&images), tileWidth_(tileWidth), tileHeight_(tileHeight) {}

    /// Builds `frame` for `list` rendered into a target of the given size at `scale`. With a
    /// `region` (device pixels) every clip is intersected with it, so commands outside it produce
    /// nothing, layers shrink to their part of it, and large masks are rasterised only inside it.
    /// First of all the image atlas is brought up to date with the store the list names
    /// (ImageMirror::sync): every path that renders a list comes through here.
    void build(const DisplayList& list, std::uint32_t targetWidth, std::uint32_t targetHeight, float scale, Frame& frame,
               const IntRect* region = nullptr);
    void setGlyphRasterizer(text::GlyphRasterizer* rasterizer) noexcept { glyphs_ = rasterizer; }
    /// Whether build() draws glyph runs (RenderParams::text).
    void setDrawText(bool draw) noexcept { drawText_ = draw; }
    [[nodiscard]] const ImageMirror& imageMirror() const noexcept { return mirror_; }

    /// The region a partial frame of `list` must render so that `region` comes out right (device
    /// pixels, within `full`): every layer effect and backdrop that touches it reads or paints
    /// beyond it, so the region grows to take each of them whole, until nothing more is touched
    /// (docs/VISUAL_SYSTEM.md §3).
    [[nodiscard]] static IntRect expandRegion(const DisplayList& list, float scale, const IntRect& region, const IntRect& full);

private:
    struct LayerFrame {
        IntRect bounds; ///< in the parent target's pixels
        Point parentOrigin;
        IntRect parentTarget;
        std::uint32_t index = 0;
        std::uint32_t info = 0;  ///< the LayerInfo the layer was pushed with
        Point effectOffset;      ///< the effect's offset in device pixels
        float split = 0.0f;      ///< Pixelate: the block; Chromatic: the split (device pixels)
        bool suppressed = false; ///< empty or inside a suppressed layer: nothing is drawn
    };

    /// One walk over the list into `frame` (cleared first) with the root target `bounds`.
    void pass(const DisplayList& list, const IntRect& bounds, Frame& frame);
    void beginDraw(Frame& frame);
    void endDraw(Frame& frame);
    void fillRect(const Command& c, const DisplayList& list, const Transform& t, Frame& frame);
    void fillRoundedRect(const Command& c, const DisplayList& list, const Transform& t, Frame& frame);
    void strokeRoundedRect(const Command& c, const DisplayList& list, const Transform& t, Frame& frame);
    void fillShape(const Command& c, const DisplayList& list, const Transform& t, bool stroke, Frame& frame);
    void drawImage(const Command& c, const DisplayList& list, const Transform& t, Frame& frame);
    void drawGlyphs(const Command& c, const DisplayList& list, const Transform& t, Frame& frame);
    void pushLayer(const Command& c, const DisplayList& list, const Transform& t, Frame& frame);
    void popLayer(const Command& c, const DisplayList& list, const Transform& t, Frame& frame);
    void fillSoftRoundedRect(const Command& c, const DisplayList& list, const Transform& t, Frame& frame);
    void fillSoftStroke(const Command& c, const DisplayList& list, const Transform& t, Frame& frame);
    void backdrop(const Command& c, const DisplayList& list, const Transform& t, Frame& frame);

    void emitLargeCoverage(const FlatPath& flat, FillRule rule, const Rect& clip, const Paint& paint, const Transform& t,
                           Frame& frame);
    void emitRectInstance(const IntRect& target, const Rect& clip, const Paint& paint, const Transform& t, float coverage,
                          Frame& frame);
    void emitCoverageInstance(const AtlasEntry& entry, const IntRect& target, const Rect& clip, const Paint& paint,
                              const Transform& t, Frame& frame);
    void applyPaint(Instance& inst, const Paint& paint, const Transform& t, Frame& frame);
    [[nodiscard]] std::uint32_t rampFor(const Paint& paint, Frame& frame);
    [[nodiscard]] Rect deviceClip(const Rect& clip) const noexcept;
    [[nodiscard]] Point toLayer(Point p) const noexcept { return p - origin_; }

    CoverageAtlas* coverage_;
    ImageAtlas* images_;
    ImageMirror mirror_;
    text::GlyphRasterizer* glyphs_ = nullptr;
    bool drawText_ = true;
    text::GlyphBitmap glyphBitmap_;
    std::unordered_set<std::uint64_t> emptyGlyphs_; ///< keys of glyphs without ink (spaces)
    std::uint64_t frameIndex_ = 0;
    float scale_ = 1.0f;
    Point origin_; ///< current layer origin in device pixels
    IntRect targetBounds_;
    std::vector<LayerFrame> layerStack_;
    std::uint32_t drawStart_ = 0;
    bool drawing_ = false;
    Path scratchPath_;
    FlatPath flatWork_;
    FlatPath stroked_;
    std::unordered_set<std::uint64_t> missesPrevious_; ///< keys that missed last frame
    std::unordered_set<std::uint64_t> missesCurrent_;
    Stroker stroker_;
    Rasterizer rasterizer_;
    CoverageMask mask_;
    CoverageTiles tiles_;
    std::int32_t tileWidth_ = 32;
    std::int32_t tileHeight_ = 32;
    std::vector<std::uint8_t> tileScratch_;
    std::vector<std::uint64_t> rampKeys_;
};

} // namespace keel::ui::gpu::detail
