#include <keel/ui/widgets/list_view.hpp>

#include <keel/ui/core/layout.hpp>
#include <keel/ui/core/scene.hpp>

#include "widget_paint.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace keel::ui {

namespace {

constexpr char kEllipsis[] = "\xe2\x80\xa6"; // U+2026

[[nodiscard]] bool continuation(char c) noexcept { return (static_cast<unsigned char>(c) & 0xC0u) == 0x80u; }

} // namespace

ListView::ListView() { setFocusable(true); }

// ---- rows and selection ------------------------------------------------------------------------

void ListView::setRows(std::vector<ListRow> rows) {
    rows_ = std::move(rows);
    shaped_.assign(rows_.size(), Shaped{});
    // The epoch moves so a bridge parked on row 412 knows its row is not that row any more: a
    // preset browser refills its list on every keystroke of the search field.
    semanticChanged(SemanticChange::ItemsChanged);
    if (selected_.has_value() && !selectable(*selected_)) {
        selected_.reset();
    }
    hovered_.reset();
    scroll_ = std::clamp(scroll_, 0.0f, maxScroll());
    requestPaint();
}

void ListView::setSelected(std::optional<std::size_t> index) {
    if (index.has_value() && !selectable(*index)) {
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

void ListView::selectFromUser(std::optional<std::size_t> index) {
    const std::optional<std::size_t> before = selected_;
    setSelected(index);
    if (selected_ != before && onSelect_) {
        onSelect_(selected_);
    }
}

void ListView::activate() {
    if (selected_.has_value() && onActivate_) {
        onActivate_(*selected_);
    }
}

void ListView::setRowHeight(float dips) {
    rowHeight_ = std::max(dips, 8.0f);
    scroll_ = std::clamp(scroll_, 0.0f, maxScroll());
    requestPaint();
}

void ListView::setPreferredSize(Size size) {
    preferred_ = size;
    requestLayout();
}

// ---- scrolling ---------------------------------------------------------------------------------

float ListView::maxScroll() const noexcept { return std::max(contentHeight() - bounds().height, 0.0f); }

void ListView::setScrollOffset(float offset) {
    const float clamped = std::clamp(offset, 0.0f, maxScroll());
    if (clamped == scroll_) {
        return;
    }
    scroll_ = clamped;
    requestPaint();
}

void ListView::scrollIntoView(std::size_t index) {
    if (index >= rows_.size()) {
        return;
    }
    if (bounds().height <= 0.0f) {
        reveal_ = index; // no size yet: done at the first paint
        return;
    }
    const float top = rowHeight_ * static_cast<float>(index);
    const float bottom = top + rowHeight_;
    float target = scroll_;
    if (top < target) {
        target = top;
    } else if (bottom > target + bounds().height) {
        target = bottom - bounds().height;
    }
    setScrollOffset(target);
}

std::optional<std::size_t> ListView::rowAt(Point local) const noexcept {
    if (!localBounds().contains(local) || rowHeight_ <= 0.0f) {
        return std::nullopt;
    }
    const float y = local.y + scroll_;
    if (y < 0.0f) {
        return std::nullopt;
    }
    const auto index = static_cast<std::size_t>(y / rowHeight_);
    return index < rows_.size() ? std::optional<std::size_t>(index) : std::nullopt;
}

Rect ListView::rowRect(std::size_t index) const noexcept {
    return {0.0f, rowHeight_ * static_cast<float>(index) - scroll_, bounds().width, rowHeight_};
}

Rect ListView::scrollbarThumb() const noexcept {
    if (!scrollable()) {
        return {};
    }
    const Rect box = localBounds();
    const float track = std::max(box.height - 4.0f, 1.0f);
    const float thumb = std::clamp(track * box.height / contentHeight(), std::min(20.0f, track), track);
    const float range = maxScroll();
    const float y = 2.0f + (range > 0.0f ? scroll_ / range : 0.0f) * (track - thumb);
    return {box.width - kScrollbarWidth - 2.0f, y, kScrollbarWidth, thumb};
}

std::optional<std::size_t> ListView::step(std::optional<std::size_t> from, int direction, std::size_t count) const noexcept {
    if (rows_.empty() || count == 0) {
        return from;
    }
    std::optional<std::size_t> result = from;
    std::size_t index = from.has_value() ? *from : (direction > 0 ? 0 : rows_.size() - 1);
    bool first = !from.has_value(); // without a selection the first candidate is the edge row itself
    for (std::size_t moved = 0; moved < count;) {
        if (!first) {
            if (direction > 0) {
                if (index + 1 >= rows_.size()) {
                    break;
                }
                ++index;
            } else {
                if (index == 0) {
                    break;
                }
                --index;
            }
        }
        first = false;
        if (selectable(index)) {
            result = index;
            ++moved;
        }
    }
    return result;
}

void ListView::typeAhead(char c) {
    if (rows_.empty()) {
        return;
    }
    const std::size_t start = selected_.has_value() ? *selected_ + 1 : 0;
    for (std::size_t n = 0; n < rows_.size(); ++n) {
        const std::size_t index = (start + n) % rows_.size();
        if (!selectable(index) || rows_[index].text.empty()) {
            continue;
        }
        if (std::tolower(static_cast<unsigned char>(rows_[index].text[0])) == std::tolower(static_cast<unsigned char>(c))) {
            selectFromUser(index);
            return;
        }
    }
}

// ---- shaping -----------------------------------------------------------------------------------

text::FontSpec ListView::fontSpec(ThemeKey role) const {
    const ThemeFont& font = theme().font(role);
    if (scene() != nullptr) return scene()->resolveFont(font);
    text::FontSpec spec;
    spec.sizePx = font.sizePx;
    spec.weight = font.weight;
    if (text::FontLibrary* library = fonts()) {
        auto id = library->defaultFont();
        spec.font = id.ok() ? id.value() : text::kNoFont;
    }
    return spec;
}

void ListView::ensureMetrics() {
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
}

void ListView::ensureShaped(std::size_t index) {
    Shaped& s = shaped_[index];
    if (s.done) {
        return;
    }
    text::FontLibrary* library = fonts();
    if (library == nullptr) {
        return;
    }
    const ListRow& row = rows_[index];
    const text::FontSpec textSpec = fontSpec(row.header ? theme::kFontSmall : theme::kFontLabel);
    if (textSpec.font == text::kNoFont) {
        return;
    }
    s.textAdvance = text::layoutLine(*library, textSpec, row.text, {0.0f, 0.0f}, s.text, scratch_);
    s.detailAdvance = text::layoutLine(*library, fontSpec(theme::kFontSmall), row.detail, {0.0f, 0.0f}, s.detail, scratch_);
    s.done = true;
}

const GlyphRun& ListView::fitText(std::size_t index, float room) {
    Shaped& s = shaped_[index];
    if (s.textAdvance <= room) {
        s.elided = false;
        return s.text;
    }
    if (s.elided && s.shownFor == room) {
        return s.shown;
    }
    s.elided = true;
    s.shownFor = room;
    s.shown.clear();
    s.shownText.clear();
    text::FontLibrary* library = fonts();
    const ListRow& row = rows_[index];
    const text::FontSpec spec = fontSpec(row.header ? theme::kFontSmall : theme::kFontLabel);
    if (library == nullptr || spec.font == text::kNoFont) {
        return s.shown;
    }
    // A name is told from its neighbours by its start, so the end goes (PathField cuts a path's head
    // instead, to keep the file's name). The first guess is the first glyph that starts past the
    // room; then the cut walks back a character at a time until what is left fits with the ellipsis.
    const std::string& full = row.text;
    static_cast<void>(text::layoutLine(*library, spec, full, {0.0f, 0.0f}, s.shown, scratch_));
    std::size_t cut = full.size();
    for (const text::ShapedGlyph& g : scratch_) {
        if (g.x > room) {
            cut = std::min(cut, static_cast<std::size_t>(g.cluster));
            break;
        }
    }
    for (;;) {
        std::size_t end = cut;
        while (end > 0 && full[end - 1] == ' ') {
            --end; // no space before the ellipsis
        }
        s.shownText.assign(full, 0, end);
        s.shownText += kEllipsis;
        if (text::layoutLine(*library, spec, s.shownText, {0.0f, 0.0f}, s.shown, scratch_) <= room) {
            return s.shown;
        }
        if (cut == 0) { // not even the ellipsis fits: nothing is drawn rather than something over the detail
            s.shown.clear();
            s.shownText.clear();
            return s.shown;
        }
        --cut;
        while (cut > 0 && continuation(full[cut])) {
            --cut;
        }
    }
}

std::string_view ListView::shownText(std::size_t index) const noexcept {
    if (index >= rows_.size() || !shaped_[index].done) {
        return {};
    }
    const Shaped& s = shaped_[index];
    return s.elided ? std::string_view(s.shownText) : std::string_view(rows_[index].text);
}

void ListView::invalidateShapes() {
    for (Shaped& s : shaped_) {
        s.done = false;
        s.elided = false; // cut in the old font: cut again
        s.shownFor = -1.0f;
    }
    metricsReady_ = false;
}

// ---- element -----------------------------------------------------------------------------------

Size ListView::measure(const BoxConstraints& constraints) { return layout::applySizeStyle(layout(), preferred_, constraints); }

void ListView::paint(Painter& painter) {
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
    boxLook.seed = detail::lookSeed("list", size());
    const bool boxDrawn = detail::paintLookPart(*this, painter, LookPart::List, box, boxLook, lookScratch_, reach);
    if (!boxDrawn) {
        painter.fillRoundedRect({box, radius}, t.color(theme::kColorTrack));
    }
    ensureMetrics();
    const bool bar = scrollable();
    const float rightPad = kPadX + (bar ? kScrollbarWidth + 2.0f : 0.0f);
    const Color selection = t.color(theme::kColorSelection, t.color(theme::kColorAccent).withAlpha(0.35f));
    painter.save();
    painter.clipRect(box.inset(1.0f, 1.0f));
    const auto first = static_cast<std::size_t>(std::max(scroll_ / rowHeight_, 0.0f));
    for (std::size_t i = first; i < rows_.size(); ++i) {
        const Rect r = rowRect(i);
        if (r.y >= box.height) {
            break;
        }
        const ListRow& row = rows_[i];
        const Rect band{r.x + 2.0f, r.y, std::max(r.width - 4.0f - (bar ? kScrollbarWidth + 2.0f : 0.0f), 1.0f), r.height};
        LookState look;
        look.header = row.header;
        look.checked = !row.header && selected_ == i;
        look.hovered = !row.header && hovered_ == i;
        look.focused = focused();
        look.enabled = enabled();
        look.index = static_cast<std::uint32_t>(i);
        if (!detail::paintLookPart(*this, painter, LookPart::Row, band, look, lookScratch_, reach) && !row.header) {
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
        const text::FontMetrics& m = row.header ? smallMetrics_ : metrics_;
        const float baseline = r.y + (r.height - (m.ascent + m.descent)) * 0.5f + m.ascent;
        const float indent = static_cast<float>(row.depth) * kIndent + (row.expandable ? kIndent : 0.0f);
        if (row.expandable) {
            // A triangle, pointing along the way it will go: right to open, down to close. Drawn
            // rather than glyphed, so it needs no font and reads the same at every scale.
            const Rect box2 = disclosureRect(i);
            const Color arrow = t.color(theme::kColorTextMuted).scaledAlpha(0.9f);
            const Point c{box2.center()};
            const float h = box2.height * 0.24f;
            Path& tri = disclosure_;
            tri.clear();
            if (row.expanded) {
                tri.moveTo({c.x - h, c.y - h * 0.6f});
                tri.lineTo({c.x + h, c.y - h * 0.6f});
                tri.lineTo({c.x, c.y + h * 0.9f});
            } else {
                tri.moveTo({c.x - h * 0.6f, c.y - h});
                tri.lineTo({c.x + h * 0.9f, c.y});
                tri.lineTo({c.x - h * 0.6f, c.y + h});
            }
            tri.close();
            painter.fillPath(tri, arrow);
        }
        // The text has the row up to its detail, less a gap, or up to the pad when it has none; a
        // text longer than that is cut at the end rather than drawn over the detail (EARTHQUAKE's
        // matrix panel, 2026-09-20: "Tuning Reference" over "Pitch") or clipped mid-glyph at the edge.
        const float textLeft = r.x + kPadX + indent;
        const float detailLeft = r.right() - rightPad - s.detailAdvance;
        const float room = (s.detail.glyphs.empty() ? r.right() - rightPad : detailLeft - kDetailGap) - textLeft;
        const GlyphRun& shown = fitText(i, room);
        if (!shown.glyphs.empty()) {
            painter.save();
            painter.translate(textLeft, baseline);
            painter.drawGlyphs(shown, t.color(row.header || !enabled() ? theme::kColorTextMuted : theme::kColorText));
            painter.restore();
        }
        if (!s.detail.glyphs.empty()) {
            const float smallBaseline = r.y + (r.height - (smallMetrics_.ascent + smallMetrics_.descent)) * 0.5f + smallMetrics_.ascent;
            painter.save();
            painter.translate(detailLeft, smallBaseline);
            painter.drawGlyphs(s.detail, t.color(theme::kColorTextMuted));
            painter.restore();
        }
    }
    painter.restore();
    const Rect thumb = scrollbarThumb();
    if (!thumb.isEmpty()) {
        const Rect track{thumb.x, 2.0f, thumb.width, std::max(box.height - 4.0f, 1.0f)};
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

void ListView::paintOverlay(Painter& painter) {
    if (!focused()) {
        return;
    }
    StrokeStyle ring;
    ring.width = theme().metric(theme::kMetricFocusRing, 2.0f);
    const float radius = theme().metric(theme::kMetricRadius, 6.0f) + ring.width;
    painter.strokeRoundedRect({localBounds().outset(ring.width * 0.5f + 1.0f, ring.width * 0.5f + 1.0f), radius}, ring,
                              theme().color(theme::kColorFocus));
}

Rect ListView::disclosureRect(std::size_t index) const noexcept {
    if (index >= rows_.size() || !rows_[index].expandable) {
        return {};
    }
    const Rect r = rowRect(index);
    const float x = r.x + kPadX + static_cast<float>(rows_[index].depth) * kIndent;
    return Rect{x, r.y, kIndent, r.height};
}

void ListView::toggle(std::size_t index, bool expanded) {
    if (index >= rows_.size() || !rows_[index].expandable) {
        return;
    }
    if (onToggle_) {
        onToggle_(index, expanded);
    }
}

bool ListView::onPointer(const PointerEvent& event) {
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
        const std::optional<std::size_t> row = rowAt(event.position);
        if (row.has_value() && rows_[*row].expandable && disclosureRect(*row).contains(event.position)) {
            // The disclosure is not the row: clicking it opens the branch and leaves the selection
            // where the person put it.
            toggle(*row, !rows_[*row].expanded);
            return true;
        }
        if (row.has_value() && selectable(*row)) {
            selectFromUser(row);
            if (event.clickCount >= 2) {
                activate();
            }
        }
        return true; // the list keeps the press even on empty space
    }
    case PointerKind::Move: {
        if (draggingThumb_) {
            const float track = std::max(localBounds().height - 4.0f, 1.0f);
            const float range = track - scrollbarThumb().height;
            if (range > 0.0f) {
                setScrollOffset(dragStartScroll_ + (event.position.y - dragStartY_) / range * maxScroll());
            }
            return true;
        }
        const std::optional<std::size_t> row = rowAt(event.position);
        const std::optional<std::size_t> target = row.has_value() && selectable(*row) ? row : std::nullopt;
        if (target != hovered_) {
            hovered_ = target;
            requestPaint();
        }
        return false;
    }
    case PointerKind::Up:
        if (draggingThumb_) {
            draggingThumb_ = false;
            requestPaint();
            return true;
        }
        return false;
    case PointerKind::Leave:
        if (hovered_.has_value()) {
            hovered_.reset();
            requestPaint();
        }
        return false;
    case PointerKind::Wheel:
        if (!scrollable()) {
            return false;
        }
        setScrollOffset(scroll_ - event.wheelY * rowHeight_ * 3.0f);
        return true;
    case PointerKind::Cancel:
        draggingThumb_ = false;
        return true;
    default:
        return false;
    }
}

bool ListView::onKey(const KeyEvent& event) {
    if (event.kind != KeyKind::Down || !enabled()) {
        return false;
    }
    const auto page = static_cast<std::size_t>(std::max(std::floor(bounds().height / rowHeight_) - 1.0f, 1.0f));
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
    case Key::Left:
        // The way a tree is walked from the keyboard everywhere: Left closes an open branch, and
        // on a closed one steps out to its parent.
        if (selected_.has_value()) {
            const ListRow& row = rows_[*selected_];
            if (row.expandable && row.expanded) {
                toggle(*selected_, false);
                return true;
            }
            for (std::size_t i = *selected_; i > 0; --i) {
                if (rows_[i - 1].depth < row.depth) {
                    selectFromUser(i - 1);
                    return true;
                }
            }
        }
        return true;
    case Key::Right:
        if (selected_.has_value()) {
            const ListRow& row = rows_[*selected_];
            if (row.expandable && !row.expanded) {
                toggle(*selected_, true);
            } else if (row.expandable && *selected_ + 1 < rows_.size()) {
                selectFromUser(step(selected_, 1, 1)); // already open: step into it
            }
        }
        return true;
    case Key::Enter:
    case Key::NumpadEnter:
    case Key::Space:
        activate();
        return true;
    default:
        break;
    }
    if (event.modifiers.control || event.modifiers.command || event.modifiers.alt) {
        return false;
    }
    if (event.key >= Key::A && event.key <= Key::Z) {
        typeAhead(static_cast<char>('a' + (static_cast<int>(event.key) - static_cast<int>(Key::A))));
        return true;
    }
    if (event.key >= Key::Digit0 && event.key <= Key::Digit9) {
        typeAhead(static_cast<char>('0' + (static_cast<int>(event.key) - static_cast<int>(Key::Digit0))));
        return true;
    }
    return false;
}

void ListView::onHoverChanged(bool hovered) {
    if (!hovered && hovered_.has_value()) {
        hovered_.reset();
    }
    requestPaint();
}

void ListView::onThemeChanged() {
    invalidateShapes();
    requestPaint();
}

void ListView::onAttached() {
    Element::onAttached();
    invalidateShapes();
}

void ListView::describe(SemanticNode& node) const {
    node.role = SemanticRole::List;
    if (selected_.has_value()) {
        node.value = rows_[*selected_].text;
        node.selectedItem = static_cast<std::uint32_t>(*selected_);
    }
}

std::uint32_t ListView::itemCount() const noexcept { return static_cast<std::uint32_t>(rows_.size()); }

bool ListView::describeItem(std::uint32_t index, SemanticItem& out) const {
    if (index >= rows_.size()) {
        return false;
    }
    const ListRow& row = rows_[index];
    // A section title is a label, not a choice: without this, Enter on a header would quietly clear
    // the selection the person had made.
    out.role = row.header ? SemanticRole::Label : SemanticRole::ListItem;
    out.name = row.text;
    out.value = row.detail;
    out.enabled = enabled();
    out.selected = selected_.has_value() && *selected_ == index;
    out.bounds = rowRect(index);
    if (!row.header && enabled()) {
        out.actions.add(SemanticAction::Select).add(SemanticAction::Invoke).add(SemanticAction::Reveal);
    }
    return true;
}

std::uint32_t ListView::itemAtPoint(Point local) const noexcept {
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        if (rowRect(i).contains(local)) {
            return static_cast<std::uint32_t>(i);
        }
    }
    return kNoSemanticItem;
}

base::Status ListView::perform(const SemanticRequest& request) {
    if (request.item == kNoSemanticItem || request.item >= rows_.size()) {
        return Element::perform(request);
    }
    const std::size_t index = static_cast<std::size_t>(request.item);
    switch (request.action) {
    case SemanticAction::Select:
    case SemanticAction::Invoke:
        if (!selectable(index)) {
            return semanticError(SemanticError::Refused, "that row is a heading, not a choice");
        }
        // The same call a click makes, so the product's own selection and activation handlers run.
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
