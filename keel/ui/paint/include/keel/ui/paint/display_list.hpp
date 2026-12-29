#pragma once

#include <keel/ui/paint/effects.hpp>
#include <keel/ui/paint/geometry.hpp>
#include <keel/ui/paint/paint.hpp>
#include <keel/ui/paint/path.hpp>
#include <keel/ui/paint/stroke.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

// The display list (docs/UI_DESIGN.md §2, docs/adr/0011): the boundary between everything that
// draws (elements, widgets) and whatever rasterises. A Painter records commands; a renderer
// consumes them. Geometry stays in the recording space with a transform index per command, so
// one list renders at any scale; clips are resolved to list-space rectangles at record time.
// Storage is flat and reused across frames (clear() keeps capacity), so a steady-state frame
// records without allocating. Threads: Control (UI thread); a list is not shared while recorded.

namespace keel::ui {

class ImageStore;

/// Handle to an image; 0 is no image. An id with kStoreImageBit set belongs to an ImageStore
/// (keel/ui/paint/image_store.hpp) - a picture an editor computed, which every renderer that draws
/// the list uploads from the store the list names - and one below it to a renderer's own image
/// (gpu::Renderer::createImage), which only that renderer can draw.
using ImageId = std::uint32_t;
constexpr ImageId kNoImage = 0;
constexpr ImageId kStoreImageBit = 0x8000'0000u;

[[nodiscard]] constexpr bool isStoreImage(ImageId id) noexcept { return (id & kStoreImageBit) != 0; }

enum class CommandKind : std::uint8_t {
    FillRect,        ///< rects()[geometry]
    FillRoundedRect, ///< roundedRects()[geometry]
    FillPath,        ///< paths()[geometry] with fillRule
    StrokePath,      ///< paths()[geometry] with strokes()[stroke]
    StrokeRoundedRect, ///< roundedRects()[geometry] with strokes()[stroke]: the outline of the rounded rectangle
    DrawImage,       ///< images()[geometry]
    DrawGlyphs,      ///< glyphRuns()[geometry] with paint
    PushLayer,       ///< layers()[geometry]; commands until the matching PopLayer render into it
    PopLayer,        ///< composites the layer with its opacity and effect
    FillSoftRoundedRect, ///< softShapes()[geometry] with paint: a blurred rounded rectangle, drawn analytically
    Backdrop,        ///< backdrops()[geometry]: what is already drawn beneath a rounded rectangle, blurred inside it
    FillSoftStroke,  ///< softStrokes()[geometry] with paint: a blurred line or arc, drawn analytically
};

struct PathRange {
    std::uint32_t verbBegin = 0;
    std::uint32_t verbCount = 0;
    std::uint32_t pointBegin = 0;
    std::uint32_t pointCount = 0;
};

struct ImageDraw {
    ImageId image = kNoImage;
    Rect source; ///< pixels of the image
    Rect dest;   ///< recording space
    float opacity = 1.0f;
    Rect bounds; ///< list space, clipped: what the draw can cover (a scene repaints it when the image changes)
};

struct LayerInfo {
    Rect bounds; ///< recording space; the layer's content outside it is discarded (its effect may reach beyond)
    float opacity = 1.0f;
    LayerEffect effect;
};

struct SoftShapeDraw {
    RoundedRect shape; ///< recording space
    SoftShape soft;
};

struct BackdropDraw {
    RoundedRect shape; ///< recording space
    Backdrop backdrop;
};

struct SoftStrokeDraw {
    bool arc = false;
    Point a;             ///< line: from; arc: centre (recording space)
    Point b;             ///< line: to
    float radius = 0.0f; ///< arc
    float start = 0.0f;  ///< arc: radians from +x toward +y
    float sweep = 0.0f;  ///< arc: radians, either sign; 2 pi or more is a whole ring
    SoftStroke stroke;
};

/// A glyph placed by a text layout: the glyph index of a font and its origin on the baseline.
struct PositionedGlyph {
    std::uint32_t glyph = 0;
    Point position;
};

/// Shaped text ready to draw: one font, one size and weight, glyph origins in recording space.
/// Produced by ui/text (layoutLine); the display list only knows font ids.
struct GlyphRun {
    std::uint32_t font = 0;
    float sizePx = 0.0f;
    float weight = 400.0f;
    std::vector<PositionedGlyph> glyphs;
    Rect bounds; ///< conservative ink bounds for culling

    void clear() noexcept {
        glyphs.clear();
        bounds = {};
    }
};

struct GlyphRunRange {
    std::uint32_t font = 0;
    float sizePx = 0.0f;
    float weight = 400.0f;
    std::uint32_t begin = 0; ///< first glyph in glyphs()
    std::uint32_t count = 0;
};

struct Command {
    CommandKind kind = CommandKind::FillRect;
    FillRule fillRule = FillRule::NonZero;
    std::uint32_t transform = 0; ///< transforms()[transform]
    std::uint32_t paint = 0;     ///< paints()[paint] (fills and strokes)
    std::uint32_t geometry = 0;  ///< see CommandKind
    std::uint32_t stroke = 0;    ///< strokes()[stroke] (StrokePath, StrokeRoundedRect)
    Rect clip;                   ///< list-space clip in effect (intersection of the clip stack)
};

struct PathView {
    std::span<const PathVerb> verbs;
    std::span<const Point> points;
};

/// One level of a Painter's save stack. Lives in the list so that recording a steady-state frame
/// allocates nothing; a list is recorded by one Painter at a time.
struct PainterState {
    Transform transform;
    Rect clip;
    std::uint32_t transformIndex = 0; ///< index into transforms(), valid when transformIndexed
    bool transformIndexed = false;
    bool layer = false;
};

class DisplayList {
public:
    DisplayList() = default;
    DisplayList(const DisplayList&) = delete;
    DisplayList& operator=(const DisplayList&) = delete;
    DisplayList(DisplayList&&) noexcept = default;
    DisplayList& operator=(DisplayList&&) noexcept = default;

    /// Forgets every command but keeps the storage, and the image store.
    void clear() noexcept;
    [[nodiscard]] bool empty() const noexcept { return commands_.empty(); }
    [[nodiscard]] std::size_t size() const noexcept { return commands_.size(); }

    /// The store whose ids (isStoreImage) this list draws: a renderer brings its atlas up to date
    /// with it before it draws the list, and draws a store id that it does not hold as nothing.
    /// Scene::paint names the scene's own store. The list shares the store, so a list that outlives
    /// its scene still renders what it recorded; it draws the pixels the store holds when the list is
    /// rendered, not those it held when the list was recorded.
    void setImageStore(const std::shared_ptr<ImageStore>& store) noexcept {
        if (imageStore_ != store) {
            imageStore_ = store;
        }
    }
    [[nodiscard]] const std::shared_ptr<ImageStore>& imageStore() const noexcept { return imageStore_; }

    [[nodiscard]] std::span<const Command> commands() const noexcept { return commands_; }
    [[nodiscard]] std::span<const Transform> transforms() const noexcept { return transforms_; }
    [[nodiscard]] std::span<const Paint> paints() const noexcept { return paints_; }
    [[nodiscard]] std::span<const Rect> rects() const noexcept { return rects_; }
    [[nodiscard]] std::span<const RoundedRect> roundedRects() const noexcept { return roundedRects_; }
    [[nodiscard]] std::span<const PathRange> paths() const noexcept { return paths_; }
    [[nodiscard]] std::span<const StrokeStyle> strokes() const noexcept { return strokes_; }
    [[nodiscard]] std::span<const ImageDraw> images() const noexcept { return images_; }
    [[nodiscard]] std::span<const LayerInfo> layers() const noexcept { return layers_; }
    [[nodiscard]] std::span<const SoftShapeDraw> softShapes() const noexcept { return softShapes_; }
    [[nodiscard]] std::span<const BackdropDraw> backdrops() const noexcept { return backdrops_; }
    [[nodiscard]] std::span<const SoftStrokeDraw> softStrokes() const noexcept { return softStrokes_; }
    [[nodiscard]] std::span<const GlyphRunRange> glyphRuns() const noexcept { return glyphRuns_; }
    [[nodiscard]] std::span<const PositionedGlyph> glyphs() const noexcept { return glyphs_; }
    [[nodiscard]] PathView path(std::uint32_t index) const noexcept;

    /// The bounds of everything recorded, in list space (clipped); empty when nothing was drawn.
    [[nodiscard]] const Rect& contentBounds() const noexcept { return contentBounds_; }

    // ---- recording (used by Painter) ----------------------------------------------------------
    std::uint32_t addTransform(const Transform& t);
    std::uint32_t addPaint(const Paint& p);
    std::uint32_t addRect(const Rect& r);
    std::uint32_t addRoundedRect(const RoundedRect& r);
    std::uint32_t addPath(std::span<const PathVerb> verbs, std::span<const Point> points);
    std::uint32_t addStroke(const StrokeStyle& s);
    std::uint32_t addImage(const ImageDraw& i);
    std::uint32_t addLayer(const LayerInfo& l);
    std::uint32_t addSoftShape(const SoftShapeDraw& s);
    std::uint32_t addBackdrop(const BackdropDraw& b);
    std::uint32_t addSoftStroke(const SoftStrokeDraw& s);
    std::uint32_t addGlyphRun(const GlyphRun& run);
    void addCommand(const Command& c, const Rect& deviceBounds);
    /// Scratch owned by the list for the Painter recording into it.
    [[nodiscard]] std::vector<PainterState>& painterStack() noexcept { return painterStack_; }
    [[nodiscard]] Path& scratchPath() noexcept { return scratchPath_; }

private:
    std::vector<PainterState> painterStack_;
    Path scratchPath_;
    std::vector<Command> commands_;
    std::vector<Transform> transforms_;
    std::vector<Paint> paints_;
    std::vector<Rect> rects_;
    std::vector<RoundedRect> roundedRects_;
    std::vector<PathRange> paths_;
    std::vector<PathVerb> pathVerbs_;
    std::vector<Point> pathPoints_;
    std::vector<StrokeStyle> strokes_;
    std::vector<ImageDraw> images_;
    std::vector<LayerInfo> layers_;
    std::vector<SoftShapeDraw> softShapes_;
    std::vector<BackdropDraw> backdrops_;
    std::vector<SoftStrokeDraw> softStrokes_;
    std::vector<GlyphRunRange> glyphRuns_;
    std::vector<PositionedGlyph> glyphs_;
    Rect contentBounds_;
    std::shared_ptr<ImageStore> imageStore_;
};

} // namespace keel::ui
