#pragma once

#include <keel/presets/library.hpp>
#include <keel/ui/bind/binding.hpp>
#include <keel/ui/bind/history_bar.hpp>
#include <keel/ui/bind/matrix_panel.hpp>
#include <keel/ui/bind/preset_bar.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/dropdown.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/meter.hpp>

#include <cstddef>
#include <span>
#include <optional>
#include <vector>

// The poly synth's editor (docs/MODULATION.md §5, docs/PRESETS.md): a title, the preset bar over
// the embedded factory presets (examples/poly_synth/presets) and the user's directory, a bypass
// toggle, one panel of knobs per parameter group, and an output meter fed from the instance's
// Feeds. Product code: widgets and the binding module, nothing about hosts or windows.
// Threads: Control (UI thread).

namespace keel::examples {

class PolySynthEditor final : public ui::Editor {
public:
    using ui::Editor::Editor;
    void build() override;

    [[nodiscard]] ui::PresetBar* presetBar() const noexcept { return presets_; }
    [[nodiscard]] ui::HistoryBar* historyBar() const noexcept { return historyBar_; }
    [[nodiscard]] ui::Meter* meter() const noexcept { return meter_; }
    /// The modulation matrix panel over the synth's matrix (M30).
    [[nodiscard]] ui::MatrixPanel* matrixPanel() const noexcept { return matrix_; }
    [[nodiscard]] std::size_t knobCount() const noexcept { return knobs_.size(); }
    [[nodiscard]] ui::Knob* knob(std::size_t index) const noexcept { return index < knobs_.size() ? knobs_[index] : nullptr; }
    /// The dropdowns of the enumerated parameters (the waveform), in table order.
    [[nodiscard]] std::size_t dropdownCount() const noexcept { return dropdowns_.size(); }
    [[nodiscard]] ui::Dropdown* dropdown(std::size_t index) const noexcept { return index < dropdowns_.size() ? dropdowns_[index] : nullptr; }

private:
    std::vector<ui::Knob*> knobs_;
    std::vector<ui::Dropdown*> dropdowns_;
    ui::PresetBar* presets_ = nullptr;
    ui::HistoryBar* historyBar_ = nullptr;
    ui::Meter* meter_ = nullptr;
    std::optional<mod::MatrixSurface> surface_; ///< the matrix's editing facet, built in build()
    ui::MatrixPanel* matrix_ = nullptr;
};

} // namespace keel::examples
