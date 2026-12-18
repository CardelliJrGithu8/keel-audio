#include <keel/ui/widgets/menu.hpp>

#include <keel/ui/core/layout.hpp>

#include "widget_paint.hpp"

#include <algorithm>

namespace keel::ui {

Menu::Menu() { setFocusable(true); }

void Menu::setItems(std::vector<MenuItem> items) {
    items_ = std::move(items);
    shaped_.assign(items_.size(), Shaped{});
    if (highlighted_.has_value() && !activatable(*highlighted_)) {
        highlighted_.reset();
    }
    // A new list starts at its top, and its highlight comes into view once the new rows are laid out:
    // the bounds this menu has now may belong to the last list.
    scroll_ = 0.0f;
    revealPending_ = true;
    requestLayout();
    requestPaint();
}

void Menu::setHighlighted(std::optional<std::size_t> index) {
    highlightUnderPointer(index);
    if (highlighted_.has_value()) {
        scrollIntoView(*highlighted_);
    }
}

void Menu::highlightUnderPointer(std::optional<std::size_t> index) {
    if (index.has_value() && !activatable(*index)) {
        index.reset();
    }
    if (index == highlighted_) {
        return;
    }
    highlighted_ = index;
    requestPaint();
    // The highlighted row IS the keyboard focus while the menu holds it (describe() says so through
    // focusedItem), so moving it is a focus move a reader must hear - on the row's own provider, which
    // the bridge raises for an event that names an item. Until 2026-09-23 this posted nothing: a reader
    // heard the menu open and then silence through every arrow press (found while answering High
    // Wired Nerves, whose rack and keyboard follow this widget's pattern).
    if (focused()) {
        semanticChanged(SemanticChange::FocusMoved,
                        highlighted_.has_value() ? static_cast<std::uint32_t>(*highlighted_) : kNoSemanticItem);
    }
}

void Menu::activate(std::size_t index) {
    if (!activatable(index)) {
        return;
    }
    if (onActivate_) {
        // A copy is called: the owner may take its callback back from inside it (a dropdown that is
        // destroyed by what the callback tells its product does), and that must not destroy the
        // closure that is running.
        const std::function<void(std::size_t)> callback = onActivate_;
        callback(index);
    }
}

std::optional<std::size_t> Menu::itemAt(Point local) const noexcept {
    if (!localBounds().contains(local)) {
        return std::nullopt;
    }
    const float at = local.y + scroll_; // among the rows
    float y = kPadY;
    for (std::size_t i = 0; i < items_.size(); ++i) {
        const float h = items_[i].separator ? kSeparatorHeight : rowHeight_;
        if (at >= y && at < y + h) {
            return i;
        }
        y += h;
    }
    return std::nullopt;
}

Rect Menu::contentItemRect(std::size_t index) const noexcept {
    float y = kPadY;
    for (std::size_t i = 0; i < items_.size() && i < index; ++i) {
        y += items_[i].separator ? kSeparatorHeight : rowHeight_;
    }
    const float h = index < items_.size() && items_[index].separator ? kSeparatorHeight : rowHeight_;
    return {0.0f, y, bounds().width, h};
}

Rect Menu::itemRect(std::size_t index) const noexcept {
    Rect r = contentItemRect(index);
    r.y -= scroll_;
    return r;
}

float Menu::contentHeight() const noexcept {
    float height = 2.0f * kPadY;
    for (const MenuItem& item : items_) {
        height += item.separator ? kSeparatorHeight : rowHeight_;
    }
    return height;
}

float Menu::maxScroll() const noexcept { return std::max(contentHeight() - bounds().height, 0.0f); }

void Menu::setScrollOffset(float offset) {
    const float clamped = std::clamp(offset, 0.0f, maxScroll());
    if (clamped == scroll_) {
        return;
    }
    scroll_ = clamped;
    requestPaint();
}

void Menu::scrollIntoView(std::size_t index) {
    if (index >= items_.size() || bounds().height <= 0.0f) {
        return;
    }
    const Rect r = contentItemRect(index);
    // The padding above the first row and below the last comes into view with them.
    const float top = index == 0 ? 0.0f : r.y;
    const float bottom = index + 1 == items_.size() ? contentHeight() : r.bottom();
    float target = scroll_;
    if (top < target) {
        target = top;
    } else if (bottom > target + bounds().height) {
        target = bottom - bounds().height;
    }
    setScrollOffset(target);
}

std::optional<std::size_t> Menu::step(std::optional<std::size_t> from, int direction) const noexcept {
    if (items_.empty()) {
        return std::nullopt;
    }
    const std::size_t count = items_.size();
    std::size_t index = from.has_value() ? *from : (direction > 0 ? count - 1 : 0);
    for (std::size_t n = 0; n < count; ++n) {
        index = direction > 0 ? (index + 1) % count : (index + count - 1) % count;
        if (activatable(index)) {
            return index;
        }
    }
    return from;
}

// ---- shaping -----------------------------------------------------------------------------------

text::FontSpec Menu::fontSpec(ThemeKey role) const {
    const ThemeFont& font = theme().font(role);
    text::FontSpec spec;
    spec.sizePx = font.sizePx;
    spec.weight = font.weight;
    if (text::FontLibrary* library = fonts()) {
        const auto id = library->defaultFont();
        spec.font = id.ok() ? id.value() : text::kNoFont;
    }
    return spec;
}

void Menu::ensureMetrics() {
    if (metricsReady_) {
        return;
    }
    text::FontLibrary* library = fonts();
    if (library == nullptr) {
        return;
    }
    metrics_ = library->metrics(fontSpec(theme::kFontLabel));
    smallMetrics_ = library->metrics(fontSpec(theme::kFontSmall));
    rowHeight_ = std::max(theme().metric(theme::kMetricControlHeight, 24.0f), metrics_.ascent + metrics_.descent + 6.0f);
    metricsReady_ = true;
}

void Menu::ensureShaped(std::size_t index) {
    Shaped& s = shaped_[index];
    if (s.done) {
        return;
    }
    text::FontLibrary* library = fonts();
    if (library == nullptr) {
        return;
    }
    const text::FontSpec spec = fontSpec(theme::kFontLabel);
    if (spec.font == text::kNoFont) {
        return;
    }
    const MenuItem& item = items_[index];
    s.textAdvance = text::layoutLine(*library, spec, item.text, {0.0f, 0.0f}, s.text, scratch_);
    s.detailAdvance = text::layoutLine(*library, fontSpec(theme::kFontSmall), item.detail, {0.0f, 0.0f}, s.detail, scratch_);
    s.done = true;
}

void Menu::invalidateShapes() {
    for (Shaped& s : shaped_) {
        s.done = false;
    }
    metricsReady_ = false;
}

float Menu::widthOf(std::size_t index) {
    ensureShaped(index);
    const Shaped& s = shaped_[index];
    const MenuItem& item = items_[index];
    const float textWidth = s.done ? s.textAdvance : static_cast<float>(item.text.size()) * 7.0f;
    const float detailWidth = item.detail.empty() ? 0.0f : (s.done ? s.detailAdvance : static_cast<float>(item.detail.size()) * 6.0f) + kDetailGap;
    return kPadX + kCheckWidth + textWidth + detailWidth + kPadX;
}

// ---- element -----------------------------------------------------------------------------------

Size Menu::measure(const BoxConstraints& constraints) {
    ensureMetrics();
    float width = kMinWidth;
    float height = 2.0f * kPadY;
    for (std::size_t i = 0; i < items_.size(); ++i) {
        width = std::max(width, widthOf(i));
        height += items_[i].separator ? kSeparatorHeight : rowHeight_;
    }
    return layout::applySizeStyle(layout(), Size{width, height}, constraints);
}

void Menu::layoutChildren() {
    Element::layoutChildren();
    // The height may have changed: keep the scroll inside the rows, and bring a new list's highlight
    // into view now that its bounds are its own.
    scroll_ = std::clamp(scroll_, 0.0f, maxScroll());
    if (revealPending_ && bounds().height > 0.0f) {
        revealPending_ = false;
        if (highlighted_.has_value()) {
            scrollIntoView(*highlighted_);
        }
    }
}

void Menu::paint(Painter& painter) {
    ensureMetrics();
    const Theme& t = theme();
    const Color selection = t.color(theme::kColorSelection, t.color(theme::kColorAccent).withAlpha(0.35f));
    StrokeStyle hair;
    hair.width = 1.0f;
    const float height = bounds().height;
    float reach = 0.0f; // the rows' looks and the bar's: the ink outset, set once below
    painter.save();
    painter.clipRect(localBounds()); // rows scrolled out of view stay inside the menu
    for (std::size_t i = 0; i < items_.size(); ++i) {
        const MenuItem& item = items_[i];
        const Rect r = itemRect(i);
        if (r.bottom() <= 0.0f || r.y >= height) {
            continue; // out of view
        }
        // A look draws the row: its highlight, its check, or the separator it is. The text is the menu's.
        LookState look;
        look.hovered = highlighted_ == i;
        look.checked = item.checked;
        look.separator = item.separator;
        look.enabled = item.enabled && enabled();
        look.seed = detail::lookSeed(item.text, r.size());
        const bool drawn = detail::paintLookPart(*this, painter, LookPart::MenuItem, r, look, lookScratch_, reach);
        if (item.separator) {
            if (!drawn) {
                const float y = r.y + r.height * 0.5f;
                painter.strokeLine({r.x + kPadX, y}, {r.right() - kPadX, y}, hair, t.color(theme::kColorBorder));
            }
            continue;
        }
        if (!drawn && highlighted_ == i) {
            painter.fillRoundedRect({Rect{r.x + 2.0f, r.y, std::max(r.width - 4.0f, 1.0f), r.height}, 4.0f}, selection);
        }
        const Color ink = t.color(item.enabled && enabled() ? theme::kColorText : theme::kColorTextMuted);
        if (!drawn && item.checked) {
            // A check mark: two strokes.
            StrokeStyle mark;
            mark.width = 2.0f;
            mark.cap = LineCap::Round;
            const float cx = r.x + kPadX + 4.0f;
            const float cy = r.y + r.height * 0.5f;
            painter.strokeLine({cx, cy}, {cx + 3.5f, cy + 3.5f}, mark, ink);
            painter.strokeLine({cx + 3.5f, cy + 3.5f}, {cx + 9.0f, cy - 4.0f}, mark, ink);
        }
        ensureShaped(i);
        const Shaped& s = shaped_[i];
        if (!s.done) {
            continue;
        }
        const float baseline = r.y + (r.height - (metrics_.ascent + metrics_.descent)) * 0.5f + metrics_.ascent;
        if (!s.text.glyphs.empty()) {
            painter.save();
            painter.translate(r.x + kPadX + kCheckWidth, baseline);
            painter.drawGlyphs(s.text, ink);
            painter.restore();
        }
        if (!s.detail.glyphs.empty()) {
            const float smallBaseline = r.y + (r.height - (smallMetrics_.ascent + smallMetrics_.descent)) * 0.5f + smallMetrics_.ascent;
            painter.save();
            painter.translate(r.right() - kPadX - s.detailAdvance, smallBaseline);
            painter.drawGlyphs(s.detail, t.color(theme::kColorTextMuted));
            painter.restore();
        }
    }
    painter.restore();
    if (scrollable()) {
        // Where the view is among the rows: a thin bar at the right. The wheel and the keys move it.
        const float content = contentHeight();
        const float thumb = std::max(height * height / content, 16.0f);
        const float y = scroll_ / maxScroll() * (height - thumb);
        const Rect bar{bounds().width - 5.0f, y + 2.0f, 3.0f, std::max(thumb - 4.0f, 4.0f)};
        const Rect track{bar.x, 2.0f, bar.width, std::max(height - 4.0f, 1.0f)};
        LookState look;
        look.vertical = true;
        look.origin = (bar.y - track.y) / track.height;
        look.value = (bar.bottom() - track.y) / track.height;
        look.enabled = enabled();
        look.seed = detail::lookSeed("menu", size());
        if (!detail::paintLookPart(*this, painter, LookPart::Scrollbar, track, look, lookScratch_, reach)) {
            painter.fillRoundedRect({bar, 1.5f}, t.color(theme::kColorTextMuted).withAlpha(0.6f));
        }
    }
    setInkOutset(reach);
}

bool Menu::onPointer(const PointerEvent& event) {
    switch (event.kind) {
    case PointerKind::Move: {
        const std::optional<std::size_t> under = itemAt(event.position);
        highlightUnderPointer(under.has_value() && activatable(*under) ? under : std::nullopt);
        return false;
    }
    case PointerKind::Leave:
        highlightUnderPointer(std::nullopt);
        return false;
    case PointerKind::Wheel: {
        if (!scrollable()) {
            return false; // a list that fits lets the wheel through
        }
        revealPending_ = false; // the person scrolls: a later layout must not take the view back
        setScrollOffset(scroll_ - event.wheelY * rowHeight_ * 3.0f);
        const std::optional<std::size_t> under = itemAt(event.position); // the rows moved under the pointer
        highlightUnderPointer(under.has_value() && activatable(*under) ? under : std::nullopt);
        return true;
    }
    case PointerKind::Down:
        return event.button == PointerButton::Primary && enabled();
    case PointerKind::Up: {
        if (event.button != PointerButton::Primary || !enabled()) {
            return false;
        }
        if (const std::optional<std::size_t> under = itemAt(event.position); under.has_value()) {
            activate(*under);
        }
        return true;
    }
    default:
        return false;
    }
}

bool Menu::onKey(const KeyEvent& event) {
    if (event.kind != KeyKind::Down || !enabled()) {
        return false;
    }
    switch (event.key) {
    case Key::Down:
        setHighlighted(step(highlighted_, 1));
        return true;
    case Key::Up:
        setHighlighted(step(highlighted_, -1));
        return true;
    case Key::Home:
        setHighlighted(step(std::nullopt, 1));
        return true;
    case Key::End:
        setHighlighted(step(std::nullopt, -1));
        return true;
    case Key::Enter:
    case Key::Space:
        if (highlighted_.has_value()) {
            activate(*highlighted_);
        }
        return true;
    case Key::Escape:
        if (onDismiss_) {
            const Callback callback = onDismiss_; // a copy, as in activate()
            callback();
        }
        return true;
    default:
        return false;
    }
}

void Menu::onHoverChanged(bool hovered) {
    if (!hovered) {
        highlightUnderPointer(std::nullopt);
    }
}

void Menu::onThemeChanged() {
    invalidateShapes();
    requestLayout();
}

void Menu::onAttached() { invalidateShapes(); }

void Menu::describe(SemanticNode& node) const {
    node.role = SemanticRole::Menu;
    node.name = "Menu";
    if (highlighted_.has_value() && *highlighted_ < items_.size()) {
        node.value = items_[*highlighted_].text;
        node.focusedItem = static_cast<std::uint32_t>(*highlighted_);
    }
}

std::uint32_t Menu::itemCount() const noexcept { return static_cast<std::uint32_t>(items_.size()); }

bool Menu::describeItem(std::uint32_t index, SemanticItem& out) const {
    if (index >= items_.size()) {
        return false;
    }
    const MenuItem& item = items_[index];
    // A divider is described rather than skipped, so the indices a bridge holds stay dense and a
    // reader can say "three of seven" and mean it.
    out.role = item.separator ? SemanticRole::Separator : SemanticRole::MenuItem;
    out.name = item.text;
    out.value = item.detail;
    out.enabled = item.enabled && enabled();
    out.checked = item.checked;
    out.focused = highlighted_.has_value() && *highlighted_ == index;
    out.bounds = itemRect(index);
    if (!item.separator && out.enabled) {
        out.actions.add(SemanticAction::Invoke);
    }
    return true;
}

std::uint32_t Menu::itemAtPoint(Point local) const noexcept {
    for (std::size_t i = 0; i < items_.size(); ++i) {
        if (itemRect(i).contains(local)) {
            return static_cast<std::uint32_t>(i);
        }
    }
    return kNoSemanticItem;
}

base::Status Menu::perform(const SemanticRequest& request) {
    if (request.item == kNoSemanticItem || request.item >= items_.size()) {
        return Element::perform(request);
    }
    const std::size_t index = static_cast<std::size_t>(request.item);
    if (request.action != SemanticAction::Invoke && request.action != SemanticAction::Select) {
        return Element::perform(request);
    }
    if (items_[index].separator || !items_[index].enabled) {
        return semanticError(SemanticError::Refused, "that entry cannot be chosen");
    }
    activate(index);
    return base::Status::success();
}

} // namespace keel::ui
