#include <keel/ui/widgets/text_field.hpp>

#include <keel/ui/core/layout.hpp>
#include <keel/ui/core/scene.hpp>

#include "widget_paint.hpp"

#include <cctype>
#include <cmath>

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

constexpr float kInsetX = 8.0f;
constexpr float kInsetY = 3.0f;
constexpr double kBlinkPeriod = 1.0; ///< seconds for one on / off cycle of the caret

[[nodiscard]] bool continuation(char c) noexcept { return (static_cast<unsigned char>(c) & 0xC0u) == 0x80u; }

/// Letters, digits, '_' and every non-ASCII byte make words; everything else separates them.
[[nodiscard]] bool wordCharacter(char c) noexcept {
    const auto u = static_cast<unsigned char>(c);
    return std::isalnum(u) != 0 || c == '_' || u >= 0x80;
}

[[nodiscard]] std::size_t codePoints(std::string_view text) noexcept {
    std::size_t n = 0;
    for (const char c : text) {
        n += continuation(c) ? 0 : 1;
    }
    return n;
}

/// The longest prefix of `text` holding at most `limit` code points.
[[nodiscard]] std::string_view firstCodePoints(std::string_view text, std::size_t limit) noexcept {
    std::size_t n = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (!continuation(text[i])) {
            if (n == limit) {
                return text.substr(0, i);
            }
            ++n;
        }
    }
    return text;
}

/// Control characters, line breaks included, never enter a single-line field.
[[nodiscard]] std::string singleLine(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if (u >= 0x20 && u != 0x7f) {
            out += c;
        }
    }
    return out;
}

} // namespace

TextField::TextField(std::string text) : text_(singleLine(text)), caret_(text_.size()), anchor_(text_.size()) {
    setFocusable(true);
    setCursor(Cursor::IBeam);
    applyTheme();
}

void TextField::applyTheme() { layoutStyle().minHeight = theme().metric(theme::kMetricControlHeight, 24.0f); }

// ---- text --------------------------------------------------------------------------------------

void TextField::setText(std::string_view text) {
    const std::string clean = singleLine(text);
    if (clean != text_) {
        text_ = clean;
        invalidateShape();
    }
    caret_ = anchor_ = text_.size();
    scrollX_ = 0.0f;
    keepCaretVisible();
    requestPaint();
}

void TextField::setPlaceholder(std::string_view text) {
    placeholder_ = singleLine(text);
    invalidateShape();
    requestPaint();
}

void TextField::setPreferredWidth(float dips) {
    preferredWidth_ = std::max(dips, 20.0f);
    requestLayout();
}

std::string_view TextField::selectedText() const noexcept {
    return std::string_view(text_).substr(selectionStart(), selectionEnd() - selectionStart());
}

// ---- offsets -----------------------------------------------------------------------------------

std::size_t TextField::snap(std::size_t offset) const noexcept {
    offset = std::min(offset, text_.size());
    while (offset > 0 && offset < text_.size() && continuation(text_[offset])) {
        --offset;
    }
    return offset;
}

std::size_t TextField::previousBoundary(std::size_t offset) const noexcept {
    if (offset == 0) {
        return 0;
    }
    --offset;
    while (offset > 0 && continuation(text_[offset])) {
        --offset;
    }
    return offset;
}

std::size_t TextField::nextBoundary(std::size_t offset) const noexcept {
    if (offset >= text_.size()) {
        return text_.size();
    }
    ++offset;
    while (offset < text_.size() && continuation(text_[offset])) {
        ++offset;
    }
    return offset;
}

std::size_t TextField::previousWord(std::size_t offset) const noexcept {
    offset = std::min(offset, text_.size());
    while (offset > 0 && !wordCharacter(text_[offset - 1])) {
        --offset;
    }
    while (offset > 0 && wordCharacter(text_[offset - 1])) {
        --offset;
    }
    return offset;
}

std::size_t TextField::nextWord(std::size_t offset) const noexcept {
    offset = std::min(offset, text_.size());
    while (offset < text_.size() && wordCharacter(text_[offset])) {
        ++offset;
    }
    while (offset < text_.size() && !wordCharacter(text_[offset])) {
        ++offset;
    }
    return offset;
}

// ---- caret and selection -----------------------------------------------------------------------

void TextField::setCaret(std::size_t offset, bool extend) {
    caret_ = snap(offset);
    if (!extend) {
        anchor_ = caret_;
    }
    keepCaretVisible();
    restartBlink();
    requestPaint();
}

void TextField::selectAll() {
    anchor_ = 0;
    caret_ = text_.size();
    keepCaretVisible();
    restartBlink();
    requestPaint();
}

void TextField::selectWord(std::size_t offset) {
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
    caret_ = end;
    keepCaretVisible();
    restartBlink();
    requestPaint();
}

// ---- edits -------------------------------------------------------------------------------------

void TextField::replace(std::size_t begin, std::size_t end, std::string_view with) {
    text_.replace(begin, end - begin, with);
    invalidateShape();
}

void TextField::changed() {
    keepCaretVisible();
    restartBlink();
    requestPaint();
    if (onChange_) {
        onChange_(text_);
    }
}

void TextField::insertText(std::string_view text) {
    if (!enabled()) {
        return;
    }
    std::string piece = singleLine(text);
    const std::size_t begin = selectionStart();
    const std::size_t end = selectionEnd();
    if (maxLength_ > 0) {
        const std::size_t kept = codePoints(text_) - codePoints(std::string_view(text_).substr(begin, end - begin));
        const std::size_t room = kept < maxLength_ ? maxLength_ - kept : 0;
        piece = std::string(firstCodePoints(piece, room));
    }
    if (piece.empty() && begin == end) {
        return;
    }
    replace(begin, end, piece);
    caret_ = anchor_ = begin + piece.size();
    changed();
}

void TextField::deleteBackward(bool word) {
    if (!enabled()) {
        return;
    }
    if (hasSelection()) {
        const std::size_t begin = selectionStart();
        replace(begin, selectionEnd(), {});
        caret_ = anchor_ = begin;
        changed();
        return;
    }
    if (caret_ == 0) {
        return;
    }
    const std::size_t begin = word ? previousWord(caret_) : previousBoundary(caret_);
    replace(begin, caret_, {});
    caret_ = anchor_ = begin;
    changed();
}

void TextField::deleteForward(bool word) {
    if (!enabled()) {
        return;
    }
    if (hasSelection()) {
        deleteBackward(false);
        return;
    }
    if (caret_ >= text_.size()) {
        return;
    }
    const std::size_t end = word ? nextWord(caret_) : nextBoundary(caret_);
    replace(caret_, end, {});
    anchor_ = caret_;
    changed();
}

void TextField::copy() {
    if (hasSelection() && scene() != nullptr) {
        scene()->setClipboardText(selectedText());
    }
}

void TextField::cut() {
    copy();
    if (hasSelection()) {
        deleteBackward(false);
    }
}

void TextField::paste() {
    if (scene() != nullptr) {
        insertText(scene()->clipboardText());
    }
}

// ---- shaping -----------------------------------------------------------------------------------

text::FontSpec TextField::fontSpec() const {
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

void TextField::ensureShaped() {
    if (shaped_) {
        return;
    }
    text::FontLibrary* library = fonts();
    const text::FontSpec spec = fontSpec();
    if (library == nullptr || spec.font == text::kNoFont) {
        run_.clear();
        placeholderRun_.clear();
        glyphs_.clear();
        advance_ = 0.0f;
        metrics_ = {};
        return; // no library yet: try again when attached
    }
    advance_ = text::layoutLine(*library, spec, text_, {0.0f, 0.0f}, run_, glyphs_);
    static_cast<void>(text::layoutLine(*library, spec, placeholder_, {0.0f, 0.0f}, placeholderRun_, placeholderScratch_));
    metrics_ = library->metrics(spec);
    shaped_ = true;
}

float TextField::offsetToX(std::size_t offset) {
    ensureShaped();
    for (const text::ShapedGlyph& g : glyphs_) {
        if (g.cluster >= offset) {
            return g.x;
        }
    }
    return advance_;
}

std::size_t TextField::xToOffset(float x) {
    ensureShaped();
    for (const text::ShapedGlyph& g : glyphs_) {
        if (x < g.x + g.advance * 0.5f) {
            return snap(g.cluster);
        }
    }
    return text_.size();
}

Rect TextField::textBox() const noexcept { return localBounds().inset(kInsetX, kInsetY); }

float TextField::textOriginX() const noexcept { return textBox().x - scrollX_; }

void TextField::keepCaretVisible() {
    ensureShaped();
    const Rect box = textBox();
    if (box.width <= 0.0f) {
        return;
    }
    const float x = offsetToX(caret_);
    scrollX_ = std::clamp(scrollX_, 0.0f, std::max(advance_ - box.width, 0.0f));
    if (x - scrollX_ > box.width) {
        scrollX_ = x - box.width;
    }
    if (x - scrollX_ < 0.0f) {
        scrollX_ = x;
    }
}

void TextField::restartBlink() {
    blinkStart_ = scene() != nullptr ? scene()->time() : 0.0;
    caretVisible_ = true;
}

// ---- element -----------------------------------------------------------------------------------

Size TextField::measure(const BoxConstraints& constraints) {
    ensureShaped();
    const float height =
        std::max(metrics_.ascent + metrics_.descent + 2.0f * kInsetY + 2.0f, theme().metric(theme::kMetricControlHeight, 24.0f));
    return layout::applySizeStyle(layout(), {preferredWidth_, height}, constraints);
}

void TextField::paint(Painter& painter) {
    const Theme& t = theme();
    LookState look;
    look.hovered = hovered();
    look.focused = focused();
    look.enabled = enabled();
    look.seed = detail::lookSeed(placeholder_, size()); // stable while the text is typed
    if (!detail::paintLook(*this, painter, LookPart::Field, localBounds(), look, lookScratch_)) {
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

    ensureShaped();
    const Rect box = textBox();
    if (box.isEmpty()) {
        return;
    }
    painter.save();
    painter.clipRect(box);
    const float textHeight = metrics_.ascent + metrics_.descent;
    const float baseline = box.y + (box.height - textHeight) * 0.5f + metrics_.ascent;
    const float originX = box.x - scrollX_;
    if (text_.empty()) {
        if (!placeholderRun_.glyphs.empty()) {
            painter.save();
            painter.translate(originX, baseline);
            painter.drawGlyphs(placeholderRun_, t.color(theme::kColorTextMuted));
            painter.restore();
        }
    } else {
        if (hasSelection()) {
            const float x0 = originX + offsetToX(selectionStart());
            const float x1 = originX + offsetToX(selectionEnd());
            painter.fillRect({x0, box.y, std::max(x1 - x0, 1.0f), box.height},
                             t.color(theme::kColorSelection, t.color(theme::kColorAccent).withAlpha(0.35f)));
        }
        if (!run_.glyphs.empty()) {
            painter.save();
            painter.translate(originX, baseline);
            painter.drawGlyphs(run_, t.color(enabled() ? theme::kColorText : theme::kColorTextMuted));
            painter.restore();
        }
    }
    if (focused() && caretVisible_ && enabled()) {
        const float x = originX + offsetToX(caret_);
        painter.fillRect({x - 0.75f, box.y + 1.0f, 1.5f, box.height - 2.0f}, t.color(theme::kColorText));
    }
    painter.restore();
}

bool TextField::onPointer(const PointerEvent& event) {
    switch (event.kind) {
    case PointerKind::Down: {
        if (event.button != PointerButton::Primary || !enabled()) {
            return false;
        }
        const std::size_t offset = xToOffset(event.position.x - textOriginX());
        if (event.clickCount >= 3) {
            selectAll();
        } else if (event.clickCount == 2) {
            selectWord(offset);
        } else {
            setCaret(offset, event.modifiers.shift);
        }
        dragging_ = event.clickCount < 2;
        return true;
    }
    case PointerKind::Move:
        if (!dragging_) {
            return false;
        }
        setCaret(xToOffset(event.position.x - textOriginX()), true);
        return true;
    case PointerKind::Up:
        if (event.button == PointerButton::Primary && dragging_) {
            dragging_ = false;
            return true;
        }
        return false;
    case PointerKind::Cancel:
        dragging_ = false;
        return true;
    default:
        return false;
    }
}

bool TextField::onKey(const KeyEvent& event) {
    if (!enabled()) {
        return false;
    }
    if (typesCharacter(event)) {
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
        insertText(event.text);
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
        setCaret(target, shift);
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
        setCaret(target, shift);
        return true;
    }
    case Key::Home:
        setCaret(0, shift);
        return true;
    case Key::End:
        setCaret(text_.size(), shift);
        return true;
    case Key::Backspace:
        deleteBackward(shortcut);
        return true;
    case Key::Delete:
        deleteForward(shortcut);
        return true;
    case Key::Enter:
    case Key::NumpadEnter:
        original_ = text_;
        if (onSubmit_) {
            onSubmit_(text_);
        }
        return true;
    case Key::Escape:
        if (text_ == original_) {
            return false; // nothing to revert: the ancestors may close a dialog
        }
        setText(original_);
        if (onChange_) {
            onChange_(text_);
        }
        if (onCancel_) {
            onCancel_();
        }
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
        if (!shortcut) {
            return false;
        }
        cut();
        return true;
    case Key::V:
        if (!shortcut) {
            return false;
        }
        paste();
        return true;
    default:
        return false;
    }
}

void TextField::onFocusChanged(bool focused) {
    if (focused) {
        original_ = text_;
        restartBlink();
        setAnimating(true);
    } else {
        setAnimating(false);
        dragging_ = false;
        caretVisible_ = true;
    }
    requestPaint();
}

void TextField::onThemeChanged() {
    applyTheme();
    invalidateShape();
    requestLayout();
}

void TextField::onAttached() {
    Element::onAttached();
    applyTheme();
    invalidateShape();
}

void TextField::tick(double now, double dt) {
    static_cast<void>(dt);
    const bool on = std::fmod(std::max(now - blinkStart_, 0.0), kBlinkPeriod) < kBlinkPeriod * 0.5;
    if (on != caretVisible_) {
        caretVisible_ = on;
        requestPaint();
    }
}

void TextField::describe(SemanticNode& node) const {
    node.role = SemanticRole::TextField;
    node.name = placeholder_;
    node.value = text_;
    if (enabled()) {
        node.actions.add(SemanticAction::SetText);
    }
}

base::Status TextField::perform(const SemanticRequest& request) {
    if (request.action != SemanticAction::SetText) {
        return Element::perform(request);
    }
    setText(request.text);
    // setText is the silent route, so the change callback is made here: a person typing fires it,
    // and an assistive technology setting the same text must not be quieter than they are.
    if (onChange_) {
        onChange_(text_);
    }
    return base::Status::success();
}

} // namespace keel::ui
