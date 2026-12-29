#include <keel/ui/bind/editor_sizing.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>

namespace keel::ui {
namespace {

constexpr float kLowestZoom = 0.1f;
constexpr float kHighestZoom = 8.0f;
/// Absorbs the rounding in a product of floats that is meant to land on a whole number of pixels.
constexpr double kSlack = 1.0e-4;

[[nodiscard]] bool usable(float value) noexcept { return std::isfinite(value) && value > 0.0f; }

[[nodiscard]] double scaleOf(float scale) noexcept { return usable(scale) ? static_cast<double>(scale) : 1.0; }

[[nodiscard]] std::uint32_t clampPixels(double value) noexcept {
    if (!(value >= 1.0)) { // NaN included
        return 1u;
    }
    if (value >= static_cast<double>(EditorSizing::kMaximumPixels)) {
        return EditorSizing::kMaximumPixels;
    }
    return static_cast<std::uint32_t>(value);
}

[[nodiscard]] std::uint32_t roundPixels(double value) noexcept { return clampPixels(std::floor(value + 0.5)); }
[[nodiscard]] std::uint32_t ceilPixels(double value) noexcept { return clampPixels(std::ceil(value - kSlack)); }
[[nodiscard]] std::uint32_t floorPixels(double value) noexcept { return clampPixels(std::floor(value + kSlack)); }

} // namespace

EditorSizing::EditorSizing() noexcept : EditorSizing(SizePolicy{}, Size{1.0f, 1.0f}) {}

EditorSizing::EditorSizing(const SizePolicy& policy, Size preferred) noexcept : policy_(policy) {
    preferred_ = {usable(preferred.width) ? preferred.width : 1.0f, usable(preferred.height) ? preferred.height : 1.0f};
    minimum_ = {usable(policy.minimum.width) ? policy.minimum.width : preferred_.width,
                usable(policy.minimum.height) ? policy.minimum.height : preferred_.height};
    maximum_ = {usable(policy.maximum.width) ? std::max(policy.maximum.width, minimum_.width) : 0.0f,
                usable(policy.maximum.height) ? std::max(policy.maximum.height, minimum_.height) : 0.0f};
    const float lowest = std::clamp(usable(policy.minimumZoom) ? policy.minimumZoom : 1.0f, kLowestZoom, kHighestZoom);
    const float highest = std::clamp(usable(policy.maximumZoom) ? policy.maximumZoom : 1.0f, kLowestZoom, kHighestZoom);
    minimumZoom_ = lowest;
    maximumZoom_ = std::max(lowest, highest);
}

bool EditorSizing::proportionalPolicy() const noexcept {
    return policy_.resizing == Resizing::Zoom || (policy_.resizing == Resizing::Reflow && policy_.keepAspectRatio);
}

Size EditorSizing::minimumClient() const noexcept {
    switch (policy_.resizing) {
    case Resizing::Fixed:
        return preferred_;
    case Resizing::Reflow:
        return minimum_;
    case Resizing::Zoom:
        return {preferred_.width * minimumZoom_, preferred_.height * minimumZoom_};
    }
    return preferred_;
}

Size EditorSizing::maximumClient() const noexcept {
    switch (policy_.resizing) {
    case Resizing::Fixed:
        return preferred_;
    case Resizing::Reflow:
        return maximum_;
    case Resizing::Zoom:
        return {preferred_.width * maximumZoom_, preferred_.height * maximumZoom_};
    }
    return preferred_;
}

bool EditorSizing::keepsAspectRatio() const noexcept { return proportionalPolicy(); }

PixelSize EditorSizing::aspectRatio() const noexcept {
    const std::uint32_t width = roundPixels(preferred_.width);
    const std::uint32_t height = roundPixels(preferred_.height);
    const std::uint32_t divisor = std::gcd(width, height);
    return {width / divisor, height / divisor};
}

std::uint32_t EditorSizing::heightFor(std::uint32_t width) const noexcept {
    return roundPixels(static_cast<double>(width) * static_cast<double>(preferred_.height) / static_cast<double>(preferred_.width));
}

EditorSizing::WidthRange EditorSizing::widths(double scale) const noexcept {
    const double ratio = static_cast<double>(preferred_.height) / static_cast<double>(preferred_.width);
    std::uint32_t lowest = 1u;
    std::uint32_t highest = kMaximumPixels;
    if (policy_.resizing == Resizing::Zoom) {
        lowest = ceilPixels(preferred_.width * scale * minimumZoom_);
        highest = floorPixels(preferred_.width * scale * maximumZoom_);
    } else {
        lowest = std::max(ceilPixels(minimum_.width * scale), ceilPixels(minimum_.height * scale / ratio));
        if (maximum_.width > 0.0f) {
            highest = std::min(highest, floorPixels(maximum_.width * scale));
        }
        if (maximum_.height > 0.0f) {
            highest = std::min(highest, floorPixels(maximum_.height * scale / ratio));
        }
    }
    // A height past the window limit caps the width too, and that cap wins over every other limit.
    std::uint32_t cap = floorPixels(static_cast<double>(kMaximumPixels) / ratio);
    while (cap > 1u && heightFor(cap) > kMaximumPixels) {
        --cap;
    }
    highest = std::min(highest, cap);
    lowest = std::min(lowest, cap);
    highest = std::max(highest, lowest);
    return {lowest, highest};
}

PixelSize EditorSizing::proportional(std::uint32_t width, WidthRange range) const noexcept {
    width = std::clamp(width, range.lowest, range.highest);
    return {width, heightFor(width)};
}

PixelSize EditorSizing::fit(PixelSize proposal, float scale) const noexcept {
    const double s = scaleOf(scale);
    if (policy_.resizing == Resizing::Fixed) {
        return {roundPixels(preferred_.width * s), roundPixels(preferred_.height * s)};
    }
    if (!proportionalPolicy()) {
        const std::uint32_t lowestWidth = ceilPixels(minimum_.width * s);
        const std::uint32_t lowestHeight = ceilPixels(minimum_.height * s);
        const std::uint32_t highestWidth = maximum_.width > 0.0f ? std::max(lowestWidth, floorPixels(maximum_.width * s)) : kMaximumPixels;
        const std::uint32_t highestHeight = maximum_.height > 0.0f ? std::max(lowestHeight, floorPixels(maximum_.height * s)) : kMaximumPixels;
        return {std::clamp(proposal.width, lowestWidth, highestWidth), std::clamp(proposal.height, lowestHeight, highestHeight)};
    }
    // The widest width whose height still fits the proposal. The division lands on the answer or one
    // past it; the loop steps back over the rounding.
    const double ratio = static_cast<double>(preferred_.height) / static_cast<double>(preferred_.width);
    const double byHeight = (static_cast<double>(proposal.height) + 0.5) / ratio + kSlack;
    std::uint32_t width = std::min(std::max(proposal.width, 1u), clampPixels(std::floor(byHeight)));
    while (width > 1u && heightFor(width) > proposal.height) {
        --width;
    }
    return proportional(width, widths(s));
}

PixelSize EditorSizing::pixels(const EditorGeometry& geometry, float scale) const noexcept {
    const double s = scaleOf(scale);
    switch (policy_.resizing) {
    case Resizing::Fixed:
        return fit({}, scale);
    case Resizing::Reflow:
        if (!policy_.keepAspectRatio) {
            return fit({roundPixels(geometry.layout.width * s), roundPixels(geometry.layout.height * s)}, scale);
        }
        return proportional(roundPixels(geometry.layout.width * s), widths(s));
    case Resizing::Zoom:
        return proportional(roundPixels(preferred_.width * (usable(geometry.zoom) ? geometry.zoom : 1.0f) * s), widths(s));
    }
    return fit({}, scale);
}

EditorGeometry EditorSizing::geometry(PixelSize fitted, float scale) const noexcept {
    const double s = scaleOf(scale);
    switch (policy_.resizing) {
    case Resizing::Fixed:
        return {preferred_, 1.0f};
    case Resizing::Reflow:
        return {{static_cast<float>(fitted.width / s), static_cast<float>(fitted.height / s)}, 1.0f};
    case Resizing::Zoom:
        return {preferred_, static_cast<float>(fitted.width / (static_cast<double>(preferred_.width) * s))};
    }
    return {preferred_, 1.0f};
}

EditorGeometry EditorSizing::restore(const EditorGeometry& stored) const noexcept {
    switch (policy_.resizing) {
    case Resizing::Fixed:
        return {preferred_, 1.0f};
    case Resizing::Reflow: {
        if (!usable(stored.layout.width) || !usable(stored.layout.height)) {
            return geometry(pixels({preferred_, 1.0f}, 1.0f), 1.0f);
        }
        // What the person saw was the layout magnified. A geometry this policy stored has a zoom of 1;
        // one stored under Zoom, by a product that has since moved to Reflow, has its own, and
        // dropping it would reopen the window at the unzoomed layout (Spectral Scrambler: 960 x 948
        // on an 800-dip screen, 2026-09-25). A zoom that is not a number is taken as 1, and one past
        // what any policy produces is held to that range.
        const float zoom = usable(stored.zoom) ? std::clamp(stored.zoom, kLowestZoom, kHighestZoom) : 1.0f;
        const Size seen{stored.layout.width * zoom, stored.layout.height * zoom};
        // At one pixel per device-independent pixel, so a stored layout keeps its whole-number size.
        return geometry(pixels({seen, 1.0f}, 1.0f), 1.0f);
    }
    case Resizing::Zoom:
        return {preferred_, std::clamp(usable(stored.zoom) ? stored.zoom : 1.0f, minimumZoom_, maximumZoom_)};
    }
    return {preferred_, 1.0f};
}

EditorGeometry EditorSizing::opening(const EditorGeometry& stored, PixelSize room, float scale) const noexcept {
    const EditorGeometry restored = restore(stored);
    if (!resizable() || recorded(stored) || room.width == 0u || room.height == 0u) {
        return restored;
    }
    const PixelSize wanted = pixels(restored, scale);
    if (wanted.width <= room.width && wanted.height <= room.height) {
        return restored; // as it was, not a geometry recomputed from its pixels
    }
    // The largest allowed size within both the room and the preferred size; fit() holds it to the
    // policy, so a room below the smallest size gives the smallest.
    const PixelSize within{std::min(wanted.width, room.width), std::min(wanted.height, room.height)};
    return geometry(fit(within, scale), scale);
}

bool EditorSizing::recorded(const EditorGeometry& stored) noexcept { return usable(stored.layout.width) && usable(stored.layout.height); }

PixelSize EditorSizing::room(PixelSize workArea, float scale) noexcept {
    if (workArea.width == 0u || workArea.height == 0u) {
        return {};
    }
    const double s = scaleOf(scale);
    // The frame in whole pixels, rounded up: a host's frame never takes part of a pixel.
    const auto less = [](std::uint32_t area, double frame) noexcept {
        const double left = static_cast<double>(area) - std::ceil(frame - kSlack);
        return left >= 1.0 ? static_cast<std::uint32_t>(left) : 1u;
    };
    return {less(workArea.width, static_cast<double>(kHostFrame.width) * s), less(workArea.height, static_cast<double>(kHostFrame.height) * s)};
}

Size EditorSizing::client(const EditorGeometry& geometry) noexcept {
    return {geometry.layout.width * geometry.zoom, geometry.layout.height * geometry.zoom};
}

} // namespace keel::ui
