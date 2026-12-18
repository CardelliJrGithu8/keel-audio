// Colour vision (docs/VISUAL_SYSTEM.md §13): the models' structure, checked from their published
// definitions rather than from any one output. Every grey stays itself; typical vision changes
// nothing; a dichromat's colours all lie in one plane through black and white (two half-planes for
// tritanopia, through the 485 and 660 nm lights), so each confusion line folds into one colour; a
// tritanope keeps the long- and middle-wavelength cones' signals; a protanope loses the light of red.

#include <keel/testing/test.hpp>
#include <keel/ui/paint/color_vision.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>

using namespace keel;
using namespace keel::ui;

namespace {

using Vector = std::array<double, 3>;
using Matrix = std::array<double, 9>;

constexpr std::array<ColorVision, 3> kDichromacies{ColorVision::Protanopia, ColorVision::Deuteranopia, ColorVision::Tritanopia};

double decode(double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); }
double encode(double v) { return v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055; }

Color fromLinear(const Vector& v) {
    return {static_cast<float>(encode(v[0])), static_cast<float>(encode(v[1])), static_cast<float>(encode(v[2])), 1.0f};
}
Vector toLinear(Color c) { return {decode(c.r), decode(c.g), decode(c.b)}; }

Vector times(const Matrix& m, const Vector& v) {
    return {m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2], m[6] * v[0] + m[7] * v[1] + m[8] * v[2]};
}
Matrix widen(const std::array<float, 9>& m) {
    Matrix w{};
    for (std::size_t i = 0; i < 9; ++i) {
        w[i] = m[i];
    }
    return w;
}
Vector cross(const Vector& a, const Vector& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
double dot(const Vector& a, const Vector& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
double length(const Vector& v) { return std::sqrt(dot(v, v)); }

// The published matrices the tritan model is built from, written out again here: XYZ to linear
// sRGB (the inverse of sRGB's own, IEC 61966-2-1) and Hunt-Pointer-Estévez's XYZ to LMS.
constexpr Matrix kRgbFromXyz{3.2404542, -1.5371385, -0.4985314, -0.9692660, 1.8760108, 0.0415560, 0.0556434, -0.2040259, 1.0572252};
constexpr Matrix kLmsFromXyz{0.38971, 0.68898, -0.07868, -0.22981, 1.18340, 0.04641, 0.0, 0.0, 1.0};
constexpr Matrix kXyzFromRgb{0.4124564, 0.3575761, 0.1804375, 0.2126729, 0.7151522, 0.0721750, 0.0193339, 0.1191920, 0.9503041};

Vector lms(const Vector& rgb) { return times(kLmsFromXyz, times(kXyzFromRgb, rgb)); }

/// Saturated and muted colours across the cube whose simulations stay inside the gamut often enough
/// to test the models unclipped.
std::array<Vector, 9> samples() {
    return {{{0.6, 0.2, 0.1}, {0.1, 0.5, 0.2}, {0.15, 0.2, 0.6}, {0.5, 0.45, 0.1}, {0.4, 0.1, 0.45},
             {0.1, 0.4, 0.45}, {0.3, 0.3, 0.32}, {0.7, 0.55, 0.5}, {0.25, 0.35, 0.15}}};
}

bool inside(const Vector& v) { return v[0] > 1.0e-4 && v[1] > 1.0e-4 && v[2] > 1.0e-4 && v[0] < 0.9999 && v[1] < 0.9999 && v[2] < 0.9999; }

} // namespace

KEEL_TEST(ui_colour_vision_keeps_every_grey_and_typical_vision_keeps_everything) {
    for (const ColorVision vision : kDichromacies) {
        double worst = 0.0;
        for (int i = 0; i <= 20; ++i) {
            const float level = static_cast<float>(i) / 20.0f;
            const Color seen = seenWith(Color::gray(level, 0.4f), vision);
            worst = std::max({worst, std::abs(static_cast<double>(seen.r - level)), std::abs(static_cast<double>(seen.g - level)),
                              std::abs(static_cast<double>(seen.b - level))});
            KEEL_CHECK_EQ(seen.a, 0.4f);
        }
        std::printf("    %s: greys move at most %.2g\n", std::string(colorVisionName(vision)).c_str(), worst);
        KEEL_CHECK(worst < 1.0e-4);
    }
    for (const Color c : {Color{0.9f, 0.1f, 0.3f, 1.0f}, Color{0.05f, 0.6f, 0.95f, 0.5f}, Color{1.0f, 1.0f, 0.0f, 1.0f}}) {
        KEEL_CHECK(seenWith(c, ColorVision::Typical) == c);
        KEEL_CHECK(seenWith(c, ColorVision::Count) == c); // a value that is no vision changes nothing
        KEEL_CHECK_EQ(luminanceSeenWith(c, ColorVision::Typical), luminanceSeenWith(c, ColorVision::Count));
    }
    KEEL_CHECK_NEAR(contrastSeenWith(Color::white(), Color::black(), ColorVision::Typical), 21.0, 1.0e-9);
    // A translucent foreground is laid over the background first, as the renderer blends.
    KEEL_CHECK_NEAR(contrastSeenWith(Color::white().withAlpha(0.5f), Color::black(), ColorVision::Typical),
                    contrastSeenWith(Color::gray(0.5f), Color::black(), ColorVision::Typical), 1.0e-9);
    KEEL_CHECK(colorVisionName(ColorVision::Deuteranopia) == "deuteranopia");
    // The least contrast any eyes see is the lowest of the four, whichever that is.
    int protanWorst = 0;
    for (int i = 0; i < 64; ++i) {
        const Color fg{static_cast<float>(i % 4) / 3.0f, static_cast<float>((i / 4) % 4) / 3.0f, static_cast<float>(i / 16) / 3.0f, 1.0f};
        const Color bg{0.3f, 0.12f, 0.05f, 1.0f};
        double lowest = contrastSeenWith(fg, bg, ColorVision::Typical);
        for (const ColorVision vision : kDichromacies) {
            lowest = std::min(lowest, contrastSeenWith(fg, bg, vision));
        }
        KEEL_CHECK_NEAR(leastContrastSeen(fg, bg), lowest, 1.0e-12);
        protanWorst += leastContrastSeen(fg, bg) == contrastSeenWith(fg, bg, ColorVision::Protanopia) ? 1 : 0;
    }
    std::printf("    on a dark red ground, protanopia sees 64 colours closest %d times\n", protanWorst);
}

KEEL_TEST(ui_colour_vision_puts_every_colour_a_dichromat_sees_on_one_plane_through_black_and_white) {
    // A dichromat has two kinds of cone, so the colours they tell apart form a plane, and every
    // colour off it is seen as the colour on it at the same two signals: each confusion line folds
    // into one point. For protanopia and deuteranopia the plane holds white and the matrix's two
    // independent columns; for tritanopia each half-plane holds white and its spectral light.
    const Vector white{1.0, 1.0, 1.0};
    for (const ColorVision vision : {ColorVision::Protanopia, ColorVision::Deuteranopia}) {
        const Matrix m = widen(visionTransform(vision).below);
        const Vector plane = cross(times(m, {1.0, 0.0, 0.0}), times(m, {0.0, 1.0, 0.0}));
        const Vector fold = cross({m[0], m[1], m[2]}, {m[3], m[4], m[5]}); // what the matrix takes to nothing
        KEEL_CHECK(std::abs(dot(plane, white)) / length(plane) < 1.0e-4);
        KEEL_CHECK(length(times(m, fold)) / length(fold) < 1.0e-4);
        double offPlane = 0.0;
        double folded = 0.0;
        int measured = 0;
        for (const Vector& c : samples()) {
            const Vector seen = toLinear(seenWith(fromLinear(c), vision));
            if (!inside(seen)) {
                continue;
            }
            ++measured;
            offPlane = std::max(offPlane, std::abs(dot(seen, plane)) / (length(plane) * length(seen)));
            // A colour moved along the fold is the same colour to them.
            const double step = 0.08 / length(fold);
            const Vector moved{c[0] + fold[0] * step, c[1] + fold[1] * step, c[2] + fold[2] * step};
            if (!inside(moved)) {
                continue;
            }
            const Vector seenMoved = toLinear(seenWith(fromLinear(moved), vision));
            folded = std::max({folded, std::abs(seenMoved[0] - seen[0]), std::abs(seenMoved[1] - seen[1]), std::abs(seenMoved[2] - seen[2])});
        }
        std::printf("    %s: %d colours, at most %.2g off the plane; along the fold they move %.2g\n",
                    std::string(colorVisionName(vision)).c_str(), measured, offPlane, folded);
        KEEL_CHECK(measured >= 6);
        KEEL_CHECK(offPlane < 1.0e-4);
        KEEL_CHECK(folded < 1.0e-4);
    }
    // Tritanopia: the 485 and 660 nm lights are seen as they are, each on its own side of the plane
    // through white and the short-wavelength cones' axis, and every colour keeps its L and M.
    const VisionTransform& t = visionTransform(ColorVision::Tritanopia);
    const Vector side{t.side[0], t.side[1], t.side[2]};
    const Vector light485 = times(kRgbFromXyz, {0.05795001, 0.1693, 0.6162});
    const Vector light660 = times(kRgbFromXyz, {0.1649, 0.061, 0.0});
    KEEL_CHECK(dot(side, light485) < 0.0);
    KEEL_CHECK(dot(side, light660) > 0.0);
    KEEL_CHECK(std::abs(dot(side, white)) < 1.0e-5);
    const Vector seen485 = times(widen(t.below), light485);
    const Vector seen660 = times(widen(t.above), light660);
    KEEL_CHECK(length({seen485[0] - light485[0], seen485[1] - light485[1], seen485[2] - light485[2]}) / length(light485) < 1.0e-4);
    KEEL_CHECK(length({seen660[0] - light660[0], seen660[1] - light660[1], seen660[2] - light660[2]}) / length(light660) < 1.0e-4);
    double lmMoved = 0.0;
    double offPlanes = 0.0;
    int measured = 0;
    for (const Vector& c : samples()) {
        const Vector seen = toLinear(seenWith(fromLinear(c), ColorVision::Tritanopia));
        if (!inside(seen)) {
            continue;
        }
        ++measured;
        const Vector before = lms(c);
        const Vector after = lms(seen);
        lmMoved = std::max({lmMoved, std::abs(after[0] - before[0]) / before[0], std::abs(after[1] - before[1]) / before[1]});
        const Vector plane = cross(white, dot(side, c) < 0.0 ? light485 : light660);
        offPlanes = std::max(offPlanes, std::abs(dot(seen, plane)) / (length(plane) * length(seen)));
    }
    std::printf("    tritanopia: %d colours, L and M move at most %.2g, at most %.2g off their half-plane\n", measured, lmMoved, offPlanes);
    KEEL_CHECK(measured >= 6);
    KEEL_CHECK(lmMoved < 1.0e-4);
    KEEL_CHECK(offPlanes < 1.0e-4);
}

KEEL_TEST(ui_colour_difference_is_ciede2000) {
    // Sharma, Wu and Dalal's test pairs (CIEDE2000 test data, lines 1, 2, 7, 13, 17, 22, 25 and 34),
    // which reach the hue-angle and mean-hue branches the formula is easy to get wrong in.
    struct Pair {
        Lab first;
        Lab second;
        double expected;
    };
    const std::array<Pair, 8> pairs{{{{50.0, 2.6772, -79.7751}, {50.0, 0.0, -82.7485}, 2.0425},
                                     {{50.0, 3.1571, -77.2803}, {50.0, 0.0, -82.7485}, 2.8615},
                                     {{50.0, 0.0, 0.0}, {50.0, -1.0, 2.0}, 2.3669},
                                     {{50.0, -0.0010, 2.4900}, {50.0, 0.0009, -2.4900}, 4.8045},
                                     {{50.0, 2.5, 0.0}, {73.0, 25.0, -18.0}, 27.1492},
                                     {{50.0, 2.5, 0.0}, {50.0, 3.2972, 0.0}, 1.0000},
                                     {{60.2574, -34.0099, 36.2677}, {60.4626, -34.1751, 39.4387}, 1.2644},
                                     {{2.0776, 0.0795, -1.1350}, {0.9033, -0.0636, -0.5514}, 0.9082}}};
    for (const Pair& p : pairs) {
        KEEL_CHECK_NEAR(colorDifference(p.first, p.second), p.expected, 5.0e-5);
        KEEL_CHECK_NEAR(colorDifference(p.second, p.first), p.expected, 5.0e-5);
    }
    // sRGB's white, black and red in L*a*b*.
    const Lab white = labOf(Color::white());
    KEEL_CHECK_NEAR(white.l, 100.0, 1.0e-9);
    KEEL_CHECK_NEAR(white.a, 0.0, 1.0e-9);
    KEEL_CHECK_NEAR(white.b, 0.0, 1.0e-9);
    KEEL_CHECK_NEAR(labOf(Color::black()).l, 0.0, 1.0e-9);
    const Lab red = labOf(Color{1.0f, 0.0f, 0.0f, 1.0f});
    std::printf("    sRGB red: L* %.4f a* %.4f b* %.4f\n", red.l, red.a, red.b);
    KEEL_CHECK_NEAR(red.l, 53.24, 0.01);
    KEEL_CHECK_NEAR(red.a, 80.09, 0.01);
    KEEL_CHECK_NEAR(red.b, 67.20, 0.01);
}

KEEL_TEST(ui_colour_vision_takes_the_light_of_red_from_a_protanope_and_none_from_a_tritanope) {
    // The long-wavelength cones carry most of red's light: without them red is dark. A tritanope's
    // missing cones carry almost none, and in this model none at all where nothing is clipped.
    const Color red{1.0f, 0.0f, 0.0f, 1.0f};
    const double typical = luminanceSeenWith(red, ColorVision::Typical);
    const double protan = luminanceSeenWith(red, ColorVision::Protanopia);
    const double deutan = luminanceSeenWith(red, ColorVision::Deuteranopia);
    std::printf("    red's luminance: typical %.4f, protanopia %.4f, deuteranopia %.4f, tritanopia %.4f\n", typical, protan, deutan,
                luminanceSeenWith(red, ColorVision::Tritanopia));
    KEEL_CHECK(protan < 0.6 * typical);
    KEEL_CHECK(deutan > typical); // a deuteranope's long-wavelength cones carry red's light, and more
    double worst = 0.0;
    for (const Vector& c : samples()) {
        const Color colour = fromLinear(c);
        if (!inside(toLinear(seenWith(colour, ColorVision::Tritanopia)))) {
            continue;
        }
        worst = std::max(worst, std::abs(luminanceSeenWith(colour, ColorVision::Tritanopia) - luminanceSeenWith(colour, ColorVision::Typical)));
    }
    std::printf("    tritanopia moves an unclipped colour's luminance at most %.2g\n", worst);
    KEEL_CHECK(worst < 1.0e-4);
    // Red and green, far apart in hue, fall on one hue line for both red-green dichromacies: the
    // colour each is seen as is a lighter or darker version of the other.
    const Color green{0.0f, 0.55f, 0.0f, 1.0f};
    for (const ColorVision vision : {ColorVision::Protanopia, ColorVision::Deuteranopia}) {
        const Vector a = toLinear(seenWith(red, vision));
        const Vector b = toLinear(seenWith(green, vision));
        const double ga = (a[0] + a[1] + a[2]) / 3.0;
        const double gb = (b[0] + b[1] + b[2]) / 3.0;
        const Vector ha{a[0] - ga, a[1] - ga, a[2] - ga};
        const Vector hb{b[0] - gb, b[1] - gb, b[2] - gb};
        const double cosine = dot(ha, hb) / (length(ha) * length(hb));
        std::printf("    %s: red and green seen along hues %.4f apart (cosine)\n", std::string(colorVisionName(vision)).c_str(), cosine);
        KEEL_CHECK(cosine > 0.98);
    }
}
