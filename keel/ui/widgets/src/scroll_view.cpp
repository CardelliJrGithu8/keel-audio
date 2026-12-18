#include <keel/ui/widgets/scroll_view.hpp>

#include <keel/ui/core/layout.hpp>

#include "widget_paint.hpp"

#include <algorithm>

namespace keel::ui {

namespace {

/// Scrolling across: the space between a thumb and the edges of its gutter.
constexpr float kThumbInset = (ScrollView::kGutter - ScrollView::kScrollbarWidth) * 0.5f;
/// A thumb is never shorter than this, or than its track when the track is shorter still, so there
/// is always something to take hold of. The vertical view's thumb has the same floor.
constexpr float kMinimumThumb = 20.0f;

} // namespace

ScrollView::ScrollView() {
    setClipsChildren(true);
    content_ = &emplace<Element>();
    content_->setId("scroll-content");
    LayoutStyle cs;
    cs.direction = FlexDirection::Column;
    cs.alignItems = Align::Stretch;
    content_->setLayout(cs);
}

float ScrollView::maxScroll() const noexcept { return std::max(contentHeight_ - viewportHeight(), 0.0f); }

float ScrollView::maxHorizontalScroll() const noexcept {
    return horizontal_ ? std::max(contentWidth_ - viewport_.width, 0.0f) : 0.0f;
}

float ScrollView::contentWidth() const noexcept { return horizontal_ ? contentWidth_ : contentBounds().width; }

Rect ScrollView::viewport() const noexcept { return horizontal_ ? viewport_ : contentBounds(); }

Rect ScrollView::childClip() const noexcept { return horizontal_ ? viewport_ : Element::childClip(); }

void ScrollView::placeContent() {
    if (horizontal_) {
        content_->setBounds({viewport_.x - scrollX_, viewport_.y - scroll_, std::max(contentWidth_, viewport_.width),
                             std::max(contentHeight_, viewport_.height)});
        return;
    }
    const Rect box = contentBounds();
    content_->setBounds({box.x, box.y - scroll_, box.width, std::max(contentHeight_, box.height)});
}

void ScrollView::setScrollOffset(float offset) {
    const float clamped = std::clamp(offset, 0.0f, maxScroll());
    if (clamped == scroll_) {
        return;
    }
    scroll_ = clamped;
    placeContent(); // the move damages the old and the new place; the children keep their bounds
    requestPaint();
}

void ScrollView::setHorizontalOffset(float offset) { scrollTo(offset, scroll_); }

void ScrollView::scrollTo(float x, float y) {
    const float toX = std::clamp(x, 0.0f, maxHorizontalScroll());
    const float toY = std::clamp(y, 0.0f, maxScroll());
    if (toX == scrollX_ && toY == scroll_) {
        return;
    }
    scrollX_ = toX;
    scroll_ = toY;
    placeContent();
    requestPaint();
}

void ScrollView::setHorizontalScrolling(bool enabled) {
    if (horizontal_ == enabled) {
        return;
    }
    horizontal_ = enabled;
    scrollX_ = 0.0f;
    contentWidth_ = 0.0f;
    viewport_ = {};
    barDown_ = false;
    barAcross_ = false;
    draggingThumb_ = false;
    draggingAcross_ = false;
    requestLayout();
    requestPaint();
}

void ScrollView::scrollIntoView(const Rect& contentRect) {
    if (horizontal_) {
        // The least scroll that shows it, and its start when it is larger than the view: a control
        // wider than the window is found by its beginning, where its label is.
        const auto along = [](float at, float length, float offset, float view) {
            if (at < offset) {
                return at;
            }
            if (at + length > offset + view) {
                return std::min(at, at + length - view);
            }
            return offset;
        };
        scrollTo(along(contentRect.x, contentRect.width, scrollX_, viewport_.width),
                 along(contentRect.y, contentRect.height, scroll_, viewport_.height));
        return;
    }
    const float viewport = viewportHeight();
    float target = scroll_;
    if (contentRect.y < target) {
        target = contentRect.y;
    } else if (contentRect.bottom() > target + viewport) {
        target = contentRect.bottom() - viewport;
    }
    setScrollOffset(target);
}

Rect ScrollView::scrollbarThumb() const noexcept {
    if (!scrollable()) {
        return {};
    }
    if (horizontal_) {
        return thumbOn(false);
    }
    const Rect box = localBounds();
    const float track = std::max(box.height - 4.0f, 1.0f);
    const float thumb = std::clamp(track * viewportHeight() / std::max(contentHeight_, 1.0f), std::min(20.0f, track), track);
    const float range = maxScroll();
    const float y = 2.0f + (range > 0.0f ? scroll_ / range : 0.0f) * (track - thumb);
    return {box.width - kScrollbarWidth - 2.0f, y, kScrollbarWidth, thumb};
}

Rect ScrollView::horizontalScrollbarThumb() const noexcept {
    return horizontal_ && horizontallyScrollable() ? thumbOn(true) : Rect{};
}

Rect ScrollView::gutter(bool across) const noexcept {
    const Rect local = localBounds();
    if (across) {
        return horizontal_ && barAcross_ ? Rect{0.0f, local.height - kGutter, local.width - (barDown_ ? kGutter : 0.0f), kGutter} : Rect{};
    }
    // The vertical bar's gutter runs the whole height, so the corner where the two meet is its:
    // painted by nobody, pressed to no effect, and never the content's.
    return horizontal_ && barDown_ ? Rect{local.width - kGutter, 0.0f, kGutter, local.height} : Rect{};
}

Rect ScrollView::track(bool across) const noexcept {
    const Rect local = localBounds();
    if (across) {
        const float right = local.width - (barDown_ ? kGutter : 0.0f);
        return {kThumbInset, local.height - kGutter + kThumbInset, std::max(right - 2.0f * kThumbInset, 1.0f), kScrollbarWidth};
    }
    const float bottom = local.height - (barAcross_ ? kGutter : 0.0f);
    return {local.width - kGutter + kThumbInset, kThumbInset, kScrollbarWidth, std::max(bottom - 2.0f * kThumbInset, 1.0f)};
}

Rect ScrollView::thumbOn(bool across) const noexcept {
    const Rect run = track(across);
    const float length = across ? run.width : run.height;
    const float shown = across ? viewport_.width : viewport_.height;
    const float whole = std::max(across ? contentWidth_ : contentHeight_, 1.0f);
    const float range = across ? maxHorizontalScroll() : maxScroll();
    const float offset = across ? scrollX_ : scroll_;
    const float size = std::clamp(length * shown / whole, std::min(kMinimumThumb, length), length);
    const float at = range > 0.0f ? offset / range * (length - size) : 0.0f;
    return across ? Rect{run.x + at, run.y, size, run.height} : Rect{run.x, run.y + at, run.width, size};
}

void ScrollView::revealDescendant(const Element& target) {
    const Point s = target.toScene({0.0f, 0.0f});
    const Point c = content_->toScene({0.0f, 0.0f});
    scrollIntoView({s.x - c.x, s.y - c.y, target.bounds().width, target.bounds().height});
}

// ---- element -----------------------------------------------------------------------------------

void ScrollView::setPreferredSize(Size size) {
    const Size next{std::max(size.width, 0.0f), std::max(size.height, 0.0f)};
    if (next.width == preferred_.width && next.height == preferred_.height) {
        return;
    }
    preferred_ = next;
    requestLayout();
}

Size ScrollView::measure(const BoxConstraints& constraints) {
    // The view's size comes from its style, its preferred size and its container, never from the content.
    return layout::applySizeStyle(layout(), preferred_, constraints);
}

void ScrollView::layoutChildren() {
    if (horizontal_) {
        layoutBothAxes();
        return;
    }
    const Rect box = contentBounds();
    BoxConstraints c;
    c.minWidth = box.width;
    c.maxWidth = box.width;
    c.minHeight = 0.0f;
    c.maxHeight = BoxConstraints::kUnbounded;
    contentHeight_ = std::max(content_->measure(c).height, 0.0f);
    scroll_ = std::clamp(scroll_, 0.0f, maxScroll());
    placeContent();
}

void ScrollView::layoutBothAxes() {
    const Rect local = localBounds();
    const Rect box = contentBounds();
    // The content's natural width is the narrowest it is laid out at; its height is what it
    // measures at the width it is laid out at, which a column of wrapping text makes depend on it.
    contentWidth_ = std::max(content_->measure(BoxConstraints{}).width, 0.0f);
    float measuredAt = -1.0f;
    float measuredHeight = 0.0f;
    const auto heightAt = [&](float width) {
        if (width != measuredAt) {
            BoxConstraints c;
            c.minWidth = width;
            c.maxWidth = width;
            measuredHeight = std::max(content_->measure(c).height, 0.0f);
            measuredAt = width;
        }
        return measuredHeight;
    };
    // A bar's gutter narrows the viewport, which can call for the other bar. Bars are only ever
    // added while this settles, and a narrower or shorter viewport never needs fewer, so it ends in
    // at most three passes with every bar that shows needed.
    bool down = false;
    bool across = false;
    Rect view;
    const auto fit = [&] {
        view = box.intersection({0.0f, 0.0f, local.width - (down ? kGutter : 0.0f), local.height - (across ? kGutter : 0.0f)});
    };
    for (int pass = 0; pass < 3; ++pass) {
        fit();
        const bool needAcross = contentWidth_ > view.width + 0.5f;
        const bool needDown = heightAt(std::max(contentWidth_, view.width)) > view.height + 0.5f;
        if (needAcross == across && needDown == down) {
            break;
        }
        across = across || needAcross;
        down = down || needDown;
    }
    fit();
    barAcross_ = across;
    barDown_ = down;
    viewport_ = view;
    contentHeight_ = heightAt(std::max(contentWidth_, view.width));
    scroll_ = std::clamp(scroll_, 0.0f, maxScroll());
    scrollX_ = std::clamp(scrollX_, 0.0f, maxHorizontalScroll());
    placeContent();
}

void ScrollView::paintOverlay(Painter& painter) {
    float reach = 0.0f; // both bars' looks: the ink outset, set once below
    const Color ink = theme().color(theme::kColorTextMuted);
    // A bar's thumb on its track, as the look draws it, or as the view always has.
    const auto bar = [&](const Rect& thumb, const Rect& run, bool vertical, bool held) {
        LookState look;
        look.vertical = vertical;
        const float length = std::max(vertical ? run.height : run.width, 1.0f);
        look.origin = vertical ? (thumb.y - run.y) / length : (thumb.x - run.x) / length;
        look.value = vertical ? (thumb.bottom() - run.y) / length : (thumb.right() - run.x) / length;
        look.pressed = held;
        look.enabled = enabled();
        look.seed = detail::lookSeed("scroll", size());
        if (!detail::paintLookPart(*this, painter, LookPart::Scrollbar, run, look, lookScratch_, reach)) {
            painter.fillRoundedRect({thumb, kScrollbarWidth * 0.5f}, ink.scaledAlpha(held ? 0.9f : 0.5f));
        }
    };
    if (horizontal_) {
        const Rect down = scrollbarThumb();
        if (!down.isEmpty()) {
            bar(down, track(false), true, draggingThumb_);
        }
        const Rect across = horizontalScrollbarThumb();
        if (!across.isEmpty()) {
            bar(across, track(true), false, draggingAcross_);
        }
    } else if (const Rect thumb = scrollbarThumb(); !thumb.isEmpty()) {
        const Rect local = localBounds();
        bar(thumb, Rect{thumb.x, 2.0f, thumb.width, std::max(local.height - 4.0f, 1.0f)}, true, draggingThumb_);
    }
    setInkOutset(reach);
}

bool ScrollView::onPointer(const PointerEvent& event) {
    if (horizontal_) {
        return pointerBothAxes(event);
    }
    switch (event.kind) {
    case PointerKind::Down: {
        if (event.button != PointerButton::Primary || !enabled() || !scrollable()) {
            return false;
        }
        const Rect thumb = scrollbarThumb();
        if (thumb.outset(3.0f, 0.0f).contains(event.position)) {
            draggingThumb_ = true;
            dragStartY_ = event.position.y;
            dragStartScroll_ = scroll_;
            requestPaint();
            return true;
        }
        if (event.position.x >= bounds().width - kScrollbarWidth - 4.0f) {
            // The track pages towards the press.
            setScrollOffset(scroll_ + (event.position.y < thumb.y ? -1.0f : 1.0f) * viewportHeight());
            return true;
        }
        return false;
    }
    case PointerKind::Move: {
        if (!draggingThumb_) {
            return false;
        }
        const float track = std::max(bounds().height - 4.0f, 1.0f) - scrollbarThumb().height;
        if (track > 0.0f) {
            setScrollOffset(dragStartScroll_ + (event.position.y - dragStartY_) / track * maxScroll());
        }
        return true;
    }
    case PointerKind::Up:
        if (draggingThumb_) {
            draggingThumb_ = false;
            requestPaint();
            return true;
        }
        return false;
    case PointerKind::Wheel:
        if (!enabled() || !scrollable()) {
            return false;
        }
        setScrollOffset(scroll_ - event.wheelY * kWheelStep);
        return true;
    case PointerKind::Cancel:
        draggingThumb_ = false;
        return true;
    default:
        return false;
    }
}

bool ScrollView::pointerBothAxes(const PointerEvent& event) {
    switch (event.kind) {
    case PointerKind::Down: {
        // Only a press in a gutter is the view's: everywhere else the content is under the pointer,
        // and a press it did not take is not a scroll.
        if (event.button != PointerButton::Primary || !enabled()) {
            return false;
        }
        const Point at = event.position;
        const float corner = bounds().height - (barAcross_ ? kGutter : 0.0f); // where the down bar's run ends
        if (gutter(false).contains(at) && at.y < corner) {
            const Rect thumb = scrollbarThumb();
            if (thumb.outset(kThumbInset, 0.0f).contains(at)) {
                draggingThumb_ = true;
                dragStartY_ = at.y;
                dragStartScroll_ = scroll_;
                requestPaint();
                return true;
            }
            // The track pages towards the press.
            setScrollOffset(scroll_ + (at.y < thumb.y ? -1.0f : 1.0f) * viewport_.height);
            return true;
        }
        if (gutter(true).contains(at)) {
            const Rect thumb = horizontalScrollbarThumb();
            if (thumb.outset(0.0f, kThumbInset).contains(at)) {
                draggingAcross_ = true;
                dragStartX_ = at.x;
                dragStartScrollX_ = scrollX_;
                requestPaint();
                return true;
            }
            setHorizontalOffset(scrollX_ + (at.x < thumb.x ? -1.0f : 1.0f) * viewport_.width);
            return true;
        }
        return false; // the corner, or the content
    }
    case PointerKind::Move: {
        if (draggingThumb_) {
            const float room = track(false).height - scrollbarThumb().height;
            if (room > 0.0f) {
                setScrollOffset(dragStartScroll_ + (event.position.y - dragStartY_) / room * maxScroll());
            }
            return true;
        }
        if (draggingAcross_) {
            const float room = track(true).width - horizontalScrollbarThumb().width;
            if (room > 0.0f) {
                setHorizontalOffset(dragStartScrollX_ + (event.position.x - dragStartX_) / room * maxHorizontalScroll());
            }
            return true;
        }
        return false;
    }
    case PointerKind::Up:
        if (draggingThumb_ || draggingAcross_) {
            draggingThumb_ = false;
            draggingAcross_ = false;
            requestPaint();
            return true;
        }
        return false;
    case PointerKind::Wheel: {
        if (!enabled()) {
            return false;
        }
        // Away from the person (wheelY > 0) shows what is above, a tilt to the right what is to the
        // right; Shift turns an upright wheel sideways, as it does across Windows.
        float dx = event.wheelX * kWheelStep;
        float dy = -event.wheelY * kWheelStep;
        if (event.modifiers.shift && event.wheelX == 0.0f) {
            dx = -event.wheelY * kWheelStep;
            dy = 0.0f;
        }
        // A notch is the view's when it asks for an axis the view scrolls, even one already at its
        // end; one that asks only for an axis that does not scroll is left to whoever is outside.
        const bool across = dx != 0.0f && horizontallyScrollable();
        const bool down = dy != 0.0f && scrollable();
        if (!across && !down) {
            return false;
        }
        scrollTo(across ? scrollX_ + dx : scrollX_, down ? scroll_ + dy : scroll_);
        return true;
    }
    case PointerKind::Cancel:
        draggingThumb_ = false;
        draggingAcross_ = false;
        return true;
    default:
        return false;
    }
}

bool ScrollView::onKey(const KeyEvent& event) {
    if (horizontal_) {
        return event.kind == KeyKind::Down && enabled() && keyBothAxes(event);
    }
    if (event.kind != KeyKind::Down || !enabled() || !scrollable()) {
        return false;
    }
    switch (event.key) {
    case Key::PageDown:
        setScrollOffset(scroll_ + viewportHeight());
        return true;
    case Key::PageUp:
        setScrollOffset(scroll_ - viewportHeight());
        return true;
    case Key::Home:
        setScrollOffset(0.0f);
        return true;
    case Key::End:
        setScrollOffset(maxScroll());
        return true;
    case Key::Down:
        if (!focused()) {
            return false;
        }
        setScrollOffset(scroll_ + kWheelStep);
        return true;
    case Key::Up:
        if (!focused()) {
            return false;
        }
        setScrollOffset(scroll_ - kWheelStep);
        return true;
    default:
        return false;
    }
}

bool ScrollView::keyBothAxes(const KeyEvent& event) {
    // Page Up and Down, Home and End from a focused descendant, across with Shift; the arrows when
    // the view itself is focused. A key for an axis that does not scroll is left for others.
    const bool sideways = event.modifiers.shift;
    const bool down = !sideways && scrollable();
    const bool across = sideways && horizontallyScrollable();
    switch (event.key) {
    case Key::PageDown:
    case Key::PageUp: {
        const float sign = event.key == Key::PageDown ? 1.0f : -1.0f;
        if (down) {
            setScrollOffset(scroll_ + sign * viewport_.height);
        } else if (across) {
            setHorizontalOffset(scrollX_ + sign * viewport_.width);
        }
        return down || across;
    }
    case Key::Home:
    case Key::End: {
        const bool end = event.key == Key::End;
        if (down) {
            setScrollOffset(end ? maxScroll() : 0.0f);
        } else if (across) {
            setHorizontalOffset(end ? maxHorizontalScroll() : 0.0f);
        }
        return down || across;
    }
    case Key::Down:
    case Key::Up:
        if (!focused() || !scrollable()) {
            return false;
        }
        setScrollOffset(scroll_ + (event.key == Key::Down ? kWheelStep : -kWheelStep));
        return true;
    case Key::Right:
    case Key::Left:
        if (!focused() || !horizontallyScrollable()) {
            return false;
        }
        setHorizontalOffset(scrollX_ + (event.key == Key::Right ? kWheelStep : -kWheelStep));
        return true;
    default:
        return false;
    }
}

void ScrollView::describe(SemanticNode& node) const {
    node.role = SemanticRole::Group;
    node.name = "Scroll view";
}

} // namespace keel::ui
