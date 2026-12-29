#pragma once

#include <algorithm>
#include <cstdint>

// Colours for the Surface ring: sRGB components in 0..1 with straight (non-premultiplied)
// alpha, the form theme files and designers use. Blending happens in the same space
// (docs/UI_DESIGN.md §2); premultiplication is done where a pixel is produced. Threads: any.

namespace keel::ui {

struct Color {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 1.0f;

    constexpr Color() noexcept = default;
    constexpr Color(float red, float green, float blue, float alpha = 1.0f) noexcept
        : r(red), g(green), b(blue), a(alpha) {}
    friend constexpr bool operator==(const Color&, const Color&) noexcept = default;

    [[nodiscard]] static constexpr Color rgba8(std::uint8_t red, std::uint8_t green, std::uint8_t blue,
                                               std::uint8_t alpha = 255) noexcept {
        constexpr float k = 1.0f / 255.0f;
        return {static_cast<float>(red) * k, static_cast<float>(green) * k, static_cast<float>(blue) * k,
                static_cast<float>(alpha) * k};
    }
    /// 0xRRGGBBAA.
    [[nodiscard]] static constexpr Color hex(std::uint32_t rgba) noexcept {
        return rgba8(static_cast<std::uint8_t>(rgba >> 24), static_cast<std::uint8_t>(rgba >> 16),
                     static_cast<std::uint8_t>(rgba >> 8), static_cast<std::uint8_t>(rgba));
    }
    /// 0xRRGGBB with an explicit alpha.
    [[nodiscard]] static constexpr Color hexRgb(std::uint32_t rgb, float alpha = 1.0f) noexcept {
        Color c = rgba8(static_cast<std::uint8_t>(rgb >> 16), static_cast<std::uint8_t>(rgb >> 8),
                        static_cast<std::uint8_t>(rgb));
        c.a = alpha;
        return c;
    }
    [[nodiscard]] static constexpr Color gray(float level, float alpha = 1.0f) noexcept { return {level, level, level, alpha}; }
    [[nodiscard]] static constexpr Color transparent() noexcept { return {0.0f, 0.0f, 0.0f, 0.0f}; }
    [[nodiscard]] static constexpr Color black() noexcept { return {0.0f, 0.0f, 0.0f, 1.0f}; }
    [[nodiscard]] static constexpr Color white() noexcept { return {1.0f, 1.0f, 1.0f, 1.0f}; }

    [[nodiscard]] constexpr Color withAlpha(float alpha) const noexcept { return {r, g, b, alpha}; }
    [[nodiscard]] constexpr Color scaledAlpha(float factor) const noexcept { return {r, g, b, a * factor}; }
    [[nodiscard]] constexpr Color premultiplied() const noexcept { return {r * a, g * a, b * a, a}; }
    [[nodiscard]] constexpr bool isOpaque() const noexcept { return a >= 1.0f; }
    [[nodiscard]] constexpr bool isTransparent() const noexcept { return a <= 0.0f; }
    [[nodiscard]] constexpr Color clamped() const noexcept {
        return {std::clamp(r, 0.0f, 1.0f), std::clamp(g, 0.0f, 1.0f), std::clamp(b, 0.0f, 1.0f), std::clamp(a, 0.0f, 1.0f)};
    }
    [[nodiscard]] static constexpr Color lerp(const Color& x, const Color& y, float t) noexcept {
        return {x.r + (y.r - x.r) * t, x.g + (y.g - x.g) * t, x.b + (y.b - x.b) * t, x.a + (y.a - x.a) * t};
    }
    /// Packs to 8-bit RGBA (straight alpha), rounding to nearest.
    [[nodiscard]] constexpr std::uint32_t toRgba8() const noexcept {
        const auto q = [](float v) constexpr {
            return static_cast<std::uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
        };
        return (q(r) << 24) | (q(g) << 16) | (q(b) << 8) | q(a);
    }
};

} // namespace keel::ui
