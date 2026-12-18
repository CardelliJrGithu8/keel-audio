#pragma once

#include <cstdint>

// Animation helpers (docs/UI_DESIGN.md §9): easing curves and a tween driven by the scene's
// frame clock. Elements that animate register with the scene, receive tick() each frame and
// request paints for the parts that changed. Threads: Control (UI thread).

namespace keel::ui {

enum class Easing : std::uint8_t { Linear, EaseIn, EaseOut, EaseInOut, Overshoot };

/// Maps t in 0..1 through the curve.
[[nodiscard]] float ease(Easing easing, float t) noexcept;

/// A value moving from one target to another over a duration.
class Tween {
public:
    void start(float from, float to, double durationSeconds, Easing easing, double now) noexcept;
    /// Retargets from the current value, keeping the duration and easing.
    void retarget(float to, double now) noexcept;
    void jump(float value) noexcept;
    [[nodiscard]] float value(double now) const noexcept;
    [[nodiscard]] float target() const noexcept { return to_; }
    [[nodiscard]] bool active(double now) const noexcept { return running_ && now < end_; }
    [[nodiscard]] bool running() const noexcept { return running_; }
    /// Marks the tween finished once `now` has passed its end.
    void settle(double now) noexcept {
        if (running_ && now >= end_) {
            running_ = false;
        }
    }

private:
    float from_ = 0.0f;
    float to_ = 0.0f;
    double start_ = 0.0;
    double end_ = 0.0;
    Easing easing_ = Easing::EaseOut;
    bool running_ = false;
};

} // namespace keel::ui
