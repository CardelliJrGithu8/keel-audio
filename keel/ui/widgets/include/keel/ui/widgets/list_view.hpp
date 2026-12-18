#pragma once

#include <keel/ui/core/element.hpp>
#include <keel/ui/core/look.hpp>
#include <keel/ui/text/font.hpp>

#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// A vertical list with one selected row (docs/UI_DESIGN.md §11): rows are data the list paints
// itself (no element per row, so a thousand presets cost nothing until they scroll into view),
// with section headers, a secondary text at the right, hover, keyboard navigation, type-ahead,
// wheel and scrollbar scrolling, and activation by double click or Enter. A row's text that does
// not fit beside its secondary text is cut at the end with an ellipsis rather than drawn over it.
// Callbacks run on the UI thread. Threads: Control (UI thread).

namespace keel::ui {

struct ListRow {
    std::string text;
    std::string detail;  ///< secondary text, right-aligned and muted
    bool header = false; ///< a section title: painted small, never selected
    /// How far in the row sits, for a list showing something with a shape (TreeView flattens a
    /// node tree into rows and sets this). A row that has children of its own carries a disclosure
    /// the person can click, and Left and Right close and open it from the keyboard.
    std::uint16_t depth = 0;
    bool expandable = false;
    bool expanded = false;
};

class ListView : public Element {
public:
    ListView();

    /// Replaces the rows; the selection survives when it still names a selectable row.
    void setRows(std::vector<ListRow> rows);
    [[nodiscard]] std::span<const ListRow> rows() const noexcept { return rows_; }
    [[nodiscard]] std::size_t rowCount() const noexcept { return rows_.size(); }
    [[nodiscard]] std::optional<std::size_t> selected() const noexcept { return selected_; }
    /// Selects without firing the callback and scrolls the row into view; a header or a bad index
    /// clears the selection.
    void setSelected(std::optional<std::size_t> index);
    /// Selects as the user would: fires onSelect when the selection changes.
    void selectFromUser(std::optional<std::size_t> index);
    void setOnSelect(std::function<void(std::optional<std::size_t>)> callback) { onSelect_ = std::move(callback); }
    void setOnActivate(std::function<void(std::size_t)> callback) { onActivate_ = std::move(callback); }
    /// A row's disclosure was clicked, or Left or Right asked for it. The row's own `expanded` is
    /// not changed here: whoever owns the shape decides what opening it means and sets the rows
    /// again, which is what lets a tree fill a branch the first time it is opened.
    void setOnToggle(std::function<void(std::size_t, bool)> callback) { onToggle_ = std::move(callback); }
    /// Asks for row `index` to open or close, as its disclosure does.
    void toggle(std::size_t index, bool expanded);
    /// The width one level of depth indents a row.
    static constexpr float kIndent = 14.0f;
    /// The disclosure triangle's box for a row, in local coordinates; empty when the row has none.
    [[nodiscard]] Rect disclosureRect(std::size_t index) const noexcept;
    /// Fires onActivate for the selected row (what Enter and a double click do).
    void activate();

    void setRowHeight(float dips);
    [[nodiscard]] float rowHeight() const noexcept { return rowHeight_; }
    /// The size the list asks for when its style fixes none (220 x 160 by default).
    void setPreferredSize(Size size);
    [[nodiscard]] float scrollOffset() const noexcept { return scroll_; }
    void setScrollOffset(float offset);
    void scrollIntoView(std::size_t index);
    [[nodiscard]] float contentHeight() const noexcept { return rowHeight_ * static_cast<float>(rows_.size()); }
    [[nodiscard]] bool scrollable() const noexcept { return contentHeight() > bounds().height + 0.5f; }
    /// The row under a local point, header rows included.
    [[nodiscard]] std::optional<std::size_t> rowAt(Point local) const noexcept;
    /// A row's rectangle in local coordinates, after scrolling.
    [[nodiscard]] Rect rowRect(std::size_t index) const noexcept;
    [[nodiscard]] std::optional<std::size_t> hoveredRow() const noexcept { return hovered_; }
    [[nodiscard]] bool selectable(std::size_t index) const noexcept { return index < rows_.size() && !rows_[index].header; }
    /// A row's text as the last paint drew it: the whole text, or, where that did not fit beside the
    /// row's secondary text (kDetailGap short of it) or within the row, its start cut at a character
    /// with an ellipsis after it - empty when not even the ellipsis fit, or before the row was
    /// painted with fonts. The row keeps its whole text for type-ahead and assistive technology.
    [[nodiscard]] std::string_view shownText(std::size_t index) const noexcept;
    /// The least room between a row's text and its secondary text.
    static constexpr float kDetailGap = 8.0f;

    Size measure(const BoxConstraints& constraints) override;
    void paint(Painter& painter) override;
    void paintOverlay(Painter& painter) override;
    bool onPointer(const PointerEvent& event) override;
    bool onKey(const KeyEvent& event) override;
    void onHoverChanged(bool hovered) override;
    void onThemeChanged() override;
    void onAttached() override;
    void describe(SemanticNode& node) const override;
    /// Rows are data this widget paints, not child elements, so they reach an assistive technology
    /// as items rather than as nodes: a thousand-preset list stays one node with a thousand items
    /// instead of a thousand elements nobody laid out.
    [[nodiscard]] std::uint32_t itemCount() const noexcept override;
    [[nodiscard]] bool describeItem(std::uint32_t index, SemanticItem& out) const override;
    [[nodiscard]] std::uint32_t itemAtPoint(Point local) const noexcept override;
    base::Status perform(const SemanticRequest& request) override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "ListView"; }

    static constexpr float kScrollbarWidth = 6.0f;
    static constexpr float kPadX = 10.0f;

private:
    struct Shaped {
        GlyphRun text;
        GlyphRun detail;
        float textAdvance = 0.0f;
        float detailAdvance = 0.0f;
        bool done = false;
        // The text cut to fit (fitText), kept for the room it was cut for.
        GlyphRun shown;
        std::string shownText;
        float shownFor = -1.0f;
        bool elided = false;
    };
    [[nodiscard]] text::FontSpec fontSpec(ThemeKey role) const;
    void ensureMetrics();
    void ensureShaped(std::size_t index);
    /// The run to draw for row `index` within `room` dips: its shaped text when that fits, otherwise
    /// its start with an ellipsis, cut again only when the room changes.
    const GlyphRun& fitText(std::size_t index, float room);
    void invalidateShapes();
    /// The next selectable row from `from` in `direction` (the first or last without one); `from`
    /// when there is none further on.
    [[nodiscard]] std::optional<std::size_t> step(std::optional<std::size_t> from, int direction, std::size_t count) const noexcept;
    [[nodiscard]] float maxScroll() const noexcept;
    [[nodiscard]] Rect scrollbarThumb() const noexcept;
    void typeAhead(char c);

    std::vector<ListRow> rows_;
    std::vector<Shaped> shaped_;
    std::optional<std::size_t> selected_;
    std::optional<std::size_t> hovered_;
    std::optional<std::size_t> reveal_; ///< a row to scroll into view once the list has a size
    float rowHeight_ = 22.0f;
    Size preferred_{220.0f, 160.0f};
    float scroll_ = 0.0f;
    bool draggingThumb_ = false;
    float dragStartY_ = 0.0f;
    float dragStartScroll_ = 0.0f;
    bool metricsReady_ = false;
    text::FontMetrics metrics_;
    text::FontMetrics smallMetrics_;
    std::vector<text::ShapedGlyph> scratch_;
    LookScratch lookScratch_; ///< the paths a look records the box, a row or the bar into
    Path disclosure_;         ///< a disclosure triangle, recorded again for each row that has one
    std::function<void(std::optional<std::size_t>)> onSelect_;
    std::function<void(std::size_t)> onActivate_;
    std::function<void(std::size_t, bool)> onToggle_;
};

} // namespace keel::ui
