#pragma once

#include <keel/ui/core/element.hpp>

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// Tabs (docs/UI_DESIGN.md §11): a strip of titles over one page shown at a time. addTab returns
// the page, a column the owner fills; a press on a title or Space and Enter on a focused one select
// it, Left and Right, Home and End move the selection and the focus along the strip; a hidden page
// takes no space and its children are no tab stops. A user's choice fires onChange, setSelected is
// silent. Threads: Control (UI thread).

namespace keel::ui {

class Tabs final : public Element {
public:
    Tabs();

    /// Adds a tab and returns its page (a column that stretches its children).
    Element& addTab(std::string_view title);
    [[nodiscard]] std::size_t tabCount() const noexcept { return pages_.size(); }
    [[nodiscard]] Element& page(std::size_t index) noexcept { return *pages_[index]; }
    [[nodiscard]] const std::string& title(std::size_t index) const noexcept { return titles_[index]; }
    [[nodiscard]] std::size_t selected() const noexcept { return selected_; }
    /// Shows a page without firing callbacks; clamped.
    void setSelected(std::size_t index);
    /// Shows a page as a user's choice: fires onChange when it changed.
    void selectFromUser(std::size_t index);
    void setOnChange(std::function<void(std::size_t)> callback) { onChange_ = std::move(callback); }
    /// The strip of titles and one title's element (a focusable button-like element).
    [[nodiscard]] Element& strip() noexcept { return *strip_; }
    [[nodiscard]] Element& tabButton(std::size_t index) noexcept;

    bool onKey(const KeyEvent& event) override;
    void describe(SemanticNode& node) const override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "Tabs"; }

private:
    class TabButton;
    void apply();
    [[nodiscard]] std::size_t focusedTab() const noexcept;

    Element* strip_;
    Element* pageHost_;
    std::vector<TabButton*> buttons_;
    std::vector<Element*> pages_;
    std::vector<std::string> titles_;
    std::size_t selected_ = 0;
    std::function<void(std::size_t)> onChange_;
};

} // namespace keel::ui
