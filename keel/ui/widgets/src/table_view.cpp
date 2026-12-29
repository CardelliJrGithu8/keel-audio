#include <keel/ui/widgets/table_view.hpp>

#include <keel/ui/core/layout.hpp>
#include <keel/ui/core/scene.hpp>

#include "widget_paint.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace keel::ui {

TableView::TableView() { setFocusable(true); }

// ---- columns and rows --------------------------------------------------------------------------

void TableView::setColumns(std::vector<TableColumn> columns) {
    columns_ = std::move(columns);
    laidOutWidth_ = -1.0f;
    headerReady_ = false;
    invalidateShapes();
    semanticChanged(SemanticChange::ItemsChanged);
    requestPaint();
}

void TableView::setRows(std::vector<TableRow> rows) {
    rows_ = std::move(rows);
    shaped_.assign(rows_.size(), Shaped{});
    // A reader parked on a row learns its row is not that row any more, exactly as a list's is told.
    semanticChanged(SemanticChange::ItemsChanged);
    if (selected_.has_value() && *selected_ >= rows_.size()) {
        selected_.reset();
    }
    hovered_.reset();
    scroll_ = std::clamp(scroll_, 0.0f, maxScroll());
    requestPaint();
}

void TableView::setSelected(std::optional<std::size_t> index) {
    if (index.has_value() && (*index >= rows_.size() || !rows_[*index].enabled)) {
        index.reset();
    }
    if (index == selected_) {
        return;
    }
    selected_ = index;
    semanticChanged(SemanticChange::SelectionChanged,
                    selected_.has_value() ? static_cast<std::uint32_t>(*selected_) : kNoSemanticItem);
    if (selected_.has_value()) {
        scrollIntoView(*selected_);
    }
    requestPaint();
}

void TableView::selectFromUser(std::optional<std::size_t> index) {
    const std::optional<std::size_t> before = selected_;
    setSelected(index);
    if (selected_ != before && onSelect_) {
        onSelect_(selected_);
    }
}

void TableView::activate() {
    if (selected_.has_value() && onActivate_) {
        onActivate_(*selected_);
    }
}

// ---- geometry ----------------------------------------------------------------------------------

void TableView::setRowHeight(float dips) {
    rowHeight_ = std::max(dips, 8.0f);
    requestLayout();
    requestPaint();
}

void TableView::setPreferredSize(Size size) {
    preferred_ = size;
    requestLayout();
}

bool TableView::scrollable() const noexcept { return contentHeight() > std::max(bounds().height - headerHeight_, 0.0f) + 0.5f; }

float TableView::maxScroll() const noexcept {
    return std::max(contentHeight() - std::max(bounds().height - headerHeight_, 0.0f), 0.0f);
}

void TableView::setScrollOffset(float offset) {
    const float clamped = std::clamp(offset, 0.0f, maxScroll());
    if (clamped == scroll_) {
        return;
    }
    scroll_ = clamped;
    requestPaint();
}

void TableView::scrollIntoView(std::size_t index) {
    if (index >= rows_.size()) {
        return;
    }
    if (bounds().height <= 0.0f) {
        reveal_ = index; // no bounds yet: the first paint does it
        return;
    }
    const float top = rowHeight_ * static_cast<float>(index);
    const float view = std::max(bounds().height - headerHeight_, 0.0f);
    setScrollOffset(std::clamp(scroll_, top + rowHeight_ - view, top));
}

Rect TableView::rowRect(std::size_t index) const noexcept {
    const Rect box = localBounds();
    return {0.0f, headerHeight_ + rowHeight_ * static_cast<float>(index) - scroll_, box.width, rowHeight_};
}

std::optional<std::size_t> TableView::rowAt(Point local) const noexcept {
    if (local.y < headerHeight_) {
        return std::nullopt; // the header is not a row
    }
    const float y = local.y - headerHeight_ + scroll_;
    if (y < 0.0f) {
        return std::nullopt;
    }
    const auto index = static_cast<std::size_t>(y / rowHeight_);
    return index < rows_.size() ? std::optional<std::size_t>{index} : std::nullopt;
}

void TableView::layoutColumns() const {
    const float width = localBounds().width;
    if (laidOutWidth_ == width && columnRects_.size() == columns_.size()) {
        return;
    }
    laidOutWidth_ = width;
    columnRects_.assign(columns_.size(), Rect{});
    const float bar = scrollable() ? kScrollbarWidth + 2.0f : 0.0f;
    float fixed = 0.0f;
    float shares = 0.0f;
    for (const TableColumn& column : columns_) {
        if (column.flexible) {
            shares += std::max(column.width, 0.0f);
        } else {
            fixed += std::max(column.width, 0.0f);
        }
    }
    // Whatever the fixed columns leave is shared out by weight; a flexible column never shrinks
    // below nothing, so a narrow table crushes them rather than pushing the fixed ones off screen.
    const float spare = std::max(width - bar - fixed, 0.0f);
    float x = 0.0f;
    for (std::size_t i = 0; i < columns_.size(); ++i) {
        const TableColumn& column = columns_[i];
        const float w = column.flexible ? (shares > 0.0f ? spare * std::max(column.width, 0.0f) / shares : 0.0f)
                                        : std::max(column.width, 0.0f);
        columnRects_[i] = Rect{x, 0.0f, w, rowHeight_};
        x += w;
    }
}

Rect TableView::columnRect(std::size_t column) const noexcept {
    layoutColumns();
    return column < columnRects_.size() ? columnRects_[column] : Rect{};
}

Rect TableView::scrollbarThumb() const noexcept {
    if (!scrollable()) {
        return {};
    }
    const Rect box = localBounds();
    const float view = std::max(box.height - headerHeight_, 0.0f);
    const float track = std::max(view - 4.0f, 1.0f);
    const float thumb = std::clamp(track * view / contentHeight(), std::min(20.0f, track), track);
    const float range = maxScroll();
    const float y = headerHeight_ + 2.0f + (range > 0.0f ? scroll_ / range : 0.0f) * (track - thumb);
    return {box.width - kScrollbarWidth - 2.0f, y, kScrollbarWidth, thumb};
}

// ---- text --------------------------------------------------------------------------------------

text::FontSpec TableView::fontSpec(ThemeKey role) const {
    const ThemeFont& font = theme().font(role);
    text::FontSpec spec;
    spec.sizePx = font.sizePx;
    spec.weight = font.weight;
    if (text::FontLibrary* library = fonts()) {
        auto id = library->defaultFont();
        spec.font = id.ok() ? id.value() : text::kNoFont;
    }
    return spec;
}

void TableView::ensureMetrics() {
    if (metricsReady_) {
        return;
    }
    text::FontLibrary* library = fonts();
    if (library == nullptr) {
        return;
    }
    metrics_ = library->metrics(fontSpec(theme::kFontLabel));
    smallMetrics_ = library->metrics(fontSpec(theme::kFontSmall));
    metricsReady_ = true;
    if (!headerReady_) {
        std::vector<text::ShapedGlyph> scratch;
        headerShaped_.assign(columns_.size(), GlyphRun{});
        const text::FontSpec spec = fontSpec(theme::kFontSmall);
        if (spec.font != text::kNoFont) {
            for (std::size_t i = 0; i < columns_.size(); ++i) {
                static_cast<void>(text::layoutLine(*library, spec, columns_[i].title, {0.0f, 0.0f}, headerShaped_[i], scratch));
            }
            headerReady_ = true;
        }
    }
}

void TableView::ensureShaped(std::size_t index) {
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
    std::vector<text::ShapedGlyph> scratch;
    const TableRow& row = rows_[index];
    s.cells.assign(columns_.size(), GlyphRun{});
    s.advances.assign(columns_.size(), 0.0f);
    for (std::size_t c = 0; c < columns_.size(); ++c) {
        const std::string& cell = c < row.cells.size() ? row.cells[c] : std::string();
        s.advances[c] = text::layoutLine(*library, spec, cell, {0.0f, 0.0f}, s.cells[c], scratch);
    }
    s.done = true;
}

void TableView::invalidateShapes() {
    for (Shaped& s : shaped_) {
        s.done = false;
    }
    metricsReady_ = false;
    headerReady_ = false;
}

// ---- element -----------------------------------------------------------------------------------

Size TableView::measure(const BoxConstraints& constraints) { return layout::applySizeStyle(layout(), preferred_, constraints); }

void TableView::paint(Painter& painter) {
    if (reveal_.has_value() && bounds().height > 0.0f) {
        const std::size_t index = *reveal_;
        reveal_.reset();
        scrollIntoView(index);
    }
    scroll_ = std::clamp(scroll_, 0.0f, maxScroll());
    const Theme& t = theme();
    const Rect box = localBounds();
    const float radius = t.metric(theme::kMetricRadius, 6.0f);
    float reach = 0.0f; // every part's look: the ink outset, set once below
    LookState boxLook;
    boxLook.enabled = enabled();
    boxLook.seed = detail::lookSeed("table", size());
    const bool boxDrawn = detail::paintLookPart(*this, painter, LookPart::List, box, boxLook, lookScratch_, reach);
    if (!boxDrawn) {
        painter.fillRoundedRect({box, radius}, t.color(theme::kColorTrack));
    }
    ensureMetrics();
    laidOutWidth_ = -1.0f; // the scrollbar's presence changes the shares
    layoutColumns();
    const Color selection = t.color(theme::kColorSelection, t.color(theme::kColorAccent).withAlpha(0.35f));
    const bool bar = scrollable();
    const float bandWidth = std::max(box.width - 4.0f - (bar ? kScrollbarWidth + 2.0f : 0.0f), 1.0f);

    painter.save();
    painter.clipRect(box.inset(1.0f, 1.0f));
    // The header: the titles, and a line under them so the rows read as being below rather than
    // among them.
    if (headerReady_) {
        LookState look;
        look.header = true;
        look.enabled = enabled();
        if (!detail::paintLookPart(*this, painter, LookPart::Row, {2.0f, 0.0f, bandWidth, headerHeight_}, look, lookScratch_, reach)) {
            StrokeStyle rule;
            rule.width = t.metric(theme::kMetricBorder, 1.0f);
            painter.strokeLine({0.0f, headerHeight_ - rule.width * 0.5f}, {box.width, headerHeight_ - rule.width * 0.5f}, rule,
                               t.color(theme::kColorBorder));
        }
        const float baseline = (headerHeight_ - (smallMetrics_.ascent + smallMetrics_.descent)) * 0.5f + smallMetrics_.ascent;
        for (std::size_t c = 0; c < columns_.size() && c < headerShaped_.size(); ++c) {
            if (headerShaped_[c].glyphs.empty()) {
                continue;
            }
            const Rect col = columnRects_[c];
            painter.save();
            painter.translate(col.x + kPadX, baseline);
            painter.drawGlyphs(headerShaped_[c], t.color(theme::kColorTextMuted));
            painter.restore();
        }
    }
    painter.restore();

    // The rows, below the header: one scrolled partly up under it is cut at its foot.
    painter.save();
    painter.clipRect({1.0f, headerHeight_, std::max(box.width - 2.0f, 0.0f), std::max(box.height - headerHeight_ - 1.0f, 0.0f)});
    const auto first = static_cast<std::size_t>(std::max(scroll_ / rowHeight_, 0.0f));
    for (std::size_t i = first; i < rows_.size(); ++i) {
        const Rect r = rowRect(i);
        if (r.y >= box.height) {
            break;
        }
        if (r.bottom() <= headerHeight_) {
            continue; // scrolled up under the header
        }
        const Rect band{r.x + 2.0f, r.y, bandWidth, r.height};
        LookState look;
        look.checked = selected_ == i;
        look.hovered = hovered_ == i;
        look.focused = focused();
        look.enabled = enabled() && rows_[i].enabled;
        look.index = static_cast<std::uint32_t>(i);
        if (!detail::paintLookPart(*this, painter, LookPart::Row, band, look, lookScratch_, reach)) {
            if (selected_ == i) {
                painter.fillRoundedRect({band, 4.0f}, focused() ? selection : selection.scaledAlpha(0.7f));
            } else if (hovered_ == i && enabled()) {
                painter.fillRoundedRect({band, 4.0f}, t.color(theme::kColorHover));
            }
        }
        ensureShaped(i);
        const Shaped& s = shaped_[i];
        if (!s.done) {
            continue;
        }
        const float baseline = r.y + (r.height - (metrics_.ascent + metrics_.descent)) * 0.5f + metrics_.ascent;
        const Color ink = t.color(rows_[i].enabled && enabled() ? theme::kColorText : theme::kColorTextMuted);
        for (std::size_t c = 0; c < s.cells.size() && c < columnRects_.size(); ++c) {
            if (s.cells[c].glyphs.empty()) {
                continue;
            }
            const Rect col = columnRects_[c];
            const float x = columns_[c].align == ColumnAlign::Right ? col.right() - kPadX - s.advances[c] : col.x + kPadX;
            painter.save();
            painter.clipRect({col.x, r.y, col.width, r.height});
            painter.translate(x, baseline);
            painter.drawGlyphs(s.cells[c], ink);
            painter.restore();
        }
    }
    painter.restore();

    const Rect thumb = scrollbarThumb();
    if (!thumb.isEmpty()) {
        const Rect track{thumb.x, headerHeight_ + 2.0f, thumb.width, std::max(box.height - headerHeight_ - 4.0f, 1.0f)};
        LookState look;
        look.vertical = true;
        look.origin = (thumb.y - track.y) / track.height;
        look.value = (thumb.bottom() - track.y) / track.height;
        look.pressed = draggingThumb_;
        look.enabled = enabled();
        look.seed = boxLook.seed;
        if (!detail::paintLookPart(*this, painter, LookPart::Scrollbar, track, look, lookScratch_, reach)) {
            painter.fillRoundedRect({thumb, kScrollbarWidth * 0.5f},
                                    t.color(theme::kColorTextMuted).scaledAlpha(draggingThumb_ ? 0.9f : 0.5f));
        }
    }
    if (!boxDrawn) {
        StrokeStyle stroke;
        stroke.width = t.metric(theme::kMetricBorder, 1.0f);
        painter.strokeRoundedRect({box.inset(stroke.width * 0.5f, stroke.width * 0.5f), radius}, stroke, t.color(theme::kColorBorder));
    }
    setInkOutset(reach);
}

void TableView::paintOverlay(Painter& painter) {
    if (!focused()) {
        return;
    }
    StrokeStyle ring;
    ring.width = theme().metric(theme::kMetricFocusRing, 2.0f);
    const float radius = theme().metric(theme::kMetricRadius, 6.0f) + ring.width;
    painter.strokeRoundedRect({localBounds().outset(ring.width * 0.5f + 1.0f, ring.width * 0.5f + 1.0f), radius}, ring,
                              theme().color(theme::kColorFocus));
}

bool TableView::onPointer(const PointerEvent& event) {
    switch (event.kind) {
    case PointerKind::Down: {
        if (event.button != PointerButton::Primary || !enabled()) {
            return false;
        }
        const Rect thumb = scrollbarThumb();
        if (!thumb.isEmpty() && thumb.outset(3.0f, 0.0f).contains(event.position)) {
            draggingThumb_ = true;
            dragStartY_ = event.position.y;
            dragStartScroll_ = scroll_;
            requestPaint();
            return true;
        }
        if (event.position.y < headerHeight_) {
            // A title press is a sort request; the view has no opinion about order.
            layoutColumns();
            for (std::size_t c = 0; c < columnRects_.size(); ++c) {
                if (event.position.x >= columnRects_[c].x && event.position.x < columnRects_[c].right()) {
                    if (onHeaderClick_) {
                        onHeaderClick_(c);
                    }
                    break;
                }
            }
            return true;
        }
        if (const std::optional<std::size_t> row = rowAt(event.position); row.has_value() && rows_[*row].enabled) {
            selectFromUser(row);
            if (event.clickCount >= 2) {
                activate();
            }
        }
        return true;
    }
    case PointerKind::Move: {
        if (draggingThumb_) {
            const float view = std::max(bounds().height - headerHeight_, 0.0f);
            const float track = std::max(view - 4.0f, 1.0f);
            const float thumb = std::clamp(track * view / contentHeight(), std::min(20.0f, track), track);
            const float span = std::max(track - thumb, 1.0f);
            setScrollOffset(dragStartScroll_ + (event.position.y - dragStartY_) / span * maxScroll());
            return true;
        }
        const std::optional<std::size_t> row = rowAt(event.position);
        if (row != hovered_) {
            hovered_ = row;
            requestPaint();
        }
        return true;
    }
    case PointerKind::Up:
        if (draggingThumb_) {
            draggingThumb_ = false;
            requestPaint();
            return true;
        }
        return true;
    case PointerKind::Leave:
        if (hovered_.has_value()) {
            hovered_.reset();
            requestPaint();
        }
        return false;
    case PointerKind::Wheel:
        setScrollOffset(scroll_ - event.wheelY * rowHeight_ * 3.0f);
        return true;
    case PointerKind::Cancel:
        draggingThumb_ = false;
        return false;
    default:
        break;
    }
    return false;
}

bool TableView::onKey(const KeyEvent& event) {
    if (event.kind != KeyKind::Down || !enabled() || rows_.empty()) {
        return false;
    }
    const auto step = [this](std::optional<std::size_t> from, int direction, std::size_t by) -> std::optional<std::size_t> {
        const auto count = static_cast<std::ptrdiff_t>(rows_.size());
        std::ptrdiff_t at = from.has_value() ? static_cast<std::ptrdiff_t>(*from) : (direction > 0 ? -1 : count);
        for (std::size_t taken = 0; taken < by; ++taken) {
            std::ptrdiff_t next = at + direction;
            while (next >= 0 && next < count && !rows_[static_cast<std::size_t>(next)].enabled) {
                next += direction;
            }
            if (next < 0 || next >= count) {
                break;
            }
            at = next;
        }
        return at >= 0 && at < count && rows_[static_cast<std::size_t>(at)].enabled
                   ? std::optional<std::size_t>{static_cast<std::size_t>(at)}
                   : from;
    };
    const auto page = static_cast<std::size_t>(
        std::max(std::floor(std::max(bounds().height - headerHeight_, 0.0f) / rowHeight_) - 1.0f, 1.0f));
    switch (event.key) {
    case Key::Up:
        selectFromUser(step(selected_, -1, 1));
        return true;
    case Key::Down:
        selectFromUser(step(selected_, 1, 1));
        return true;
    case Key::PageUp:
        selectFromUser(step(selected_, -1, page));
        return true;
    case Key::PageDown:
        selectFromUser(step(selected_, 1, page));
        return true;
    case Key::Home:
        selectFromUser(step(std::nullopt, 1, 1));
        return true;
    case Key::End:
        selectFromUser(step(std::nullopt, -1, 1));
        return true;
    case Key::Enter:
    case Key::NumpadEnter:
    case Key::Space:
        activate();
        return true;
    default:
        break;
    }
    return false;
}

void TableView::onHoverChanged(bool hovered) {
    if (!hovered && hovered_.has_value()) {
        hovered_.reset();
        requestPaint();
    }
}

void TableView::onThemeChanged() {
    invalidateShapes();
    requestPaint();
}

void TableView::onAttached() {
    Element::onAttached();
    invalidateShapes();
}

// ---- semantics ---------------------------------------------------------------------------------

void TableView::describe(SemanticNode& node) const {
    node.role = SemanticRole::List;
    if (selected_.has_value()) {
        node.selectedItem = static_cast<std::uint32_t>(*selected_);
        const TableRow& row = rows_[*selected_];
        node.value = row.cells.empty() ? std::string() : row.cells.front();
    }
}

std::uint32_t TableView::itemCount() const noexcept { return static_cast<std::uint32_t>(rows_.size()); }

bool TableView::describeItem(std::uint32_t index, SemanticItem& out) const {
    if (index >= rows_.size()) {
        return false;
    }
    const TableRow& row = rows_[index];
    out.role = SemanticRole::ListItem;
    // A row is its cells, read in order and named by their columns, because "Cutoff" alone says
    // nothing about which of a table's five columns it came from.
    for (std::size_t c = 0; c < row.cells.size(); ++c) {
        if (row.cells[c].empty()) {
            continue;
        }
        if (!out.name.empty()) {
            out.name += ", ";
        }
        if (c < columns_.size() && !columns_[c].title.empty()) {
            out.name += columns_[c].title;
            out.name += ' ';
        }
        out.name += row.cells[c];
    }
    out.enabled = row.enabled && enabled();
    out.selected = selected_.has_value() && *selected_ == index;
    out.bounds = rowRect(index);
    if (row.enabled && enabled()) {
        out.actions.add(SemanticAction::Select).add(SemanticAction::Invoke).add(SemanticAction::Reveal);
    }
    return true;
}

std::uint32_t TableView::itemAtPoint(Point local) const noexcept {
    const std::optional<std::size_t> row = rowAt(local);
    return row.has_value() ? static_cast<std::uint32_t>(*row) : kNoSemanticItem;
}

base::Status TableView::perform(const SemanticRequest& request) {
    if (request.item == kNoSemanticItem || request.item >= rows_.size()) {
        return Element::perform(request);
    }
    const std::size_t index = static_cast<std::size_t>(request.item);
    switch (request.action) {
    case SemanticAction::Select:
    case SemanticAction::Invoke:
        if (!rows_[index].enabled) {
            return semanticError(SemanticError::Refused, "that row cannot be chosen");
        }
        selectFromUser(index);
        if (request.action == SemanticAction::Invoke) {
            activate();
        }
        return base::Status::success();
    case SemanticAction::Reveal:
        scrollIntoView(index);
        return base::Status::success();
    default:
        return Element::perform(request);
    }
}

} // namespace keel::ui
