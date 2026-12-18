#pragma once

#include <keel/ui/core/element.hpp>
#include <keel/ui/widgets/controls.hpp>

#include <optional>
#include <string_view>

// A popup (docs/UI_DESIGN.md §11): an element that covers its parent's whole box while open and
// holds one panel, dropped below an anchor rectangle (above it when there is no room below, kept
// inside the box) or centred without one. It is transparent by default (a menu, a dropdown's list)
// and paints the theme's scrim with setScrim (a sheet); either way nothing under it reacts while
// it is open, a press beside the panel closes it, so does Escape, and the owner hears about it
// once. The focus moves into the popup when it opens and leaves it when it closes. The owner
// builds its content inside content(); the popup is positioned absolutely by its parent (a
// scene root, usually) and hidden until opened. Threads: Control (UI thread).

namespace keel::ui {

class Popup : public Element {
public:
    Popup();

    /// The panel the owner fills; a column that stretches its children.
    [[nodiscard]] Panel& content() noexcept { return *panel_; }
    /// The panel's size; clamped to the box minus the margins.
    void setContentSize(Size size);
    [[nodiscard]] Size contentSize() const noexcept { return contentSize_; }
    /// Where the panel drops from, in scene coordinates; none centres the panel.
    void setAnchor(const Rect& sceneRect);
    void clearAnchor();
    [[nodiscard]] const std::optional<Rect>& anchor() const noexcept { return anchor_; }
    /// Paints the theme's scrim over the parent (a sheet) instead of staying transparent.
    void setScrim(bool scrim);
    [[nodiscard]] bool scrim() const noexcept { return scrim_; }

    /// Shows the popup and moves the focus into it when it is elsewhere.
    void open();
    /// Like open(), and bind this root-attached popup to its live ComboBox opener for Collapse.
    /// Dismiss takes the normal close callback path. Ordinary open() does not retain the binding.
    void openFor(const Element& opener);
    /// Hides the popup and reports it; nothing happens when it is hidden already.
    void close();
    [[nodiscard]] bool isOpen() const noexcept { return visible(); }
    /// Called after close() hid the popup (the owner returns the focus to its control).
    void setOnClose(Callback callback) { onClose_ = std::move(callback); }
    /// Called from onDetached (the owner drops its pointer).
    void setOnDetached(Callback callback) { onDetached_ = std::move(callback); }

    Size measure(const BoxConstraints& constraints) override;
    void layoutChildren() override;
    void paint(Painter& painter) override;
    bool onPointer(const PointerEvent& event) override;
    bool onKey(const KeyEvent& event) override;
    void onDetached() override;
    void describe(SemanticNode& node) const override;
    base::Status perform(const SemanticRequest& request) override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "Popup"; }

    static constexpr float kMargin = 16.0f; ///< around a centred panel
    static constexpr float kEdge = 4.0f;    ///< between an anchored panel and the box's edges
    static constexpr float kGap = 4.0f;     ///< between the anchor and the panel

private:
    void openWithOpener(const Element* opener);
    Panel* panel_;
    Size contentSize_{240.0f, 160.0f};
    std::optional<Rect> anchor_;
    bool scrim_ = false;
    Callback onClose_;
    Callback onDetached_;
};

} // namespace keel::ui
