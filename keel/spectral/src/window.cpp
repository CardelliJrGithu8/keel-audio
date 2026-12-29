#include <keel/spectral/window.hpp>

#include <cmath>
#include <numbers>

namespace keel::spectral {

const char* windowShapeName(WindowShape shape) noexcept {
    switch (shape) {
    case WindowShape::Rectangular:
        return "rectangular";
    case WindowShape::Hann:
        return "hann";
    case WindowShape::Hamming:
        return "hamming";
    case WindowShape::Blackman:
        return "blackman";
    case WindowShape::BlackmanHarris:
        return "blackman-harris";
    case WindowShape::Sine:
        return "sine";
    }
    return "?";
}

void fillWindow(WindowShape shape, std::span<float> out) noexcept {
    const std::size_t n = out.size();
    if (n == 0) {
        return;
    }
    for (std::size_t i = 0; i < n; ++i) {
        const double x = 2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(n);
        double w = 1.0;
        switch (shape) {
        case WindowShape::Rectangular:
            w = 1.0;
            break;
        case WindowShape::Hann:
            w = 0.5 - 0.5 * std::cos(x);
            break;
        case WindowShape::Hamming:
            w = 0.54 - 0.46 * std::cos(x);
            break;
        case WindowShape::Blackman:
            w = 0.42 - 0.5 * std::cos(x) + 0.08 * std::cos(2.0 * x);
            break;
        case WindowShape::BlackmanHarris:
            w = 0.35875 - 0.48829 * std::cos(x) + 0.14128 * std::cos(2.0 * x) - 0.01168 * std::cos(3.0 * x);
            break;
        case WindowShape::Sine:
            w = std::sin(0.5 * x);
            break;
        }
        out[i] = static_cast<float>(w);
    }
}

} // namespace keel::spectral
