#pragma once

#include <keel/ui/paint/display_list.hpp>

#include <cstdint>
#include <vector>

// Painter (docs/adr/0011, docs/UI_DESIGN.md §2): the drawing API elements and widgets use. It
// records into a DisplayList; it never rasterises. State is a stack of transform and clip
// (save/restore); every recorded command carries the resolved transform index and clip so the
// consumer is stateless. Drawing entirely outside the clip is dropped at record time.
// Threads: Control (UI thread).

namespace keel::ui {

class Painter {
public:
    /// Records into `list` (cleared by the caller) with `bounds` as the initial clip.
    Painter(DisplayList& list, const Rect& bounds);

    Painter(const Painter&) = delete;
    Painter& operator=(const Painter&) = delete;

    /// The store this recording draws from, or null for a list without one. Borrowed for this
    /// paint only; a look can check an id without retaining a scene or renderer.
    [[nodiscard]] const ImageStore* imageStore() const noexcept { return list_->imageStore().get(); }

    // ---- state -------------------------------------------------------------------------------
    void save();
    /// Pops the last save(); a saveLayer() is popped the same way. Unbalanced restores are ignored.
    void restore();
    [[nodiscard]] std::uint32_t saveCount() const noexcept { return static_cast<std::uint32_t>(stack_->size() - 1); }
    void translate(float dx, float dy);
    void scale(float sx, float sy);
    void scale(float s) { scale(s, s); }
    void rotate(float radians);
    /// Applies `t` before the current transform (in the current local space).
    void concat(const Transform& t);
    [[nodiscard]] const Transform& transform() const noexcept { return stack_->back().transform; }
    /// The clip in list space.
    [[nodiscard]] const Rect& clip() const noexcept { return stack_->back().clip; }
    /// Intersects the clip with `rect` in local space. Under rotation or skew the bounds of the
    /// rectangle are used (documented limit of this version).
    void clipRect(const Rect& rect);
    /// True when nothing drawn inside `localBounds` can be visible.
    [[nodiscard]] bool isClippedOut(const Rect& localBounds) const noexcept;

    // ---- fills -------------------------------------------------------------------------------
    void fillRect(const Rect& rect, const Paint& paint);
    void fillRoundedRect(const RoundedRect& rounded, const Paint& paint);
    void fillRoundedRect(const Rect& rect, float radius, const Paint& paint) { fillRoundedRect({rect, radius}, paint); }
    void fillCircle(Point center, float radius, const Paint& paint);
    void fillPath(const Path& path, const Paint& paint, FillRule rule = FillRule::NonZero);

    // ---- light and shade (docs/VISUAL_SYSTEM.md §2) ---------------------------------------------
    /// `shape` blurred by a Gaussian: a soft shadow, a halo (with an emissive paint) or, inset, an
    /// inner shade. Analytic: one instance at any size. Solid and gradient paints; a pattern draws as
    /// its first colour. Under rotation or skew the blur is of the shape's axis-aligned bounds.
    void fillSoftRoundedRect(const RoundedRect& shape, const SoftShape& soft, const Paint& paint);
    void fillSoftCircle(Point center, float radius, const SoftShape& soft, const Paint& paint);
    /// A straight stroke blurred by a Gaussian: a neon tube, a lit segment, a cable's halo. With an
    /// emissive paint it is light. Analytic, one instance; paints as fillSoftRoundedRect does.
    void fillSoftLine(Point from, Point to, const SoftStroke& stroke, const Paint& paint);
    /// A circular arc stroke blurred by a Gaussian: the glow of a value arc, a lamp's ring. `sweep`
    /// of 2 pi or more is a whole ring. Analytic, one instance; exact across the stroke, and along it
    /// while sigma is small against the radius.
    void fillSoftArc(Point center, float radius, float start, float sweep, const SoftStroke& stroke, const Paint& paint);
    /// Frosted glass: what is already drawn beneath `shape`, blurred and re-toned inside it. It reads
    /// the pixels around the shape (Backdrop::reach), so a partial frame that touches it grows to
    /// cover it (docs/VISUAL_SYSTEM.md §3). Axis-aligned transforms only; under rotation it draws
    /// nothing.
    void fillBackdrop(const RoundedRect& shape, const Backdrop& backdrop);

    // ---- strokes -----------------------------------------------------------------------------
    void strokePath(const Path& path, const StrokeStyle& style, const Paint& paint);
    void strokeLine(Point from, Point to, const StrokeStyle& style, const Paint& paint);
    void strokeRect(const Rect& rect, const StrokeStyle& style, const Paint& paint);
    void strokeRoundedRect(const RoundedRect& rounded, const StrokeStyle& style, const Paint& paint);
    void strokeCircle(Point center, float radius, const StrokeStyle& style, const Paint& paint);
    void strokeLine(Point from, Point to, float width, const Paint& paint) {
        StrokeStyle style;
        style.width = width;
        strokeLine(from, to, style, paint);
    }

    // ---- text ------------------------------------------------------------------------------------
    /// Draws shaped text (see ui/text: layoutLine) with `paint`.
    void drawGlyphs(const GlyphRun& run, const Paint& paint);

    // ---- images and layers -------------------------------------------------------------------
    void drawImage(ImageId image, const Rect& dest, const Rect& source, float opacity = 1.0f);
    /// Everything drawn until the matching restore() is composited as a group with `opacity`.
    void saveLayer(const Rect& bounds, float opacity);
    /// The same, with `effect` applied as the group composites: a glow, shadow or blur of whatever the
    /// group drew, text included. Drawing is clipped to `bounds`; the effect may reach beyond them by
    /// LayerEffect::reach(), which the caller keeps inside what it repaints (Element::setInkOutset).
    void saveLayer(const Rect& bounds, float opacity, const LayerEffect& effect);

    /// Commands dropped because they were entirely outside the clip.
    [[nodiscard]] std::uint32_t droppedCommands() const noexcept { return droppedCommands_; }

private:
    [[nodiscard]] std::uint32_t transformIndex();
    [[nodiscard]] bool prepare(const Rect& localBounds, Command& command, Rect& deviceBounds);
    [[nodiscard]] static float strokeOutset(const StrokeStyle& style) noexcept;

    DisplayList* list_;
    std::vector<PainterState>* stack_;
    std::uint32_t droppedCommands_ = 0;
};

} // namespace keel::ui
