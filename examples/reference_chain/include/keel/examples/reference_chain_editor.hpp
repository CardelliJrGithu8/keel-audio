#pragma once

#include <keel/ui/bind/binding.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/meter.hpp>

// The reference chain's editor (ROADMAP M6d): a title, six knobs bound to the chain's
// parameters through the ControlBridge, a bypass toggle for the framework's bypass parameter,
// and an output meter fed from the instance's Feeds. Product code: it knows widgets and the
// binding module, nothing about hosts or windows. Threads: Control (UI thread).

namespace keel::examples {

class ReferenceChainEditor final : public ui::Editor {
public:
    using ui::Editor::Editor;
    void build() override;

    [[nodiscard]] ui::Meter* meter() const noexcept { return meter_; }
    [[nodiscard]] ui::Knob* knob(std::size_t index) const noexcept { return index < 6 ? knobs_[index] : nullptr; }

private:
    ui::Knob* knobs_[6] = {};
    ui::Meter* meter_ = nullptr;
};

} // namespace keel::examples
