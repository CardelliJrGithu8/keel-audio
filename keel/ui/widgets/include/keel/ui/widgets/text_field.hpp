#pragma once

#include <keel/ui/core/element.hpp>
#include <keel/ui/core/look.hpp>
#include <keel/ui/text/font.hpp>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// A single-line text field (docs/UI_DESIGN.md §11): UTF-8 text with a caret and a selection,
// edited from typed text and keys, placed and selected with the pointer, cut, copied and pasted
// through the scene's clipboard, with a placeholder and submit / cancel callbacks. Offsets are
// byte offsets into the text and always sit on code point boundaries; the layout is
// left-to-right. Callbacks run on the UI thread. Threads: Control (UI thread).

namespace keel::ui {

using TextCallback = std::function<void(std::string_view)>;

class TextField : public Element {
public:
    explicit TextField(std::string text = {});

    /// Sets the text without firing callbacks; the caret moves to the end and the selection clears.
    void setText(std::string_view text);
    [[nodiscard]] const std::string& text() const noexcept { return text_; }
    /// Shown muted while the text is empty; also the field's accessible name.
    void setPlaceholder(std::string_view text);
    [[nodiscard]] const std::string& placeholder() const noexcept { return placeholder_; }
    /// The most code points the text may hold; 0 for no limit.
    void setMaxLength(std::size_t codePoints) noexcept { maxLength_ = codePoints; }
    [[nodiscard]] std::size_t maxLength() const noexcept { return maxLength_; }
    /// The width the field asks for when its style fixes none (160 by default).
    void setPreferredWidth(float dips);

    /// Fires after every user edit with the new text.
    void setOnChange(TextCallback callback) { onChange_ = std::move(callback); }
    /// Fires on Enter with the text.
    void setOnSubmit(TextCallback callback) { onSubmit_ = std::move(callback); }
    /// Fires on Escape after the text reverted to what it was when the field took focus (or was
    /// last submitted). An Escape with nothing to revert is left to the ancestors.
    void setOnCancel(std::function<void()> callback) { onCancel_ = std::move(callback); }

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

    // ---- edits as the user makes them (they fire onChange) ---------------------------------------
    /// Replaces the selection, or inserts at the caret; line breaks and other control characters
    /// are dropped and the length limit is honoured.
    void insertText(std::string_view text);
    /// Removes the selection, else the code point (the word with `word`) before the caret.
    void deleteBackward(bool word = false);
    /// Removes the selection, else the code point (the word with `word`) after the caret.
    void deleteForward(bool word = false);
    void copy();
    void cut();
    void paste();

    /// The horizontal position of a byte offset, relative to the text origin.
    [[nodiscard]] float offsetToX(std::size_t offset);
    /// The byte offset nearest to `x`, relative to the text origin.
    [[nodiscard]] std::size_t xToOffset(float x);

    Size measure(const BoxConstraints& constraints) override;
    void paint(Painter& painter) override;
    bool onPointer(const PointerEvent& event) override;
    bool onKey(const KeyEvent& event) override;
    void onFocusChanged(bool focused) override;
    void onThemeChanged() override;
    void onAttached() override;
    void tick(double now, double dt) override;
    void describe(SemanticNode& node) const override;
    base::Status perform(const SemanticRequest& request) override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "TextField"; }

private:
    LookScratch lookScratch_; ///< the paths a look records the box into
    [[nodiscard]] text::FontSpec fontSpec() const;
    void applyTheme();
    void ensureShaped();
    void invalidateShape() noexcept { shaped_ = false; }
    [[nodiscard]] std::size_t snap(std::size_t offset) const noexcept;
    [[nodiscard]] std::size_t previousBoundary(std::size_t offset) const noexcept;
    [[nodiscard]] std::size_t nextBoundary(std::size_t offset) const noexcept;
    [[nodiscard]] std::size_t previousWord(std::size_t offset) const noexcept;
    [[nodiscard]] std::size_t nextWord(std::size_t offset) const noexcept;
    void replace(std::size_t begin, std::size_t end, std::string_view with);
    void changed();
    void keepCaretVisible();
    void restartBlink();
    [[nodiscard]] Rect textBox() const noexcept;
    [[nodiscard]] float textOriginX() const noexcept;

    std::string text_;
    std::string placeholder_;
    std::string original_; ///< the text when the field took focus or last submitted (Escape restores it)
    std::size_t caret_ = 0;
    std::size_t anchor_ = 0;
    std::size_t maxLength_ = 0;
    float preferredWidth_ = 160.0f;
    float scrollX_ = 0.0f; ///< how far the text is shifted left to keep the caret in view
    bool dragging_ = false;
    bool shaped_ = false;
    bool caretVisible_ = true;
    double blinkStart_ = 0.0;
    GlyphRun run_;
    GlyphRun placeholderRun_;
    std::vector<text::ShapedGlyph> glyphs_; ///< the shaper's output for the text: clusters map offsets to positions
    std::vector<text::ShapedGlyph> placeholderScratch_;
    float advance_ = 0.0f;
    text::FontMetrics metrics_;
    TextCallback onChange_;
    TextCallback onSubmit_;
    std::function<void()> onCancel_;
};

} // namespace keel::ui
