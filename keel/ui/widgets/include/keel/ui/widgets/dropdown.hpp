#pragma once

#include <keel/ui/core/element.hpp>
#include <keel/ui/text/font.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/menu.hpp>
#include <keel/ui/widgets/popup.hpp>

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// A dropdown (docs/UI_DESIGN.md §11): one option chosen from a list. The control shows the chosen
// option's text with a chevron, under an optional title; a press, Space or Enter opens the list
// as a Menu in a Popup under the scene root (the chosen option checked and highlighted), the arrow
// keys and the wheel change the choice without opening it. A change from the user fires onChange;
// setSelected is silent (bindings and presets). Semantics: a combo box. Threads: Control.

namespace keel::ui {

class Dropdown final : public Element {
public:
    explicit Dropdown(std::vector<std::string> options = {}, std::size_t selected = 0);

    void setOptions(std::vector<std::string> options);
    [[nodiscard]] std::span<const std::string> options() const noexcept { return options_; }
    [[nodiscard]] std::size_t selected() const noexcept { return selected_; }
    /// Chooses an option without firing callbacks (bindings and presets); clamped.
    void setSelected(std::size_t index);
    /// Chooses an option as a user edit: fires onChange when it changed.
    void selectFromUser(std::size_t index);
    void setOnChange(std::function<void(std::size_t)> callback) { onChange_ = std::move(callback); }
    [[nodiscard]] const std::string& selectedText() const noexcept;
    void setTitle(std::string_view title);
    [[nodiscard]] const std::string& title() const noexcept { return title_->text(); }

    /// Opens the list in a popup under the scene root (created on first use, then shown and hidden).
    void open();
    void close();
    [[nodiscard]] bool isOpen() const noexcept { return popup_ != nullptr && popup_->isOpen(); }
    [[nodiscard]] Popup* popup() const noexcept { return popup_; }
    [[nodiscard]] Menu* menu() const noexcept { return menu_; }
    /// The control's box below the title, in local coordinates.
    [[nodiscard]] Rect boxRect() const noexcept;

    Size measure(const BoxConstraints& constraints) override;
    void layoutChildren() override;
    void paint(Painter& painter) override;
    void paintOverlay(Painter& painter) override;
    bool onPointer(const PointerEvent& event) override;
    bool onKey(const KeyEvent& event) override;
    void onHoverChanged(bool hovered) override;
    void onThemeChanged() override;
    void onAttached() override;
    void onDetached() override;
    void describe(SemanticNode& node) const override;
    base::Status perform(const SemanticRequest& request) override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "Dropdown"; }

    static constexpr float kMinWidth = 96.0f;
    static constexpr float kPadX = 10.0f;
    static constexpr float kChevronWidth = 22.0f;

private:
    LookScratch lookScratch_; ///< the paths a look records the box and its mark into
    [[nodiscard]] text::FontSpec fontSpec() const;
    void ensureShaped();
    [[nodiscard]] float maxAdvance();
    [[nodiscard]] float controlHeight() const noexcept;
    [[nodiscard]] float titleHeight() const noexcept;

    Label* title_;
    std::vector<std::string> options_;
    std::size_t selected_ = 0;
    std::function<void(std::size_t)> onChange_;
    Popup* popup_ = nullptr;
    Menu* menu_ = nullptr;
    GlyphRun run_;
    float advance_ = 0.0f;
    std::size_t shapedIndex_ = static_cast<std::size_t>(-1);
    text::FontMetrics metrics_;
    bool metricsReady_ = false;
    std::vector<float> advances_; ///< every option's advance, for the width
    std::vector<text::ShapedGlyph> scratch_;
};

} // namespace keel::ui
