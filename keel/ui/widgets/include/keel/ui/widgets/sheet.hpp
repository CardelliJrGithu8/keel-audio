#pragma once

#include <keel/ui/widgets/popup.hpp>

#include <string_view>

// A modal sheet (docs/UI_DESIGN.md §11): a popup with the theme's scrim over its parent and one
// panel centred in it. The owner builds its content inside content(), opens and closes it; a press
// on the scrim or Escape closes it too. Threads: Control (UI thread).

namespace keel::ui {

class Sheet final : public Popup {
public:
    Sheet();
    void describe(SemanticNode& node) const override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "Sheet"; }
};

} // namespace keel::ui
