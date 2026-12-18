#pragma once

#include <keel/ui/paint/color.hpp>

#include <array>
#include <cstdint>
#include <string_view>

// Colour vision (docs/VISUAL_SYSTEM.md §13): what a colour looks like to someone with one of the
// three dichromacies, so that a style can be seen as they see it and a state shown by hue alone can
// be found. Every model works in linear light, on sRGB's primaries:
//
// - protanopia and deuteranopia take Machado, Oliveira and Fernandes's matrices for dichromats
//   (IEEE TVCG 15(6), 2009, severity 1.0);
// - tritanopia takes Brettel, Viénot and Mollon's two half-planes (JOSA A 14(10), 1997): in cone
//   space, through the white and the 485 nm light on one side and the 660 nm light on the other.
//   Machado's authors call their own tritan model an approximation.
//
// Threads: any; values.

namespace keel::ui {

enum class ColorVision : std::uint8_t {
    Typical,      ///< three kinds of cone: colours as they are
    Protanopia,   ///< no long-wavelength cones: reds dark, and red and green alike
    Deuteranopia, ///< no middle-wavelength cones: red and green alike
    Tritanopia,   ///< no short-wavelength cones: blue and green alike, and yellow and violet
    Count
};
inline constexpr std::size_t kColorVisionCount = static_cast<std::size_t>(ColorVision::Count);

[[nodiscard]] std::string_view colorVisionName(ColorVision vision) noexcept;

/// How a vision turns a colour in linear light: one 3 × 3 matrix, or for tritanopia two, chosen by
/// the side of a plane through the neutral axis the colour lies on. Rows first. The renderer draws a
/// layer's colour-vision effect with these same numbers.
struct VisionTransform {
    std::array<float, 9> below{}; ///< where dot(side, rgb) < 0
    std::array<float, 9> above{}; ///< where dot(side, rgb) >= 0
    std::array<float, 3> side{};  ///< all zero for one matrix
};
/// Typical vision's is the identity.
[[nodiscard]] const VisionTransform& visionTransform(ColorVision vision) noexcept;

/// `color` as someone with `vision` sees it: sRGB in and out, alpha kept. What falls outside the
/// display's gamut in linear light is clipped, as a display clips it.
[[nodiscard]] Color seenWith(Color color, ColorVision vision) noexcept;

/// WCAG 2's relative luminance of an opaque `color` as someone with `vision` sees it.
[[nodiscard]] double luminanceSeenWith(Color color, ColorVision vision) noexcept;
/// The same for every colour vision at once, in ColorVision's order: the colour leaves sRGB once.
[[nodiscard]] std::array<double, kColorVisionCount> luminancesSeen(Color color) noexcept;

/// WCAG 2's contrast ratio between `foreground`, laid over `background` at its alpha as the
/// renderer blends, and `background`, as someone with `vision` sees the two. Typical vision gives
/// exactly what visual::contrast gives.
[[nodiscard]] double contrastSeenWith(Color foreground, Color background, ColorVision vision) noexcept;

/// The lowest of contrastSeenWith over every colour vision: how far apart two colours stand for the
/// eyes that see them closest. It is what Keel's readability rule holds (docs/VISUAL_SYSTEM.md §9).
[[nodiscard]] double leastContrastSeen(Color foreground, Color background) noexcept;

/// A colour in CIE 1976 L*a*b*, relative to sRGB's white.
struct Lab {
    double l = 0.0;
    double a = 0.0;
    double b = 0.0;
};
/// An opaque sRGB colour in L*a*b*: sRGB's white is L* 100 with no a* or b*.
[[nodiscard]] Lab labOf(Color color) noexcept;
/// How different two colours look: CIEDE2000's ΔE00 (CIE 142-2001, as Sharma, Wu and Dalal give it,
/// Color Research and Application 30(1), 2005). About 1 is just noticeable side by side; 10 is plainly
/// another colour.
[[nodiscard]] double colorDifference(const Lab& first, const Lab& second) noexcept;
/// How different two opaque colours look to someone with `vision`.
[[nodiscard]] double differenceSeenWith(Color first, Color second, ColorVision vision) noexcept;
/// The lowest of differenceSeenWith over every colour vision: how different two colours look to the
/// eyes that tell them apart least.
[[nodiscard]] double leastDifferenceSeen(Color first, Color second) noexcept;

} // namespace keel::ui
