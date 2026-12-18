#pragma once

#include <keel/ui/core/element.hpp>
#include <keel/ui/text/font.hpp>
#include <keel/ui/widgets/text_field.hpp>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// A multi-line text editor (docs/UI_DESIGN.md §11): UTF-8 paragraphs separated by '\n', each
// shaped once (an edit shapes the paragraphs it touches again, no others) and wrapped at the
// box's width on the spaces between words (a word wider than the box breaks inside it), or laid
// out unwrapped and scrolled sideways; a caret and a selection on code point boundaries, edited
// from typed text and the editing keys, placed and selected with the pointer, cut, copied and
// pasted through the scene's clipboard; an edit history the editor undoes and redoes itself; a
// placeholder; a read-only mode that still selects and copies. Enter breaks the line, Ctrl+Enter
// submits; Tab and Escape are left to the ancestors. Offsets are byte offsets into the text and
// always sit on code point boundaries; the layout is left-to-right. Callbacks run on the UI
// thread. Threads: Control (UI thread).

namespace keel::ui {

class TextArea : public Element {
public:
    /// One visual line: a byte range of the text whose end excludes the break that follows, and
    /// whether that break is a soft wrap rather than a paragraph end.
    struct LineRange {
        std::size_t begin = 0;
        std::size_t end = 0;
        bool wrapped = false;
    };

    explicit TextArea(std::string text = {});

    /// Sets the text without firing callbacks: the caret moves to the start, the selection
    /// clears, the view scrolls to the top and the edit history is dropped.
    void setText(std::string_view text);
    [[nodiscard]] const std::string& text() const noexcept { return text_; }
    /// Shown muted while the text is empty; also the editor's accessible name.
    void setPlaceholder(std::string_view text);
    [[nodiscard]] const std::string& placeholder() const noexcept { return placeholder_; }
    /// Wraps paragraphs at the box's width (the default); off, every paragraph is one line and
    /// the text scrolls sideways to keep the caret in view.
    void setWordWrap(bool wrap);
    [[nodiscard]] bool wordWrap() const noexcept { return wordWrap_; }
    /// A read-only editor refuses every edit and still places the caret, selects and copies.
    void setReadOnly(bool readOnly);
    [[nodiscard]] bool readOnly() const noexcept { return readOnly_; }
    /// The size the editor asks for when its style fixes none (240 × 96 by default).
    void setPreferredSize(Size size);
    [[nodiscard]] Size preferredSize() const noexcept { return preferredSize_; }

    /// Fires after every user edit, undo and redo included, with the new text.
    void setOnChange(TextCallback callback) { onChange_ = std::move(callback); }
    /// Fires on Ctrl+Enter with the text.
    void setOnSubmit(TextCallback callback) { onSubmit_ = std::move(callback); }

    // ---- caret and selection -------------------------------------------------------------------
    [[nodiscard]] std::size_t caret() const noexcept { return caret_; }
    [[nodiscard]] std::size_t anchor() const noexcept { return anchor_; }
    [[nodiscard]] bool hasSelection() const noexcept { return caret_ != anchor_; }
    [[nodiscard]] std::size_t selectionStart() const noexcept { return std::min(caret_, anchor_); }
    [[nodiscard]] std::size_t selectionEnd() const noexcept { return std::max(caret_, anchor_); }
    [[nodiscard]] std::string_view selectedText() const noexcept;
    /// Moves the caret to a byte offset (snapped to a boundary); the anchor follows unless `extend`.
    void setCaret(std::size_t offset, bool extend = false);
    void selectAll();
    /// Selects the word around a byte offset (a single code point when it is not in a word).
    void selectWord(std::size_t offset);
    /// Selects the paragraph around a byte offset, without its line break.
    void selectParagraph(std::size_t offset);

    // ---- edits as the user makes them (they fire onChange) ---------------------------------------
    /// Replaces the selection, or inserts at the caret. Windows and old Mac line endings become
    /// '\n', a tab becomes four spaces and other control characters are dropped.
    void insertText(std::string_view text);
    /// Replaces the selection, or inserts at the caret, a line break.
    void insertNewline();
    /// Removes the selection, else the code point (the word with `word`) before the caret.
    void deleteBackward(bool word = false);
    /// Removes the selection, else the code point (the word with `word`) after the caret.
    void deleteForward(bool word = false);
    void copy();
    void cut();
    void paste();

    // ---- history (the editor's own; a product's document undo is M40) -----------------------------
    /// Reverts the last edit; consecutively typed characters and consecutive single deletions
    /// revert as one. False with nothing to revert.
    bool undo();
    bool redo();
    [[nodiscard]] bool canUndo() const noexcept { return !undo_.empty(); }
    [[nodiscard]] bool canRedo() const noexcept { return !redo_.empty(); }
    void clearHistory() noexcept;

    // ---- lines (visual lines, after wrapping) ---------------------------------------------------
    [[nodiscard]] std::size_t lineCount();
    [[nodiscard]] LineRange line(std::size_t index);
    /// The visual line the caret shows on: at a soft wrap, the upper line after End or a press
    /// beyond its last character, else the lower one.
    [[nodiscard]] std::size_t caretLine();
    [[nodiscard]] float lineHeight();
    /// The caret's top in local coordinates, scrolling included.
    [[nodiscard]] Point caretPosition();
    /// The byte offset nearest to a local point.
    [[nodiscard]] std::size_t offsetAt(Point local);

    // ---- scrolling ------------------------------------------------------------------------------
    [[nodiscard]] float scrollOffset() const noexcept { return scrollY_; }
    /// Scrolls to `offset` pixels from the top, clamped to what the lines allow.
    void setScrollOffset(float offset);
    [[nodiscard]] float maxScroll();
    [[nodiscard]] bool scrollable() { return maxScroll() > 0.5f; }
    /// The scrollbar's thumb in local coordinates; empty when nothing scrolls.
    [[nodiscard]] Rect scrollbarThumb();

    Size measure(const BoxConstraints& constraints) override;
    void paint(Painter& painter) override;
    bool onPointer(const PointerEvent& event) override;
    bool onKey(const KeyEvent& event) override;
    void onFocusChanged(bool focused) override;
    void onThemeChanged() override;
    void onAttached() override;
    void tick(double now, double dt) override;
    void describe(SemanticNode& node) const override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "TextArea"; }

    static constexpr float kScrollbarWidth = 6.0f;
    static constexpr int kWheelLines = 3;            ///< lines per wheel notch
    static constexpr std::size_t kHistoryLimit = 256; ///< edits kept for undo

private:
    LookScratch lookScratch_; ///< the paths a look records the box into
    /// A paragraph: a byte range without its '\n' and its shaped glyphs, whose clusters are
    /// offsets from `begin`, so that an edit elsewhere in the text moves the range alone.
    struct Paragraph {
        std::size_t begin = 0;
        std::size_t end = 0;
        std::vector<text::ShapedGlyph> glyphs;
        float advance = 0.0f;
    };
    /// A visual line: a slice of a paragraph's glyphs whose origin is `x0` into the paragraph.
    struct Line {
        std::size_t paragraph = 0;
        std::size_t firstGlyph = 0; ///< into the paragraph's glyphs
        std::size_t endGlyph = 0;
        std::size_t begin = 0; ///< text offsets
        std::size_t end = 0;
        float x0 = 0.0f;
        float width = 0.0f;
        bool wrapped = false;
    };
    /// One reversible edit: `removed` was replaced by `inserted` at `begin`.
    struct Edit {
        std::size_t begin = 0;
        std::string removed;
        std::string inserted;
        std::size_t caretBefore = 0;
        std::size_t anchorBefore = 0;
        std::size_t caretAfter = 0;
        bool typed = false; ///< one typed character or one deletion: the next such edit joins it
    };

    [[nodiscard]] text::FontSpec fontSpec() const;
    void ensureShaped();
    void ensureLaidOut();
    void invalidateShape() noexcept { shaped_ = laidOut_ = false; }
    void shapeParagraph(Paragraph& paragraph, text::FontLibrary& library, const text::FontSpec& spec);
    void splitParagraphs(std::size_t begin, std::size_t end, std::vector<Paragraph>& out) const;
    void replaceText(std::size_t begin, std::size_t end, std::string_view with);
    void wrapLines(float width);
    [[nodiscard]] bool editable() const noexcept { return enabled() && !readOnly_; }
    [[nodiscard]] std::size_t snap(std::size_t offset) const noexcept;
    [[nodiscard]] std::size_t previousBoundary(std::size_t offset) const noexcept;
    [[nodiscard]] std::size_t nextBoundary(std::size_t offset) const noexcept;
    [[nodiscard]] std::size_t previousWord(std::size_t offset) const noexcept;
    [[nodiscard]] std::size_t nextWord(std::size_t offset) const noexcept;
    [[nodiscard]] std::size_t paragraphOf(std::size_t offset) const noexcept;
    [[nodiscard]] std::size_t lineOf(std::size_t offset, bool upstream) const noexcept;
    [[nodiscard]] float xInLine(std::size_t line, std::size_t offset) const noexcept;
    [[nodiscard]] float lineEndX(std::size_t line) const noexcept;
    [[nodiscard]] std::size_t offsetInLine(std::size_t line, float x, bool& upstream) const noexcept;
    [[nodiscard]] std::size_t hit(Point local, bool& upstream);
    void placeCaret(std::size_t offset, bool extend, bool upstream);
    void moveLines(long delta, bool extend);
    void insert(std::string_view clean, bool typed);
    void applyEdit(std::size_t begin, std::size_t end, std::string_view with, bool typed);
    void changed();
    void keepCaretVisible();
    void restartBlink();
    [[nodiscard]] Rect textBox() const noexcept;
    [[nodiscard]] float viewportHeight() const noexcept { return textBox().height; }
    [[nodiscard]] float contentHeight() const noexcept { return static_cast<float>(lines_.size()) * lineHeight_; }
    bool scrollbarPointer(const PointerEvent& event);

    std::string text_;
    std::string placeholder_;
    std::size_t caret_ = 0;
    std::size_t anchor_ = 0;
    bool upstream_ = false; ///< the caret at a soft wrap shows on the upper line
    float goalX_ = -1.0f;   ///< the column vertical moves aim for, or negative
    bool wordWrap_ = true;
    bool readOnly_ = false;
    Size preferredSize_{240.0f, 96.0f};
    float scrollX_ = 0.0f;
    float scrollY_ = 0.0f;
    bool dragging_ = false;
    bool draggingThumb_ = false;
    float dragStartY_ = 0.0f;
    float dragStartScroll_ = 0.0f;
    bool shaped_ = false;
    bool laidOut_ = false;
    float wrapWidth_ = -1.0f; ///< the width the lines were wrapped at; negative for none
    float contentWidth_ = 0.0f;
    float lineHeight_ = 16.0f;
    bool caretVisible_ = true;
    double blinkStart_ = 0.0;
    std::vector<Paragraph> paragraphs_;
    std::vector<Line> lines_;
    std::vector<GlyphRun> runs_; ///< one per visual line, origins relative to the line's origin
    GlyphRun scratchRun_;
    std::vector<text::ShapedGlyph> scratch_;
    GlyphRun placeholderRun_;
    text::FontMetrics metrics_;
    std::vector<Edit> undo_;
    std::vector<Edit> redo_;
    TextCallback onChange_;
    TextCallback onSubmit_;
};

} // namespace keel::ui
