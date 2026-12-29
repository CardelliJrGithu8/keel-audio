#include <keel/ui/paint/color_vision.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace keel::ui {

namespace {

using Matrix = std::array<double, 9>; // rows first
using Vector = std::array<double, 3>;

constexpr double kPi = 3.14159265358979323846;

constexpr Matrix product(const Matrix& a, const Matrix& b) noexcept {
    Matrix m{};
    for (std::size_t r = 0; r < 3; ++r) {
        for (std::size_t c = 0; c < 3; ++c) {
            m[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c];
        }
    }
    return m;
}

constexpr Vector applied(const Matrix& m, const Vector& v) noexcept {
    return {m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2], m[6] * v[0] + m[7] * v[1] + m[8] * v[2]};
}

constexpr Matrix transposed(const Matrix& m) noexcept { return {m[0], m[3], m[6], m[1], m[4], m[7], m[2], m[5], m[8]}; }

constexpr Matrix inverse(const Matrix& m) noexcept {
    // The adjugate over the determinant.
    const double c00 = m[4] * m[8] - m[5] * m[7];
    const double c01 = m[5] * m[6] - m[3] * m[8];
    const double c02 = m[3] * m[7] - m[4] * m[6];
    const double c10 = m[2] * m[7] - m[1] * m[8];
    const double c11 = m[0] * m[8] - m[2] * m[6];
    const double c12 = m[1] * m[6] - m[0] * m[7];
    const double c20 = m[1] * m[5] - m[2] * m[4];
    const double c21 = m[2] * m[3] - m[0] * m[5];
    const double c22 = m[0] * m[4] - m[1] * m[3];
    const double det = m[0] * c00 + m[1] * c01 + m[2] * c02;
    return {c00 / det, c10 / det, c20 / det, c01 / det, c11 / det, c21 / det, c02 / det, c12 / det, c22 / det};
}

constexpr Vector cross(const Vector& a, const Vector& b) noexcept {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

constexpr double dot(const Vector& a, const Vector& b) noexcept { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

constexpr std::array<float, 9> narrowed(const Matrix& m) noexcept {
    std::array<float, 9> f{};
    for (std::size_t i = 0; i < 9; ++i) {
        f[i] = static_cast<float>(m[i]);
    }
    return f;
}

constexpr std::array<float, 3> narrowed(const Vector& v) noexcept {
    return {static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2])};
}

// ---- protanopia and deuteranopia: Machado, Oliveira and Fernandes (2009), severity 1.0 -----------

constexpr Matrix kProtanopia{0.152286, 1.052583, -0.204868, 0.114503, 0.786281, 0.099216, -0.003882, -0.048116, 1.051998};
constexpr Matrix kDeuteranopia{0.367322, 0.860646, -0.227968, 0.280085, 0.672501, 0.047413, -0.011820, 0.042940, 0.968881};

// ---- tritanopia: Brettel, Viénot and Mollon (1997) ----------------------------------------------

// Linear sRGB to CIE XYZ: sRGB's primaries and its D65 white (IEC 61966-2-1).
constexpr Matrix kXyzFromRgb{0.4124564, 0.3575761, 0.1804375, 0.2126729, 0.7151522, 0.0721750, 0.0193339, 0.1191920, 0.9503041};
// XYZ to the cones' excitations: Hunt, Pointer and Estévez's matrix, normalised to the equal-energy
// white. Its S row is Z.
constexpr Matrix kLmsFromXyz{0.38971, 0.68898, -0.07868, -0.22981, 1.18340, 0.04641, 0.0, 0.0, 1.0};
// The two lights a tritanope sees as everyone does, by the CIE 1931 2° colour-matching functions
// (CIE 018:2019): their directions are all the half-planes need.
constexpr Vector kXyz485{0.05795001, 0.1693, 0.6162};
constexpr Vector kXyz660{0.1649, 0.061, 0.0};

constexpr Matrix kLmsFromRgb = product(kLmsFromXyz, kXyzFromRgb);
constexpr Matrix kRgbFromLms = inverse(kLmsFromRgb);
// The neutral axis is the display's white, so that every grey stays the grey it is.
constexpr Vector kWhite = applied(kLmsFromRgb, {1.0, 1.0, 1.0});
constexpr Vector kAnchor485 = applied(kLmsFromXyz, kXyz485);
constexpr Vector kAnchor660 = applied(kLmsFromXyz, kXyz660);

/// What a tritanope sees of a colour on `anchor`'s side, in linear RGB: its L and M kept, and its S
/// replaced by where the plane through the origin, the white and the anchor puts it.
constexpr Matrix tritanHalf(const Vector& anchor) noexcept {
    const Vector n = cross(kWhite, anchor);
    const Matrix keep{1.0, 0.0, 0.0, 0.0, 1.0, 0.0, -n[0] / n[2], -n[1] / n[2], 0.0};
    return product(kRgbFromLms, product(keep, kLmsFromRgb));
}

// The plane through the neutral axis and the S axis divides the two halves.
constexpr Vector kTritanSideLms = cross(kWhite, {0.0, 0.0, 1.0});
static_assert(dot(kTritanSideLms, kAnchor485) < 0.0 && dot(kTritanSideLms, kAnchor660) > 0.0,
              "the 485 nm light must lie below the dividing plane and the 660 nm light above it");

constexpr VisionTransform kTransforms[kColorVisionCount] = {
    {narrowed(Matrix{1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}), narrowed(Matrix{1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}), {}},
    {narrowed(kProtanopia), narrowed(kProtanopia), {}},
    {narrowed(kDeuteranopia), narrowed(kDeuteranopia), {}},
    {narrowed(tritanHalf(kAnchor485)), narrowed(tritanHalf(kAnchor660)), narrowed(applied(transposed(kLmsFromRgb), kTritanSideLms))},
};

double decoded(double v) noexcept { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); }

float encoded(double v) noexcept {
    return static_cast<float>(v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055);
}

/// A colour in linear light as `transform` turns it, clipped to the display's gamut.
Vector turned(const VisionTransform& transform, const Vector& rgb) noexcept {
    const double side = transform.side[0] * rgb[0] + transform.side[1] * rgb[1] + transform.side[2] * rgb[2];
    const std::array<float, 9>& m = side < 0.0 ? transform.below : transform.above;
    Vector out{};
    for (std::size_t r = 0; r < 3; ++r) {
        out[r] = std::clamp(m[r * 3] * rgb[0] + m[r * 3 + 1] * rgb[1] + m[r * 3 + 2] * rgb[2], 0.0, 1.0);
    }
    return out;
}

bool alters(ColorVision vision) noexcept { return vision != ColorVision::Typical && vision < ColorVision::Count; }

} // namespace

std::string_view colorVisionName(ColorVision vision) noexcept {
    switch (vision) {
    case ColorVision::Typical:
        return "typical";
    case ColorVision::Protanopia:
        return "protanopia";
    case ColorVision::Deuteranopia:
        return "deuteranopia";
    case ColorVision::Tritanopia:
        return "tritanopia";
    case ColorVision::Count:
        break;
    }
    return "typical";
}

const VisionTransform& visionTransform(ColorVision vision) noexcept {
    return kTransforms[alters(vision) ? static_cast<std::size_t>(vision) : 0];
}

Color seenWith(Color color, ColorVision vision) noexcept {
    if (!alters(vision)) {
        return color;
    }
    const Vector out = turned(visionTransform(vision), {decoded(color.r), decoded(color.g), decoded(color.b)});
    return {encoded(out[0]), encoded(out[1]), encoded(out[2]), color.a};
}

double luminanceSeenWith(Color color, ColorVision vision) noexcept {
    // The same arithmetic as visual::contrast, so that typical vision gives what it gives.
    Vector rgb{decoded(color.r), decoded(color.g), decoded(color.b)};
    if (alters(vision)) {
        rgb = turned(visionTransform(vision), rgb);
    }
    return 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2];
}

double contrastSeenWith(Color foreground, Color background, ColorVision vision) noexcept {
    foreground = Color::lerp(background, foreground, foreground.a);
    const double a = luminanceSeenWith(foreground, vision);
    const double b = luminanceSeenWith(background, vision);
    return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}

std::array<double, kColorVisionCount> luminancesSeen(Color color) noexcept {
    // The colour leaves sRGB once, and every vision reads the same linear light.
    const Vector rgb{decoded(color.r), decoded(color.g), decoded(color.b)};
    const auto luminance = [](const Vector& v) { return 0.2126 * v[0] + 0.7152 * v[1] + 0.0722 * v[2]; };
    std::array<double, kColorVisionCount> out{};
    out[0] = luminance(rgb);
    for (std::size_t v = 1; v < kColorVisionCount; ++v) {
        out[v] = luminance(turned(kTransforms[v], rgb));
    }
    return out;
}

Lab labOf(Color color) noexcept {
    // XYZ relative to sRGB's own white (the rows of its matrix summed), so white is exactly L* 100.
    const Vector xyz = applied(kXyzFromRgb, {decoded(color.r), decoded(color.g), decoded(color.b)});
    const Vector white = applied(kXyzFromRgb, {1.0, 1.0, 1.0});
    const auto f = [](double t) {
        constexpr double kDelta = 6.0 / 29.0;
        return t > kDelta * kDelta * kDelta ? std::cbrt(t) : t / (3.0 * kDelta * kDelta) + 4.0 / 29.0;
    };
    const double fx = f(xyz[0] / white[0]);
    const double fy = f(xyz[1] / white[1]);
    const double fz = f(xyz[2] / white[2]);
    return {116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz)};
}

double colorDifference(const Lab& first, const Lab& second) noexcept {
    constexpr double kTo = kPi / 180.0;
    const auto degrees = [](double y, double x) {
        if (x == 0.0 && y == 0.0) {
            return 0.0;
        }
        const double h = std::atan2(y, x) / kTo;
        return h < 0.0 ? h + 360.0 : h;
    };
    const double pow7of25 = 6103515625.0; // 25^7
    const double c1 = std::hypot(first.a, first.b);
    const double c2 = std::hypot(second.a, second.b);
    const double cMean = 0.5 * (c1 + c2);
    const double cMean7 = std::pow(cMean, 7.0);
    const double g = 0.5 * (1.0 - std::sqrt(cMean7 / (cMean7 + pow7of25)));
    const double a1 = (1.0 + g) * first.a;
    const double a2 = (1.0 + g) * second.a;
    const double cp1 = std::hypot(a1, first.b);
    const double cp2 = std::hypot(a2, second.b);
    const double h1 = degrees(first.b, a1);
    const double h2 = degrees(second.b, a2);
    const double dL = second.l - first.l;
    const double dC = cp2 - cp1;
    double dh = 0.0;
    if (cp1 * cp2 != 0.0) {
        dh = h2 - h1;
        if (dh > 180.0) {
            dh -= 360.0;
        } else if (dh < -180.0) {
            dh += 360.0;
        }
    }
    const double dH = 2.0 * std::sqrt(cp1 * cp2) * std::sin(0.5 * dh * kTo);
    const double lMean = 0.5 * (first.l + second.l);
    const double cpMean = 0.5 * (cp1 + cp2);
    double hMean = h1 + h2;
    if (cp1 * cp2 != 0.0) {
        if (std::abs(h1 - h2) <= 180.0) {
            hMean = 0.5 * (h1 + h2);
        } else {
            hMean = h1 + h2 < 360.0 ? 0.5 * (h1 + h2 + 360.0) : 0.5 * (h1 + h2 - 360.0);
        }
    }
    const double t = 1.0 - 0.17 * std::cos((hMean - 30.0) * kTo) + 0.24 * std::cos(2.0 * hMean * kTo) +
                     0.32 * std::cos((3.0 * hMean + 6.0) * kTo) - 0.20 * std::cos((4.0 * hMean - 63.0) * kTo);
    const double dTheta = 30.0 * std::exp(-((hMean - 275.0) / 25.0) * ((hMean - 275.0) / 25.0));
    const double cpMean7 = std::pow(cpMean, 7.0);
    const double rc = 2.0 * std::sqrt(cpMean7 / (cpMean7 + pow7of25));
    const double l50 = (lMean - 50.0) * (lMean - 50.0);
    const double sl = 1.0 + 0.015 * l50 / std::sqrt(20.0 + l50);
    const double sc = 1.0 + 0.045 * cpMean;
    const double sh = 1.0 + 0.015 * cpMean * t;
    const double rt = -std::sin(2.0 * dTheta * kTo) * rc;
    const double x = dL / sl;
    const double y = dC / sc;
    const double z = dH / sh;
    return std::sqrt(x * x + y * y + z * z + rt * y * z);
}

double differenceSeenWith(Color first, Color second, ColorVision vision) noexcept {
    return colorDifference(labOf(seenWith(first, vision)), labOf(seenWith(second, vision)));
}

double leastDifferenceSeen(Color first, Color second) noexcept {
    double least = std::numeric_limits<double>::max();
    for (std::size_t v = 0; v < kColorVisionCount; ++v) {
        least = std::min(least, differenceSeenWith(first, second, static_cast<ColorVision>(v)));
    }
    return least;
}

double leastContrastSeen(Color foreground, Color background) noexcept {
    foreground = Color::lerp(background, foreground, foreground.a);
    const std::array<double, kColorVisionCount> f = luminancesSeen(foreground);
    const std::array<double, kColorVisionCount> b = luminancesSeen(background);
    double least = std::numeric_limits<double>::max();
    for (std::size_t v = 0; v < kColorVisionCount; ++v) {
        least = std::min(least, (std::max(f[v], b[v]) + 0.05) / (std::min(f[v], b[v]) + 0.05));
    }
    return least;
}

} // namespace keel::ui
