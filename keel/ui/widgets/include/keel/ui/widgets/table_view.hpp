#pragma once

#include <keel/ui/core/element.hpp>
#include <keel/ui/core/look.hpp>
#include <keel/ui/text/font.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

// A table of rows and columns (docs/UI_DESIGN.md §11): a modulation matrix's connections, a sample
// map, a list of takes - anything a list can only show by squeezing into one line of text and a
// detail. Columns have titles and widths, rows are cells, and one row at a time is selected. The
// rows are data the view paints, not elements, so a thousand of them cost a thousand strings and
// not a thousand elements: they reach an assistive technology as items, the way a list's rows do.
// Threads: Control.

namespace keel::ui {

enum class ColumnAlign : std::uint8_t { Left, Right };

struct TableColumn {
    std::string title;
    /// Device-independent pixels when `flexible` is false; a share of what is left when it is.
    float width = 100.0f;
    bool flexible = false;
    ColumnAlign align = ColumnAlign::Left;
};

/// One row's cells, in column order. A row with fewer cells than columns leaves the rest blank.
struct TableRow {
    std::vector<std::string> cells;
    bool enabled = true;
    std::uint64_t tag = 0; ///< the product's own handle, carried through selection untouched
};

class TableView final : public Element {
public:
    TableView();

    void setColumns(std::vector<TableColumn> columns);
    [[nodiscard]] std::span<const TableColumn> columns() const noexcept { return columns_; }
    void setRows(std::vector<TableRow> rows);
    [[nodiscard]] std::span<const TableRow> rows() const noexcept { return rows_; }
    [[nodiscard]] std::size_t rowCount() const noexcept { return rows_.size(); }

    [[nodiscard]] std::optional<std::size_t> selected() const noexcept { return selected_; }
    /// Selects without firing the callback, and scrolls the row into view.
    void setSelected(std::optional<std::size_t> index);
    /// Selects as the person would: fires onSelect when the selection changes.
    void selectFromUser(std::optional<std::size_t> index);
    void setOnSelect(std::function<void(std::optional<std::size_t>)> callback) { onSelect_ = std::move(callback); }
    void setOnActivate(std::function<void(std::size_t)> callback) { onActivate_ = std::move(callback); }
    /// A column title was clicked: a product sorts its own rows and sets them again. The view has
    /// no opinion about order, because only the product knows what its cells mean.
    void setOnHeaderClick(std::function<void(std::size_t)> callback) { onHeaderClick_ = std::move(callback); }
    void activate();

    void setRowHeight(float dips);
    [[nodiscard]] float rowHeight() const noexcept { return rowHeight_; }
    [[nodiscard]] float headerHeight() const noexcept { return headerHeight_; }
    void setPreferredSize(Size size);
    [[nodiscard]] float scrollOffset() const noexcept { return scroll_; }
    void setScrollOffset(float offset);
    void scrollIntoView(std::size_t index);
    [[nodiscard]] float contentHeight() const noexcept { return rowHeight_ * static_cast<float>(rows_.size()); }
    [[nodiscard]] bool scrollable() const noexcept;
    /// The row under a local point, or nothing over the header or past the last row.
    [[nodiscard]] std::optional<std::size_t> rowAt(Point local) const noexcept;
    [[nodiscard]] Rect rowRect(std::size_t index) const noexcept;
    /// A column's x and width in local coordinates, after the flexible columns have shared out
    /// whatever the fixed ones left.
    [[nodiscard]] Rect columnRect(std::size_t column) const noexcept;

    Size measure(const BoxConstraints& constraints) override;
    void paint(Painter& painter) override;
    void paintOverlay(Painter& painter) override;
    bool onPointer(const PointerEvent& event) override;
    bool onKey(const KeyEvent& event) override;
    void onHoverChanged(bool hovered) override;
    void onThemeChanged() override;
    void onAttached() override;
    void describe(SemanticNode& node) const override;
    /// A row is an item, and its name is its cells read in order, so a screen reader announces
    /// "Cutoff, LFO, 35%" rather than the first column alone.
    [[nodiscard]] std::uint32_t itemCount() const noexcept override;
    [[nodiscard]] bool describeItem(std::uint32_t index, SemanticItem& out) const override;
    [[nodiscard]] std::uint32_t itemAtPoint(Point local) const noexcept override;
    base::Status perform(const SemanticRequest& request) override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "TableView"; }

    static constexpr float kScrollbarWidth = 6.0f;
    static constexpr float kPadX = 8.0f;

private:
    struct Shaped {
        std::vector<GlyphRun> cells;
        std::vector<float> advances;
        bool done = false;
    };
    [[nodiscard]] text::FontSpec fontSpec(ThemeKey role) const;
    void ensureMetrics();
    void ensureShaped(std::size_t index);
    void invalidateShapes();
    [[nodiscard]] float maxScroll() const noexcept;
    [[nodiscard]] Rect scrollbarThumb() const noexcept;
    void layoutColumns() const;

    std::vector<TableColumn> columns_;
    std::vector<TableRow> rows_;
    mutable std::vector<Rect> columnRects_;
    mutable float laidOutWidth_ = -1.0f;
    std::vector<Shaped> shaped_;
    std::vector<GlyphRun> headerShaped_;
    text::FontMetrics metrics_{};
    text::FontMetrics smallMetrics_{};
    bool metricsReady_ = false;
    bool headerReady_ = false;
    std::optional<std::size_t> selected_;
    std::optional<std::size_t> hovered_;
    std::optional<std::size_t> reveal_;
    std::function<void(std::optional<std::size_t>)> onSelect_;
    std::function<void(std::size_t)> onActivate_;
    std::function<void(std::size_t)> onHeaderClick_;
    Size preferred_{280.0f, 160.0f};
    float rowHeight_ = 22.0f;
    float headerHeight_ = 22.0f;
    float scroll_ = 0.0f;
    float dragStartY_ = 0.0f;
    float dragStartScroll_ = 0.0f;
    bool draggingThumb_ = false;
    LookScratch lookScratch_; ///< the paths a look records the box, a row or the bar into
};

} // namespace keel::ui
