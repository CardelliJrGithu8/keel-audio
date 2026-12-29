#pragma once

#include <keel/ui/core/element.hpp>
#include <keel/ui/core/look.hpp>

#include <string_view>

// A scroll container (docs/UI_DESIGN.md §11): one content element, a column the owner fills.
//
// By default it scrolls down only, as it always has: the content is measured at its natural height
// under the view's width and moved by the wheel, by a scrollbar thumb drawn over the view's right
// edge or by the keys (Page Up and Down, Home and End from a focused descendant; the arrows when the
// view itself is focused); a descendant that takes the focus is scrolled into view.
//
// Asked to (setHorizontalScrolling), it scrolls across as well. The content is laid out at its
// natural size or at the viewport's, whichever is larger on each axis, so a window smaller than the
// content scrolls it and a larger one stretches it. Each axis that scrolls has a bar in a gutter of
// its own, which covers nothing and whose presses are never the content's. The wheel scrolls across
// by its sideways tilt, or with Shift; Shift turns the Page keys, Home and End across too.
//
// Either way the view clips its content and sizes itself from its style, never from the content,
// and scrolling moves the content's bounds without laying anything out again. A view that should
// keep the wheel while it scrolls, so that a knob a scroll brings under a resting pointer does not
// take the next notch, says so with setLatchesWheel(true) (Scene::kWheelLatchSeconds).
// Threads: Control (UI thread).

namespace keel::ui {

class ScrollView : public Element {
public:
    ScrollView();

    /// The content: a column that stretches its children; add to it.
    [[nodiscard]] Element& content() noexcept { return *content_; }
    [[nodiscard]] float scrollOffset() const noexcept { return scroll_; }
    /// Scrolls to `offset` pixels from the top, clamped to what the content allows.
    void setScrollOffset(float offset);
    [[nodiscard]] float maxScroll() const noexcept;
    [[nodiscard]] float contentHeight() const noexcept { return contentHeight_; }
    [[nodiscard]] bool scrollable() const noexcept { return maxScroll() > 0.5f; }
    /// Scrolls the least that shows a rectangle of the content (content coordinates): down only by
    /// default; on both axes when the view scrolls across, where a rectangle larger than the
    /// viewport shows its start.
    void scrollIntoView(const Rect& contentRect);
    /// The vertical scrollbar's thumb in local coordinates; empty when nothing scrolls down.
    [[nodiscard]] Rect scrollbarThumb() const noexcept;
    /// The size the view asks for when its style fixes none (200 x 150 by default), as ListView and
    /// TextArea take theirs; negative sides count as 0. The content never sets it.
    void setPreferredSize(Size size);
    [[nodiscard]] Size preferredSize() const noexcept { return preferred_; }

    // ---- across, when asked for ----------------------------------------------------------------
    /// Scrolls across as well as down. Off by default, and a view left alone is the vertical view
    /// it always was, to the pixel. Changing it scrolls back to the left edge and lays out again.
    void setHorizontalScrolling(bool enabled);
    [[nodiscard]] bool horizontalScrolling() const noexcept { return horizontal_; }
    [[nodiscard]] float horizontalOffset() const noexcept { return scrollX_; }
    /// Scrolls to `offset` pixels from the left, clamped to what the content allows.
    void setHorizontalOffset(float offset);
    [[nodiscard]] float maxHorizontalScroll() const noexcept;
    [[nodiscard]] bool horizontallyScrollable() const noexcept { return maxHorizontalScroll() > 0.5f; }
    /// The width the content is measured at: its natural width when the view scrolls across (the
    /// narrowest it is laid out at; the content's own minWidth or width sets it), the viewport's
    /// when it does not.
    [[nodiscard]] float contentWidth() const noexcept;
    /// Where the content shows through, in local coordinates: the content box, less the gutter of
    /// each bar that shows when the view scrolls across.
    [[nodiscard]] Rect viewport() const noexcept;
    /// The horizontal scrollbar's thumb in local coordinates; empty when nothing scrolls across.
    [[nodiscard]] Rect horizontalScrollbarThumb() const noexcept;
    /// A bar's gutter, the strip along the view's edge where its thumb runs, in local coordinates;
    /// empty when that bar does not show, and always empty on a view that scrolls down only.
    [[nodiscard]] Rect gutter(bool across) const noexcept;

    /// The viewport when the view scrolls across: nothing it scrolls shows or is hit in a gutter.
    [[nodiscard]] Rect childClip() const noexcept override;
    void revealDescendant(const Element& target) override;
    Size measure(const BoxConstraints& constraints) override;
    void layoutChildren() override;
    void paintOverlay(Painter& painter) override;
    bool onPointer(const PointerEvent& event) override;
    bool onKey(const KeyEvent& event) override;
    void describe(SemanticNode& node) const override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "ScrollView"; }

    static constexpr float kScrollbarWidth = 6.0f;
    static constexpr float kWheelStep = 40.0f; ///< pixels per wheel notch
    /// Scrolling across: how wide a bar's gutter is, the thumb centred in it as the vertical view's
    /// thumb sits against its edge.
    static constexpr float kGutter = kScrollbarWidth + 4.0f;

private:
    [[nodiscard]] float viewportHeight() const noexcept { return horizontal_ ? viewport_.height : contentBounds().height; }
    void placeContent();
    // Scrolling across.
    void layoutBothAxes();
    bool pointerBothAxes(const PointerEvent& event);
    bool keyBothAxes(const KeyEvent& event);
    /// Scrolls both axes at once, each clamped, moving the content once.
    void scrollTo(float x, float y);
    /// The run of a bar's thumb in local coordinates, inset from its gutter.
    [[nodiscard]] Rect track(bool across) const noexcept;
    [[nodiscard]] Rect thumbOn(bool across) const noexcept;

    Element* content_;
    Size preferred_{200.0f, 150.0f};
    float scroll_ = 0.0f;
    float contentHeight_ = 0.0f;
    bool draggingThumb_ = false;
    float dragStartY_ = 0.0f;
    float dragStartScroll_ = 0.0f;
    // Scrolling across.
    bool horizontal_ = false;
    bool barDown_ = false;   ///< the vertical bar shows: the content is taller than the viewport
    bool barAcross_ = false; ///< the horizontal bar shows: the content is wider than the viewport
    bool draggingAcross_ = false;
    float scrollX_ = 0.0f;
    float contentWidth_ = 0.0f;
    float dragStartX_ = 0.0f;
    float dragStartScrollX_ = 0.0f;
    Rect viewport_;
    LookScratch lookScratch_; ///< the paths a look records a bar into
};

} // namespace keel::ui
