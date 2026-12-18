#include <keel/ui/core/animation.hpp>

#include <algorithm>
#include <cmath>

namespace keel::ui {

float ease(Easing easing, float t) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    switch (easing) {
    case Easing::Linear:
        return t;
    case Easing::EaseIn:
        return t * t * t;
    case Easing::EaseOut: {
        const float u = 1.0f - t;
        return 1.0f - u * u * u;
    }
    case Easing::EaseInOut:
        return t < 0.5f ? 4.0f * t * t * t : 1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) * 0.5f;
    case Easing::Overshoot: {
        const float c1 = 1.70158f;
        const float c3 = c1 + 1.0f;
        const float u = t - 1.0f;
        return 1.0f + c3 * u * u * u + c1 * u * u;
    }
    }
    return t;
}

void Tween::start(float from, float to, double durationSeconds, Easing easing, double now) noexcept {
    from_ = from;
    to_ = to;
    start_ = now;
    end_ = now + std::max(durationSeconds, 0.0);
    easing_ = easing;
    running_ = end_ > start_;
    if (!running_) {
        from_ = to;
    }
}

void Tween::retarget(float to, double now) noexcept {
    const double duration = end_ - start_;
    start(value(now), to, duration, easing_, now);
}

void Tween::jump(float value) noexcept {
    from_ = to_ = value;
    running_ = false;
}

float Tween::value(double now) const noexcept {
    if (!running_ || now >= end_) {
        return to_;
    }
    if (now <= start_) {
        return from_;
    }
    const float t = static_cast<float>((now - start_) / (end_ - start_));
    return from_ + (to_ - from_) * ease(easing_, t);
}

} // namespace keel::ui
