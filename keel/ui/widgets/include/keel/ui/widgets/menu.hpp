#pragma once

#include <keel/ui/core/element.hpp>
#include <keel/ui/text/font.hpp>
#include <keel/ui/widgets/controls.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// A menu (docs/UI_DESIGN.md §11): a column of items, one highlighted by the pointer or the arrow
// keys, activated by a click (a release inside the item) or Enter and Space; separators and
// disabled items are skipped; a checked item shows a mark and a detail (a shortcut, say) sits at
// the right. Escape reports a dismissal. The menu paints its rows alone: it sits inside a Popup's
// panel (a Dropdown does this) or wherever the owner puts it. Threads: Control (UI thread).
//
// A menu given less height than its rows scrolls, as ListView does: the wheel moves it, a highlight
// set from the keys or by the owner is brought into view (a new list's highlight once it is laid
// out, so a Dropdown opens on its choice), and a thin bar at the right shows where the view is. The
// pointer's highlight never scrolls it: a row half in view under the pointer would scroll a new row
// under it, and that one another. Every row stays an item for an assistive technology, in view or
// not. Until 2026-09-27 a list taller than its popup painted its last rows outside the panel, where
// they could be neither seen nor chosen (High Wired Nerves' 27-role dropdown).

namespace keel::ui {

struct MenuItem {
    std::string text;
    std::string detail;
    bool enabled = true;
    bool checked = false;
    bool separator = false;
};

class Menu final : public Element {
public:
    Menu();

    void setItems(std::vector<MenuItem> items);
    [[nodiscard]] std::span<const MenuItem> items() const noexcept { return items_; }
    [[nodiscard]] std::optional<std::size_t> highlighted() const noexcept { return highlighted_; }
    /// Highlights an item (silently); a separator or disabled item clears the highlight.
    void setHighlighted(std::optional<std::size_t> index);
    /// Activates an item: enabled and not a separator; reports it.
    void activate(std::size_t index);
    void setOnActivate(std::function<void(std::size_t)> callback) { onActivate_ = std::move(callback); }
    /// Escape.
    void setOnDismiss(Callback callback) { onDismiss_ = std::move(callback); }
    [[nodiscard]] bool activatable(std::size_t index) const noexcept {
        return index < items_.size() && items_[index].enabled && !items_[index].separator;
    }

    [[nodiscard]] std::optional<std::size_t> itemAt(Point local) const noexcept;
    /// Where an item sits in the menu's box, the scroll applied: above 0 or below the height when it
    /// is scrolled out of view.
    [[nodiscard]] Rect itemRect(std::size_t index) const noexcept;
    [[nodiscard]] float rowHeight() const noexcept { return rowHeight_; }

    /// How far the rows are scrolled up, in pixels, between 0 and maxScroll().
    [[nodiscard]] float scrollOffset() const noexcept { return scroll_; }
    void setScrollOffset(float offset);
    /// How far the rows can scroll: their height beyond the menu's own; 0 when they fit.
    [[nodiscard]] float maxScroll() const noexcept;
    [[nodiscard]] bool scrollable() const noexcept { return maxScroll() > 0.5f; }
    /// Scrolls as little as brings the item wholly into view.
    void scrollIntoView(std::size_t index);

    Size measure(const BoxConstraints& constraints) override;
    void layoutChildren() override;
    void paint(Painter& painter) override;
    bool onPointer(const PointerEvent& event) override;
    bool onKey(const KeyEvent& event) override;
    void onHoverChanged(bool hovered) override;
    void onThemeChanged() override;
    void onAttached() override;
    void describe(SemanticNode& node) const override;
    /// Entries are data this widget paints, so they reach an assistive technology as items.
    [[nodiscard]] std::uint32_t itemCount() const noexcept override;
    [[nodiscard]] bool describeItem(std::uint32_t index, SemanticItem& out) const override;
    [[nodiscard]] std::uint32_t itemAtPoint(Point local) const noexcept override;
    base::Status perform(const SemanticRequest& request) override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "Menu"; }

    static constexpr float kPadX = 10.0f;
    static constexpr float kPadY = 4.0f;
    static constexpr float kCheckWidth = 18.0f;
    static constexpr float kDetailGap = 24.0f;
    static constexpr float kSeparatorHeight = 9.0f;
    static constexpr float kMinWidth = 120.0f;

private:
    LookScratch lookScratch_; ///< the paths a look records a row into
    struct Shaped {
        GlyphRun text;
        GlyphRun detail;
        float textAdvance = 0.0f;
        float detailAdvance = 0.0f;
        bool done = false;
    };
    [[nodiscard]] text::FontSpec fontSpec(ThemeKey role) const;
    void ensureMetrics();
    void ensureShaped(std::size_t index);
    void invalidateShapes();
    [[nodiscard]] std::optional<std::size_t> step(std::optional<std::size_t> from, int direction) const noexcept;
    [[nodiscard]] float widthOf(std::size_t index);
    /// Every row's height and the padding: what the rows would need to show at once.
    [[nodiscard]] float contentHeight() const noexcept;
    /// An item's place among the rows, before the scroll.
    [[nodiscard]] Rect contentItemRect(std::size_t index) const noexcept;
    /// Highlights without scrolling: the pointer's highlight (see the header comment).
    void highlightUnderPointer(std::optional<std::size_t> index);

    std::vector<MenuItem> items_;
    std::vector<Shaped> shaped_;
    std::optional<std::size_t> highlighted_;
    float scroll_ = 0.0f;
    bool revealPending_ = false; ///< a new list: bring the highlight into view once laid out
    float rowHeight_ = 24.0f;
    bool metricsReady_ = false;
    text::FontMetrics metrics_;
    text::FontMetrics smallMetrics_;
    std::vector<text::ShapedGlyph> scratch_;
    std::function<void(std::size_t)> onActivate_;
    Callback onDismiss_;
};

} // namespace keel::ui
