#pragma once

#include <keel/processor/control_bridge.hpp>
#include <keel/processor/testing/gain_model.hpp>

#include <cstdint>

// A GainModel with Control work of its own (Model::serviceControl): every tick moves its gain to the
// value a test asked for, inside one gesture it opens on the first tick and closes on request, as
// Virtual Theremin's camera moves its hands with no editor open (its KEEL_AUDIT.md §5.5). Adapter
// tests drive their format's tick and look for the edit at the host.

namespace keel::processor::testing {

class ControlTickModel : public GainModel {
public:
    using GainModel::GainModel;

    /// Control role, with the instance's control mutex held (Instance::serviceControl).
    void serviceControl(ControlBridge& bridge) {
        ++ticks_;
        bridge_ = &bridge;
        const std::uint32_t gain = table().indexOf(kGainId).value_or(0);
        if (release_) {
            release_ = false;
            if (bridge.gestureActive(gain)) {
                bridge.endGesture(gain);
            }
            return;
        }
        if (!bridge.gestureActive(gain)) {
            bridge.beginGesture(gain);
        }
        bridge.set(gain, target_);
    }

    /// The gain the next tick sets.
    void moveTo(float gain) noexcept { target_ = gain; }
    /// The next tick ends the gesture instead of moving.
    void letGo() noexcept { release_ = true; }

    [[nodiscard]] std::uint32_t ticks() const noexcept { return ticks_; }
    /// The bridge the last tick was given: the instance's own.
    [[nodiscard]] const ControlBridge* bridge() const noexcept { return bridge_; }

private:
    std::uint32_t ticks_ = 0;
    float target_ = 0.5f;
    bool release_ = false;
    const ControlBridge* bridge_ = nullptr;
};

static_assert(ControlServicingModel<ControlTickModel>);
static_assert(!ControlServicingModel<GainModel>);

} // namespace keel::processor::testing
