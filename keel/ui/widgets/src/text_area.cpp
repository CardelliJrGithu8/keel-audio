#include <keel/ui/widgets/text_area.hpp>

#include <keel/ui/core/layout.hpp>
#include <keel/ui/core/scene.hpp>

#include "widget_paint.hpp"

#include <cctype>
#include <cmath>
#include <iterator>

namespace keel::ui {

namespace {

/// Whether a key-down types a character into a field: a letter, a digit, Space, punctuation or a numpad key,
/// without a chord - or with Control and Alt together, which is AltGr. Its Text event follows and types the
/// character; the key-down is the field's too, so that no shortcut of the product's (Space to audition,
/// letters for a computer-keyboard piano) runs for each character typed (the review of 2026-11-12, widgets
/// F11). Tab, Escape, Enter and the function keys still bubble.
bool typesCharacter(const KeyEvent& event) noexcept {
    const bool chord = event.modifiers.control || event.modifiers.command;
    if (event.kind != KeyKind::Down || (chord && !event.modifiers.alt)) {
        return false;
    }
    const auto key = static_cast<std::uint16_t>(event.key);
    const auto in = [key](Key first, Key last) {
        return key >= static_cast<std::uint16_t>(first) && key <= static_cast<std::uint16_t>(last);
    };
    return in(Key::A, Key::Z) || in(Key::Digit0, Key::Digit9) || event.key == Key::Space || in(Key::Minus, Key::Grave) ||
           in(Key::NumpadAdd, Key::NumpadDecimal);
}

constexpr float kInsetX = 8.0f; ///< the right inset leaves the scrollbar its column
constexpr float kInsetY = 4.0f;
constexpr float kBreakStub = 4.0f; ///< the width a selected line break shows as
constexpr double kBlinkPeriod = 1.0; ///< seconds for one on / off cycle of the caret
constexpr float kNoWrap = -1.0f;

[[nodiscard]] bool continuation(char c) noexcept { return (static_cast<unsigned char>(c) & 0xC0u) == 0x80u; }

/// Letters, digits, '_' and every non-ASCII byte make words; everything else separates them.
[[nodiscard]] bool wordCharacter(char c) noexcept {
    const auto u = static_cast<unsigned char>(c);
    return std::isalnum(u) != 0 || c == '_' || u >= 0x80;
}

/// Line endings become '\n', a tab four spaces; other control characters never enter the text.
[[nodiscard]] std::string multiLine(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        const auto u = static_cast<unsigned char>(c);
        if (c == '\r') {
            out += '\n';
            if (i + 1 < text.size() && text[i + 1] == '\n') {
                ++i;
            }
        } else if (c == '\t') {
            out += "    ";
        } else if (c == '\n' || (u >= 0x20 && u != 0x7f)) {
            out += c;
        }
    }
    return out;
}

} // namespace

TextArea::TextArea(std::string text) : text_(multiLine(text)) {
    setFocusable(true);
    setCursor(Cursor::IBeam);
}

// ---- text --------------------------------------------------------------------------------------

void TextArea::setText(std::string_view text) {
    std::string clean = multiLine(text);
    if (clean != text_) {
        text_ = std::move(clean);
        invalidateShape();
    }
    caret_ = anchor_ = 0;
    upstream_ = false;
    goalX_ = -1.0f;
    scrollX_ = scrollY_ = 0.0f;
    clearHistory();
    requestPaint();
}

void TextArea::setPlaceholder(std::string_view text) {
    placeholder_ = multiLine(text);
    invalidateShape();
    requestPaint();
}

void TextArea::setWordWrap(bool wrap) {
    if (wrap == wordWrap_) {
        return;
    }
    wordWrap_ = wrap;
    laidOut_ = false;
    scrollX_ = 0.0f;
    keepCaretVisible();
    requestPaint();
}

void TextArea::setReadOnly(bool readOnly) {
    readOnly_ = readOnly;
    requestPaint();
}

void TextArea::setPreferredSize(Size size) {
    preferredSize_ = {std::max(size.width, 40.0f), std::max(size.height, 20.0f)};
    requestLayout();
}

std::string_view TextArea::selectedText() const noexcept {
    return std::string_view(text_).substr(selectionStart(), selectionEnd() - selectionStart());
}

// ---- offsets -----------------------------------------------------------------------------------

std::size_t TextArea::snap(std::size_t offset) const noexcept {
    offset = std::min(offset, text_.size());
    while (offset > 0 && offset < text_.size() && continuation(text_[offset])) {
        --offset;
    }
    return offset;
}

std::size_t TextArea::previousBoundary(std::size_t offset) const noexcept {
    if (offset == 0) {
        return 0;
    }
    --offset;
    while (offset > 0 && continuation(text_[offset])) {
        --offset;
    }
    return offset;
}

std::size_t TextArea::nextBoundary(std::size_t offset) const noexcept {
    if (offset >= text_.size()) {
        return text_.size();
    }
    ++offset;
    while (offset < text_.size() && continuation(text_[offset])) {
        ++offset;
    }
    return offset;
}

std::size_t TextArea::previousWord(std::size_t offset) const noexcept {
    offset = std::min(offset, text_.size());
    while (offset > 0 && !wordCharacter(text_[offset - 1])) {
        --offset;
    }
    while (offset > 0 && wordCharacter(text_[offset - 1])) {
        --offset;
    }
    return offset;
}

std::size_t TextArea::nextWord(std::size_t offset) const noexcept {
    offset = std::min(offset, text_.size());
    while (offset < text_.size() && wordCharacter(text_[offset])) {
        ++offset;
    }
    while (offset < text_.size() && !wordCharacter(text_[offset])) {
        ++offset;
    }
    return offset;
}

std::size_t TextArea::paragraphOf(std::size_t offset) const noexcept {
    // The last paragraph starting at or before the offset.
    std::size_t lo = 0;
    std::size_t hi = paragraphs_.size();
    while (lo < hi) {
        const std::size_t mid = (lo + hi) / 2;
        if (paragraphs_[mid].begin <= offset) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo > 0 ? lo - 1 : 0;
}

std::size_t TextArea::lineOf(std::size_t offset, bool upstream) const noexcept {
    std::size_t lo = 0;
    std::size_t hi = lines_.size();
    while (lo < hi) {
        const std::size_t mid = (lo + hi) / 2;
        if (lines_[mid].begin <= offset) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    std::size_t line = lo > 0 ? lo - 1 : 0;
    if (upstream && line > 0 && lines_[line].begin == offset && lines_[line - 1].wrapped) {
        --line; // the offset at a soft wrap belongs to the upper line as well
    }
    return line;
}

float TextArea::lineEndX(std::size_t line) const noexcept {
    const Line& l = lines_[line];
    const Paragraph& p = paragraphs_[l.paragraph];
    return (l.wrapped ? p.glyphs[l.endGlyph].x : p.advance) - l.x0;
}

float TextArea::xInLine(std::size_t line, std::size_t offset) const noexcept {
    const Line& l = lines_[line];
    const Paragraph& p = paragraphs_[l.paragraph];
    for (std::size_t i = l.firstGlyph; i < l.endGlyph; ++i) {
        if (p.begin + p.glyphs[i].cluster >= offset) {
            return p.glyphs[i].x - l.x0;
        }
    }
    return lineEndX(line);
}

std::size_t TextArea::offsetInLine(std::size_t line, float x, bool& upstream) const noexcept {
    const Line& l = lines_[line];
    const Paragraph& p = paragraphs_[l.paragraph];
    for (std::size_t i = l.firstGlyph; i < l.endGlyph; ++i) {
        const text::ShapedGlyph& g = p.glyphs[i];
        if (x < g.x - l.x0 + g.advance * 0.5f) {
            upstream = false;
            return snap(p.begin + g.cluster);
        }
    }
    upstream = l.wrapped; // past the last character of a wrapped line: stay on it
    return l.end;
}

std::size_t TextArea::hit(Point local, bool& upstream) {
    ensureLaidOut();
    const Rect box = textBox();
    const float y = local.y - box.y + scrollY_;
    const auto count = static_cast<long>(lines_.size());
    const long line = std::clamp(static_cast<long>(std::floor(y / lineHeight_)), 0L, std::max(count - 1, 0L));
    return offsetInLine(static_cast<std::size_t>(line), local.x - box.x + scrollX_, upstream);
}

// ---- caret and selection -----------------------------------------------------------------------

void TextArea::placeCaret(std::size_t offset, bool extend, bool upstream) {
    caret_ = snap(offset);
    if (!extend) {
        anchor_ = caret_;
    }
    upstream_ = upstream;
    goalX_ = -1.0f;
    keepCaretVisible();
    restartBlink();
    requestPaint();
}

void TextArea::setCaret(std::size_t offset, bool extend) { placeCaret(offset, extend, false); }

void TextArea::selectAll() {
    anchor_ = 0;
    placeCaret(text_.size(), true, false);
}

void TextArea::selectWord(std::size_t offset) {
    std::size_t begin = snap(offset);
    if (begin >= text_.size() && begin > 0) {
        begin = previousBoundary(begin); // past the end: the last character's word
    }
    std::size_t end = begin;
    if (begin < text_.size() && wordCharacter(text_[begin])) {
        while (begin > 0 && wordCharacter(text_[begin - 1])) {
            --begin;
        }
        while (end < text_.size() && wordCharacter(text_[end])) {
            ++end;
        }
    } else {
        end = nextBoundary(begin);
    }
    anchor_ = begin;
    placeCaret(end, true, false);
}

void TextArea::selectParagraph(std::size_t offset) {
    ensureShaped();
    const Paragraph& p = paragraphs_[paragraphOf(snap(offset))];
    anchor_ = p.begin;
    placeCaret(p.end, true, false);
}

void TextArea::moveLines(long delta, bool extend) {
    ensureLaidOut();
    const std::size_t current = lineOf(caret_, upstream_);
    if (goalX_ < 0.0f) {
        goalX_ = xInLine(current, caret_);
    }
    const float goal = goalX_;
    const long target = static_cast<long>(current) + delta;
    if (target < 0) {
        placeCaret(0, extend, false); // above the first line: its start
        return;
    }
    if (target >= static_cast<long>(lines_.size())) {
        placeCaret(text_.size(), extend, false); // below the last line: its end
        return;
    }
    bool upstream = false;
    const std::size_t offset = offsetInLine(static_cast<std::size_t>(target), goal, upstream);
    placeCaret(offset, extend, upstream);
    goalX_ = goal; // the column survives the move
}

// ---- edits -------------------------------------------------------------------------------------

void TextArea::replaceText(std::size_t begin, std::size_t end, std::string_view with) {
    text::FontLibrary* library = fonts();
    const text::FontSpec spec = fontSpec();
    const bool incremental = shaped_ && library != nullptr && spec.font != text::kNoFont && !paragraphs_.empty();
    if (!incremental) {
        text_.replace(begin, end - begin, with);
        invalidateShape();
        return;
    }
    // The paragraphs the edit touches are split and shaped again; the ones after it move by the
    // edit's growth and keep their glyphs, whose clusters are relative to the paragraph.
    const std::size_t first = paragraphOf(begin);
    const std::size_t last = paragraphOf(end);
    const std::size_t regionBegin = paragraphs_[first].begin;
    const std::size_t regionEnd = paragraphs_[last].end + with.size() - (end - begin);
    text_.replace(begin, end - begin, with);
    std::vector<Paragraph> fresh;
    splitParagraphs(regionBegin, regionEnd, fresh);
    for (Paragraph& p : fresh) {
        shapeParagraph(p, *library, spec);
    }
    for (std::size_t k = last + 1; k < paragraphs_.size(); ++k) {
        paragraphs_[k].begin += with.size() - (end - begin);
        paragraphs_[k].end += with.size() - (end - begin);
    }
    const auto at = paragraphs_.begin() + static_cast<std::ptrdiff_t>(first);
    paragraphs_.erase(at, at + static_cast<std::ptrdiff_t>(last - first + 1));
    paragraphs_.insert(paragraphs_.begin() + static_cast<std::ptrdiff_t>(first), std::make_move_iterator(fresh.begin()),
                       std::make_move_iterator(fresh.end()));
    laidOut_ = false;
}

void TextArea::applyEdit(std::size_t begin, std::size_t end, std::string_view with, bool typed) {
    Edit edit;
    edit.begin = begin;
    edit.removed = text_.substr(begin, end - begin);
    edit.inserted = std::string(with);
    edit.caretBefore = caret_;
    edit.anchorBefore = anchor_;
    edit.typed = typed;
    replaceText(begin, end, with);
    caret_ = anchor_ = begin + with.size();
    edit.caretAfter = caret_;
    upstream_ = false;
    redo_.clear();

    // Typed characters and single deletions join the previous edit of their kind while the caret
    // has not moved in between, so an undo takes back a word, not a letter.
    bool joined = false;
    if (typed && !undo_.empty()) {
        Edit& last = undo_.back();
        if (last.typed && last.caretAfter == edit.caretBefore && edit.caretBefore == edit.anchorBefore) {
            if (edit.removed.empty() && !edit.inserted.empty() && last.removed.empty() &&
                edit.begin == last.begin + last.inserted.size()) {
                last.inserted += edit.inserted;
                joined = true;
            } else if (edit.inserted.empty() && !edit.removed.empty() && last.inserted.empty()) {
                if (edit.begin + edit.removed.size() == last.begin) {
                    last.begin = edit.begin;
                    last.removed.insert(0, edit.removed);
                    joined = true;
                } else if (edit.begin == last.begin) {
                    last.removed += edit.removed;
                    joined = true;
                }
            }
            if (joined) {
                last.caretAfter = caret_;
            }
        }
    }
    if (!joined) {
        undo_.push_back(std::move(edit));
        if (undo_.size() > kHistoryLimit) {
            undo_.erase(undo_.begin());
        }
    }
    changed();
}

void TextArea::changed() {
    goalX_ = -1.0f;
    keepCaretVisible();
    restartBlink();
    requestPaint();
    if (onChange_) {
        onChange_(text_);
    }
}

void TextArea::insert(std::string_view clean, bool typed) {
    if (!editable()) {
        return;
    }
    const std::size_t begin = selectionStart();
    const std::size_t end = selectionEnd();
    if (clean.empty() && begin == end) {
        return;
    }
    applyEdit(begin, end, clean, typed && begin == end);
}

void TextArea::insertText(std::string_view text) { insert(multiLine(text), false); }

void TextArea::insertNewline() { insert("\n", false); }

void TextArea::deleteBackward(bool word) {
    if (!editable()) {
        return;
    }
    if (hasSelection()) {
        applyEdit(selectionStart(), selectionEnd(), {}, false);
        return;
    }
    if (caret_ == 0) {
        return;
    }
    const std::size_t begin = word ? previousWord(caret_) : previousBoundary(caret_);
    applyEdit(begin, caret_, {}, !word);
}

void TextArea::deleteForward(bool word) {
    if (!editable()) {
        return;
    }
    if (hasSelection()) {
        applyEdit(selectionStart(), selectionEnd(), {}, false);
        return;
    }
    if (caret_ >= text_.size()) {
        return;
    }
    const std::size_t end = word ? nextWord(caret_) : nextBoundary(caret_);
    applyEdit(caret_, end, {}, !word);
}

void TextArea::copy() {
    if (hasSelection() && scene() != nullptr) {
        scene()->setClipboardText(selectedText());
    }
}

void TextArea::cut() {
    copy();
    if (hasSelection() && editable()) {
        applyEdit(selectionStart(), selectionEnd(), {}, false);
    }
}

void TextArea::paste() {
    if (scene() != nullptr) {
        insertText(scene()->clipboardText());
    }
}

// ---- history -----------------------------------------------------------------------------------

bool TextArea::undo() {
    if (undo_.empty() || !editable()) {
        return false;
    }
    Edit edit = std::move(undo_.back());
    undo_.pop_back();
    replaceText(edit.begin, edit.begin + edit.inserted.size(), edit.removed);
    caret_ = edit.caretBefore;
    anchor_ = edit.anchorBefore;
    upstream_ = false;
    redo_.push_back(std::move(edit));
    changed();
    return true;
}

bool TextArea::redo() {
    if (redo_.empty() || !editable()) {
        return false;
    }
    Edit edit = std::move(redo_.back());
    redo_.pop_back();
    replaceText(edit.begin, edit.begin + edit.removed.size(), edit.inserted);
    caret_ = anchor_ = edit.caretAfter;
    upstream_ = false;
    undo_.push_back(std::move(edit));
    changed();
    return true;
}

void TextArea::clearHistory() noexcept {
    undo_.clear();
    redo_.clear();
}

// ---- shaping and wrapping ----------------------------------------------------------------------

text::FontSpec TextArea::fontSpec() const {
    const ThemeFont& role = theme().font(theme::kFontLabel);
    if (scene() != nullptr) return scene()->resolveFont(role);
    text::FontSpec spec;
    spec.sizePx = role.sizePx;
    spec.weight = role.weight;
    if (text::FontLibrary* library = fonts()) {
        auto id = library->defaultFont();
        spec.font = id.ok() ? id.value() : text::kNoFont;
    }
    return spec;
}

void TextArea::splitParagraphs(std::size_t begin, std::size_t end, std::vector<Paragraph>& out) const {
    // The paragraphs of text_[begin, end): the text between line breaks, the last one ending at
    // `end`, which is a line break of its own or the end of the text.
    for (;;) {
        const std::size_t nl = text_.find('\n', begin);
        Paragraph p;
        p.begin = begin;
        p.end = nl == std::string::npos || nl >= end ? end : nl;
        out.push_back(std::move(p));
        if (p.end >= end) {
            break;
        }
        begin = p.end + 1;
    }
}

void TextArea::shapeParagraph(Paragraph& paragraph, text::FontLibrary& library, const text::FontSpec& spec) {
    const std::string_view utf8 = std::string_view(text_).substr(paragraph.begin, paragraph.end - paragraph.begin);
    paragraph.advance = text::layoutLine(library, spec, utf8, {0.0f, 0.0f}, scratchRun_, paragraph.glyphs);
}

void TextArea::ensureShaped() {
    if (shaped_) {
        return;
    }
    paragraphs_.clear();
    splitParagraphs(0, text_.size(), paragraphs_);
    text::FontLibrary* library = fonts();
    const text::FontSpec spec = fontSpec();
    if (library == nullptr || spec.font == text::kNoFont) {
        placeholderRun_.clear();
        metrics_ = {};
        lineHeight_ = 16.0f; // nominal until a library exists (attachment shapes again)
        laidOut_ = false;
        return;
    }
    for (Paragraph& p : paragraphs_) {
        shapeParagraph(p, *library, spec);
    }
    static_cast<void>(text::layoutLine(*library, spec, placeholder_, {0.0f, 0.0f}, placeholderRun_, scratch_));
    metrics_ = library->metrics(spec);
    lineHeight_ = std::max(std::round(metrics_.lineHeight()), 1.0f);
    shaped_ = true;
    laidOut_ = false;
}

void TextArea::wrapLines(float width) {
    lines_.clear();
    contentWidth_ = 0.0f;
    const bool wrap = width > 0.0f;
    for (std::size_t pi = 0; pi < paragraphs_.size(); ++pi) {
        const Paragraph& p = paragraphs_[pi];
        const std::vector<text::ShapedGlyph>& gl = p.glyphs;
        std::size_t lineStart = 0;
        std::size_t lastBreak = std::string::npos; // the glyph a break before is allowed at
        float x0 = 0.0f;
        auto push = [&](std::size_t endGlyph, bool wrapped) {
            Line line;
            line.paragraph = pi;
            line.firstGlyph = lineStart;
            line.endGlyph = endGlyph;
            line.begin = lineStart < gl.size() ? p.begin + gl[lineStart].cluster : p.begin;
            line.end = wrapped ? p.begin + gl[endGlyph].cluster : p.end;
            line.x0 = x0;
            line.width = (wrapped ? gl[endGlyph].x : p.advance) - x0;
            line.wrapped = wrapped;
            contentWidth_ = std::max(contentWidth_, line.width);
            lines_.push_back(line);
        };
        for (std::size_t i = 0; i < gl.size(); ++i) {
            const text::ShapedGlyph& g = gl[i];
            const std::size_t offset = p.begin + g.cluster;
            if (i > lineStart && offset > 0 && text_[offset - 1] == ' ') {
                lastBreak = i;
            }
            const bool space = text_[offset] == ' '; // a space that overflows hangs off the end
            if (wrap && i > lineStart && !space && g.x + g.advance - x0 > width) {
                const std::size_t at = lastBreak != std::string::npos && lastBreak > lineStart ? lastBreak : i;
                push(at, true);
                lineStart = at;
                x0 = gl[at].x;
                lastBreak = std::string::npos;
                i = at; // the loop's increment moves past the first glyph of the new line
            }
        }
        push(gl.size(), false);
    }
    // One glyph run per line, its origins relative to the line's own origin; the runs keep their
    // storage across wraps.
    const text::FontSpec spec = fontSpec();
    const float pad = spec.sizePx / 3.0f;
    runs_.resize(lines_.size());
    for (std::size_t i = 0; i < lines_.size(); ++i) {
        const Line& line = lines_[i];
        const Paragraph& p = paragraphs_[line.paragraph];
        GlyphRun& run = runs_[i];
        run.font = spec.font;
        run.sizePx = spec.sizePx;
        run.weight = spec.weight;
        run.glyphs.clear();
        for (std::size_t g = line.firstGlyph; g < line.endGlyph; ++g) {
            run.glyphs.push_back(PositionedGlyph{p.glyphs[g].glyph, Point{p.glyphs[g].x - line.x0, p.glyphs[g].y}});
        }
        run.bounds = Rect::fromLTRB(-pad, -metrics_.ascent - pad, line.width + pad, metrics_.descent + pad);
    }
}

void TextArea::ensureLaidOut() {
    ensureShaped();
    const Rect box = textBox();
    const float target = wordWrap_ && box.width > 0.0f ? box.width : kNoWrap;
    if (laidOut_ && wrapWidth_ == target) {
        return;
    }
    wrapLines(target);
    wrapWidth_ = target;
    laidOut_ = true;
    scrollY_ = std::clamp(scrollY_, 0.0f, maxScroll());
}

Rect TextArea::textBox() const noexcept { return localBounds().inset(kInsetX, kInsetY); }

void TextArea::keepCaretVisible() {
    ensureLaidOut();
    const Rect box = textBox();
    if (box.isEmpty()) {
        return;
    }
    const std::size_t line = lineOf(caret_, upstream_);
    const float top = static_cast<float>(line) * lineHeight_;
    scrollY_ = std::clamp(scrollY_, 0.0f, maxScroll());
    if (top + lineHeight_ - scrollY_ > box.height) {
        scrollY_ = top + lineHeight_ - box.height;
    }
    if (top - scrollY_ < 0.0f) {
        scrollY_ = top;
    }
    if (wordWrap_) {
        scrollX_ = 0.0f;
        return;
    }
    const float x = xInLine(line, caret_);
    scrollX_ = std::clamp(scrollX_, 0.0f, std::max(contentWidth_ - box.width, 0.0f));
    if (x - scrollX_ > box.width) {
        scrollX_ = x - box.width;
    }
    if (x - scrollX_ < 0.0f) {
        scrollX_ = x;
    }
}

void TextArea::restartBlink() {
    blinkStart_ = scene() != nullptr ? scene()->time() : 0.0;
    caretVisible_ = true;
}

// ---- lines -------------------------------------------------------------------------------------

std::size_t TextArea::lineCount() {
    ensureLaidOut();
    return lines_.size();
}

TextArea::LineRange TextArea::line(std::size_t index) {
    ensureLaidOut();
    const Line& l = lines_[std::min(index, lines_.size() - 1)];
    return LineRange{l.begin, l.end, l.wrapped};
}

std::size_t TextArea::caretLine() {
    ensureLaidOut();
    return lineOf(caret_, upstream_);
}

float TextArea::lineHeight() {
    ensureShaped();
    return lineHeight_;
}

Point TextArea::caretPosition() {
    ensureLaidOut();
    const Rect box = textBox();
    const std::size_t line = lineOf(caret_, upstream_);
    return {box.x - scrollX_ + xInLine(line, caret_), box.y - scrollY_ + static_cast<float>(line) * lineHeight_};
}

std::size_t TextArea::offsetAt(Point local) {
    bool upstream = false;
    return hit(local, upstream);
}

// ---- scrolling ---------------------------------------------------------------------------------

float TextArea::maxScroll() {
    ensureLaidOut();
    return std::max(contentHeight() - viewportHeight(), 0.0f);
}

void TextArea::setScrollOffset(float offset) {
    const float clamped = std::clamp(offset, 0.0f, maxScroll());
    if (clamped == scrollY_) {
        return;
    }
    scrollY_ = clamped;
    requestPaint();
}

Rect TextArea::scrollbarThumb() {
    if (!scrollable()) {
        return {};
    }
    const Rect box = localBounds();
    const float track = std::max(box.height - 4.0f, 1.0f);
    const float thumb = std::clamp(track * viewportHeight() / std::max(contentHeight(), 1.0f), std::min(20.0f, track), track);
    const float range = maxScroll();
    const float y = 2.0f + (range > 0.0f ? scrollY_ / range : 0.0f) * (track - thumb);
    return {box.width - kScrollbarWidth - 2.0f, y, kScrollbarWidth, thumb};
}

bool TextArea::scrollbarPointer(const PointerEvent& event) {
    switch (event.kind) {
    case PointerKind::Down: {
        if (!scrollable()) {
            return false;
        }
        const Rect thumb = scrollbarThumb();
        if (thumb.outset(3.0f, 0.0f).contains(event.position)) {
            draggingThumb_ = true;
            dragStartY_ = event.position.y;
            dragStartScroll_ = scrollY_;
            requestPaint();
            return true;
        }
        if (event.position.x >= bounds().width - kScrollbarWidth - 4.0f) {
            // The track pages towards the press.
            setScrollOffset(scrollY_ + (event.position.y < thumb.y ? -1.0f : 1.0f) * viewportHeight());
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
    default:
        return false;
    }
}

// ---- element -----------------------------------------------------------------------------------

Size TextArea::measure(const BoxConstraints& constraints) {
    return layout::applySizeStyle(layout(), preferredSize_, constraints);
}

void TextArea::paint(Painter& painter) {
    const Theme& t = theme();
    LookState look;
    look.hovered = hovered();
    look.focused = focused();
    look.enabled = enabled();
    look.seed = detail::lookSeed(placeholder_, size()); // stable while the text is typed
    float reach = 0.0f; // the field's look and the bar's: the ink outset, set once below
    if (!detail::paintLookPart(*this, painter, LookPart::Field, localBounds(), look, lookScratch_, reach)) {
        const float radius = t.metric(theme::kMetricRadius, 6.0f);
        Color fill = t.color(theme::kColorTrack);
        if (!enabled()) {
            fill = fill.scaledAlpha(0.5f);
        }
        painter.fillRoundedRect({localBounds(), radius}, fill);
        StrokeStyle stroke;
        stroke.width = t.metric(theme::kMetricBorder, 1.0f);
        painter.strokeRoundedRect({localBounds().inset(stroke.width * 0.5f, stroke.width * 0.5f), radius}, stroke,
                                  t.color(focused() ? theme::kColorFocus : theme::kColorBorder));
    }

    ensureLaidOut();
    const Rect box = textBox();
    if (box.isEmpty()) {
        setInkOutset(reach);
        return;
    }
    painter.save();
    painter.clipRect(box);
    const float originX = box.x - scrollX_;
    const float top0 = box.y - scrollY_;
    const Color textColor = t.color(enabled() ? theme::kColorText : theme::kColorTextMuted);
    if (text_.empty()) {
        if (!placeholderRun_.glyphs.empty()) {
            painter.save();
            painter.translate(originX, top0 + metrics_.ascent);
            painter.drawGlyphs(placeholderRun_, t.color(theme::kColorTextMuted));
            painter.restore();
        }
    } else {
        const auto first = static_cast<std::size_t>(std::max(std::floor(scrollY_ / lineHeight_), 0.0f));
        const auto last = std::min(static_cast<std::size_t>(std::ceil((scrollY_ + box.height) / lineHeight_)), lines_.size());
        const Color selection = t.color(theme::kColorSelection, t.color(theme::kColorAccent).withAlpha(0.35f));
        const std::size_t selBegin = selectionStart();
        const std::size_t selEnd = selectionEnd();
        for (std::size_t i = first; i < last; ++i) {
            const Line& line = lines_[i];
            const float top = top0 + static_cast<float>(i) * lineHeight_;
            // A hard break is selectable as a stub past the line; a soft wrap has no stub.
            const std::size_t breakEnd = line.wrapped ? line.end : line.end + 1;
            if (selBegin != selEnd && selBegin < breakEnd && selEnd > line.begin) {
                const float x0 = selBegin > line.begin ? xInLine(i, selBegin) : 0.0f;
                float x1 = 0.0f;
                if (selEnd <= line.end) {
                    x1 = xInLine(i, selEnd);
                } else {
                    x1 = lineEndX(i) + (line.wrapped ? 0.0f : kBreakStub);
                }
                painter.fillRect({originX + x0, top, std::max(x1 - x0, 1.0f), lineHeight_}, selection);
            }
            if (!runs_[i].glyphs.empty()) {
                painter.save();
                painter.translate(originX, top + metrics_.ascent);
                painter.drawGlyphs(runs_[i], textColor);
                painter.restore();
            }
        }
    }
    if (focused() && caretVisible_ && enabled()) {
        const std::size_t line = lineOf(caret_, upstream_);
        const float x = originX + xInLine(line, caret_);
        const float top = top0 + static_cast<float>(line) * lineHeight_;
        painter.fillRect({x - 0.75f, top + 1.0f, 1.5f, lineHeight_ - 2.0f}, t.color(theme::kColorText));
    }
    painter.restore();

    const Rect thumb = scrollbarThumb();
    if (!thumb.isEmpty()) {
        const Rect track{thumb.x, 2.0f, thumb.width, std::max(bounds().height - 4.0f, 1.0f)};
        LookState bar;
        bar.vertical = true;
        bar.origin = (thumb.y - track.y) / track.height;
        bar.value = (thumb.bottom() - track.y) / track.height;
        bar.pressed = draggingThumb_;
        bar.enabled = enabled();
        bar.seed = look.seed;
        if (!detail::paintLookPart(*this, painter, LookPart::Scrollbar, track, bar, lookScratch_, reach)) {
            painter.fillRoundedRect({thumb, kScrollbarWidth * 0.5f},
                                    t.color(theme::kColorTextMuted).scaledAlpha(draggingThumb_ ? 0.9f : 0.5f));
        }
    }
    setInkOutset(reach);
}

bool TextArea::onPointer(const PointerEvent& event) {
    if (!enabled()) {
        return false;
    }
    if (event.kind != PointerKind::Wheel && event.kind != PointerKind::Cancel && scrollbarPointer(event)) {
        return true;
    }
    switch (event.kind) {
    case PointerKind::Down: {
        if (event.button != PointerButton::Primary) {
            return false;
        }
        bool upstream = false;
        const std::size_t offset = hit(event.position, upstream);
        if (event.clickCount >= 3) {
            selectParagraph(offset);
        } else if (event.clickCount == 2) {
            selectWord(offset);
        } else {
            placeCaret(offset, event.modifiers.shift, upstream);
        }
        dragging_ = event.clickCount < 2;
        return true;
    }
    case PointerKind::Move: {
        if (!dragging_) {
            return false;
        }
        bool upstream = false;
        const std::size_t offset = hit(event.position, upstream);
        placeCaret(offset, true, upstream);
        return true;
    }
    case PointerKind::Up:
        if (event.button == PointerButton::Primary && dragging_) {
            dragging_ = false;
            return true;
        }
        return false;
    case PointerKind::Wheel:
        if (!scrollable()) {
            return false; // an enclosing scroll view may take it
        }
        setScrollOffset(scrollY_ - event.wheelY * static_cast<float>(kWheelLines) * lineHeight_);
        return true;
    case PointerKind::Cancel:
        dragging_ = false;
        draggingThumb_ = false;
        return true;
    default:
        return false;
    }
}

bool TextArea::onKey(const KeyEvent& event) {
    if (!enabled()) {
        return false;
    }
    if (editable() && typesCharacter(event)) {
        return true; // its Text event types it
    }
    if (event.kind == KeyKind::Text) {
        // Control with Alt is how Windows reports AltGr, the key that types @ { } [ ] | ~, the backslash
        // and the euro sign on most European layouts and every accented letter on the Polish one: text,
        // not a chord. Either alone is a chord and its text is not typed. Until 2026-11-11 all three were
        // refused, so those characters could not be typed into a Keel field at all (found by reading).
        const bool chord = event.modifiers.control || event.modifiers.command;
        if (chord != event.modifiers.alt) {
            return false;
        }
        if (!editable()) {
            return false;
        }
        insert(multiLine(event.text), true);
        return true;
    }
    if (event.kind != KeyKind::Down) {
        return false;
    }
    // Not with Alt: that is AltGr (above), and AltGr+A, C, X and V type letters on the Polish layout.
    const bool shortcut = (event.modifiers.control || event.modifiers.command) && !event.modifiers.alt;
    const bool shift = event.modifiers.shift;
    switch (event.key) {
    case Key::Left: {
        std::size_t target = 0;
        if (shortcut) {
            target = previousWord(caret_);
        } else if (hasSelection() && !shift) {
            target = selectionStart();
        } else {
            target = previousBoundary(caret_);
        }
        placeCaret(target, shift, false);
        return true;
    }
    case Key::Right: {
        std::size_t target = 0;
        if (shortcut) {
            target = nextWord(caret_);
        } else if (hasSelection() && !shift) {
            target = selectionEnd();
        } else {
            target = nextBoundary(caret_);
        }
        placeCaret(target, shift, false);
        return true;
    }
    case Key::Up:
        moveLines(-1, shift);
        return true;
    case Key::Down:
        moveLines(1, shift);
        return true;
    case Key::PageUp:
    case Key::PageDown: {
        ensureLaidOut();
        const long page = std::max(static_cast<long>(viewportHeight() / lineHeight_), 1L);
        moveLines(event.key == Key::PageUp ? -page : page, shift);
        return true;
    }
    case Key::Home: {
        if (shortcut) {
            placeCaret(0, shift, false);
            return true;
        }
        ensureLaidOut();
        placeCaret(lines_[lineOf(caret_, upstream_)].begin, shift, false);
        return true;
    }
    case Key::End: {
        if (shortcut) {
            placeCaret(text_.size(), shift, false);
            return true;
        }
        ensureLaidOut();
        const Line& line = lines_[lineOf(caret_, upstream_)];
        placeCaret(line.end, shift, line.wrapped);
        return true;
    }
    case Key::Backspace:
        if (!editable()) {
            return false;
        }
        deleteBackward(shortcut);
        return true;
    case Key::Delete:
        if (!editable()) {
            return false;
        }
        deleteForward(shortcut);
        return true;
    case Key::Enter:
    case Key::NumpadEnter:
        if (shortcut) {
            if (!onSubmit_) {
                return false;
            }
            onSubmit_(text_);
            return true;
        }
        if (!editable()) {
            return false;
        }
        insertNewline();
        return true;
    case Key::A:
        if (!shortcut) {
            return false;
        }
        selectAll();
        return true;
    case Key::C:
        if (!shortcut) {
            return false;
        }
        copy();
        return true;
    case Key::X:
        if (!shortcut || !editable()) {
            return false;
        }
        cut();
        return true;
    case Key::V:
        if (!shortcut || !editable()) {
            return false;
        }
        paste();
        return true;
    case Key::Z:
        if (!shortcut || !editable()) {
            return false;
        }
        static_cast<void>(shift ? redo() : undo());
        return true;
    case Key::Y:
        if (!shortcut || !editable()) {
            return false;
        }
        static_cast<void>(redo());
        return true;
    default:
        return false;
    }
}

void TextArea::onFocusChanged(bool focused) {
    if (focused) {
        restartBlink();
        setAnimating(true);
    } else {
        setAnimating(false);
        dragging_ = false;
        caretVisible_ = true;
    }
    requestPaint();
}

void TextArea::onThemeChanged() {
    invalidateShape();
    requestLayout();
}

void TextArea::onAttached() {
    Element::onAttached();
    invalidateShape();
}

void TextArea::tick(double now, double dt) {
    static_cast<void>(dt);
    const bool on = std::fmod(std::max(now - blinkStart_, 0.0), kBlinkPeriod) < kBlinkPeriod * 0.5;
    if (on != caretVisible_) {
        caretVisible_ = on;
        requestPaint();
    }
}

void TextArea::describe(SemanticNode& node) const {
    node.role = SemanticRole::TextField;
    node.name = placeholder_;
    node.value = text_;
}

} // namespace keel::ui
