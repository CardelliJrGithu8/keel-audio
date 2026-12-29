// The parametric look's knob (docs/VISUAL_SYSTEM.md §5): a scale around a cap with an indicator,
// each part chosen by name from the theme. The travel is Keel's knob's, so a knob's value reads the
// same whatever it looks like.

#include "parametric_look.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace keel::ui::detail {

namespace {

constexpr float kPi = std::numbers::pi_v<float>;
/// Where the light comes from: the upper left, as Keel's dimensional painting has it.
constexpr Point kLightFrom{-0.55f, -0.71f};

Point polar(Point c, float r, float angle) { return {c.x + r * std::cos(angle), c.y + r * std::sin(angle)}; }
Color brighten(Color c, float amount) { return Color::lerp(c, Color::white().withAlpha(c.a), std::clamp(amount, 0.0f, 1.0f)); }
Color darken(Color c, float amount) { return Color::lerp(c, Color::black().withAlpha(c.a), std::clamp(amount, 0.0f, 1.0f)); }

void scale(Painter& p, Point c, float r, float w, float lo, float hi, float value, Color lit, float light,
           const LookTokens& k, Path& path) {
    const bool lights = hi - lo > 1.0e-4f;
    const int n = static_cast<int>(k.segments);
    const auto litAt = [&](float t) {
        const float half = 0.5f / static_cast<float>(n - 1);
        return (lights && t >= lo - half && t <= hi + half) || std::abs(t - value) <= half;
    };
    switch (k.scale) {
    case Scale::Arc: {
        StrokeStyle st;
        st.width = w;
        st.cap = LineCap::Round;
        path.clear();
        path.addArc(c, r, kDialStart, kDialSweep);
        p.strokePath(path, st, k.unlit);
        if (lights) {
            const float from = kDialStart + kDialSweep * lo;
            const float sweep = kDialSweep * (hi - lo);
            glowArc(p, c, r, from, sweep, w, k, light);
            path.clear();
            path.addArc(c, r, from, sweep);
            p.strokePath(path, st, lit);
        }
        break;
    }
    case Scale::Segments: {
        // An LED ring: short arcs along the travel, lit from the origin to the value.
        const float step = kDialSweep / static_cast<float>(n - 1);
        StrokeStyle st;
        st.width = w;
        st.cap = LineCap::Butt;
        for (int i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(n - 1);
            const float a = kDialStart + kDialSweep * t - step * 0.32f;
            const bool on = litAt(t);
            if (on) {
                glowArc(p, c, r, a, step * 0.64f, w, k, light, LineCap::Butt);
            }
            path.clear();
            path.addArc(c, r, a, step * 0.64f);
            p.strokePath(path, st, on ? lit : k.unlit);
        }
        break;
    }
    case Scale::Dots: {
        for (int i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(n - 1);
            const Point at = polar(c, r, kDialStart + kDialSweep * t);
            const bool on = litAt(t);
            if (on && light > 0.0f) {
                SoftShape halo;
                halo.sigma = k.glowRadius * 0.7f;
                p.fillSoftCircle(at, w * 0.5f, halo, lightPaint(k.glow, light));
            }
            p.fillCircle(at, on ? w * 0.55f : w * 0.4f, on ? lit : k.unlit);
        }
        break;
    }
    case Scale::Ticks: {
        // A printed scale: ticks every step, every fifth longer, the ends longest. The value is the
        // indicator's to show; with light, the tick it points at is lit.
        for (int i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(n - 1);
            const float a = kDialStart + kDialSweep * t;
            const bool major = i % 5 == 0 || i == n - 1;
            const float inner = r - w * (major ? 1.6f : 0.9f);
            const bool on = light > 0.0f && std::abs(t - value) <= 0.5f / static_cast<float>(n - 1);
            StrokeStyle st;
            st.width = major ? std::max(1.2f, w * 0.45f) : std::max(0.8f, w * 0.28f);
            st.cap = LineCap::Butt;
            if (on) {
                p.fillSoftLine(polar(c, inner, a), polar(c, r + w * 0.4f, a), SoftStroke{st.width, k.glowRadius * 0.6f, LineCap::Butt},
                               lightPaint(k.glow, light));
            }
            p.strokeLine(polar(c, inner, a), polar(c, r + w * 0.4f, a), st, on ? lit : k.mark.scaledAlpha(major ? 0.9f : 0.6f));
        }
        break;
    }
    case Scale::Ring: {
        StrokeStyle st;
        st.width = std::max(0.8f, w * 0.4f);
        p.strokeCircle(c, r, st, k.unlit);
        const Point at = polar(c, r, kDialStart + kDialSweep * value);
        if (light > 0.0f) {
            SoftShape halo;
            halo.sigma = k.glowRadius;
            p.fillSoftCircle(at, w * 0.6f, halo, lightPaint(k.glow, light));
        }
        p.fillCircle(at, w * 0.75f, lit);
        break;
    }
    case Scale::None:
        break;
    }
}

void cap(Painter& p, Point c, float capR, const LookState& s, Color lit, float light, const LookTokens& k, LookScratch& scratch) {
    Path& path = scratch.paths[1];
    Path& path2 = scratch.paths[2];
    switch (k.capShape) {
    case Cap::Flat: {
        p.fillCircle(c, capR, s.hovered ? brighten(k.cap, 0.06f) : k.cap);
        if (k.border > 0.0f) {
            StrokeStyle st;
            st.width = k.border;
            p.strokeCircle(c, capR - k.border * 0.5f, st, k.edge);
        }
        break;
    }
    case Cap::Dome: {
        const Point from = c + kLightFrom * (capR * 0.5f);
        p.fillCircle(c, capR, Paint::radial(from, capR * 1.55f,
                                            {{0.0f, brighten(k.cap, 0.18f + 0.22f * k.sheen)}, {0.5f, k.cap}, {1.0f, darken(k.cap, 0.4f)}}));
        SoftShape spot;
        spot.sigma = capR * 0.16f;
        p.fillSoftCircle(c + kLightFrom * (capR * 0.48f), capR * 0.2f, spot, lightPaint(k.highlight, 0.5f * k.sheen));
        StrokeStyle rim;
        rim.width = 1.0f;
        p.strokeCircle(c, capR - 0.5f, rim, darken(k.cap, 0.55f).scaledAlpha(0.8f));
        break;
    }
    case Cap::Machined: {
        // A knurled skirt, lit where its ridges face the light, around a spun and brushed top.
        const Color metal = k.cap;
        p.fillCircle(c, capR, darken(metal, 0.25f));
        const int ridges = std::clamp(static_cast<int>(capR * 1.7f), 24, 90);
        StrokeStyle ridge;
        ridge.width = std::max(0.7f, capR * 0.04f);
        for (int i = 0; i < ridges; ++i) {
            const float a = 2.0f * kPi * static_cast<float>(i) / static_cast<float>(ridges);
            const Point d{std::cos(a), std::sin(a)};
            const float facing = 0.5f + 0.5f * Point::dot(d, kLightFrom.normalized());
            p.strokeLine(c + d * (capR * 0.84f), c + d * (capR * 0.985f), ridge, Color::lerp(darken(metal, 0.45f), brighten(metal, 0.35f), facing));
        }
        const float topR = capR * 0.8f;
        p.fillCircle(c, topR, Paint::linear(c + kLightFrom * topR, c - kLightFrom * topR,
                                            {{0.0f, brighten(metal, 0.12f + 0.3f * k.sheen)},
                                             {0.24f, darken(metal, 0.08f)},
                                             {0.46f, brighten(metal, 0.2f + 0.35f * k.sheen)},
                                             {0.72f, darken(metal, 0.18f)},
                                             {1.0f, brighten(metal, 0.1f)}}));
        Pattern brushed;
        brushed.kind = PatternKind::Brushed;
        brushed.other = Color(0.0f, 0.0f, 0.0f, 0.07f * k.texture * 2.0f);
        brushed.origin = c;
        brushed.period = 0.6f;
        brushed.angle = 0.35f;
        brushed.seed = s.seed;
        p.fillCircle(c, topR, Paint::patterned(Color(1.0f, 1.0f, 1.0f, 0.06f * k.texture * 2.0f), brushed));
        StrokeStyle spun;
        spun.width = 0.6f;
        for (const float f : {0.3f, 0.52f, 0.7f}) {
            p.strokeCircle(c, topR * f, spun, Color(1.0f, 1.0f, 1.0f, 0.05f));
        }
        StrokeStyle bevel;
        bevel.width = 1.2f;
        p.strokeCircle(c, topR, bevel,
                       Paint::linear(c + kLightFrom * topR, c - kLightFrom * topR,
                                     {{0.0f, brighten(metal, 0.6f)}, {0.5f, metal.scaledAlpha(0.4f)}, {1.0f, darken(metal, 0.6f)}}));
        break;
    }
    case Cap::Soft: {
        // Rubber: matte, lit softly from the upper left and shaded toward the lower right.
        p.fillCircle(c, capR, s.hovered ? brighten(k.cap, 0.05f) : k.cap);
        SoftShape shade;
        shade.sigma = capR * 0.28f;
        shade.offset = kLightFrom * (capR * 0.16f);
        shade.inset = true;
        p.fillSoftCircle(c, capR, shade, k.shadowInk.withAlpha(0.35f));
        SoftShape top;
        top.sigma = capR * 0.32f;
        top.offset = kLightFrom * (-capR * 0.18f);
        top.inset = true;
        p.fillSoftCircle(c, capR, top, k.highlight.withAlpha(0.14f * k.sheen));
        break;
    }
    case Cap::Glass: {
        const RoundedRect disc{Rect::fromCenter(c, {capR * 2.0f, capR * 2.0f}), capR};
        p.fillBackdrop(disc, Backdrop{k.frost, 1.15f, 1.04f});
        p.fillCircle(c, capR, k.cap.withAlpha(std::min(k.cap.a, 1.0f) * 0.32f));
        SoftShape inner;
        inner.sigma = capR * 0.22f;
        inner.inset = true;
        p.fillSoftCircle(c, capR, inner, lightPaint(lit, 0.12f + 0.35f * light));
        StrokeStyle rim;
        rim.width = 1.4f;
        p.strokeCircle(c, capR - 0.7f, rim,
                       Paint::linear(c + kLightFrom * capR, c - kLightFrom * capR,
                                     {{0.0f, Color(1.0f, 1.0f, 1.0f, 0.25f + 0.55f * k.sheen)},
                                      {0.5f, Color(1.0f, 1.0f, 1.0f, 0.08f)},
                                      {1.0f, lit.withAlpha(0.35f)}}));
        p.fillSoftArc(c, capR * 0.76f, kPi * 1.08f, kPi * 0.34f, SoftStroke{capR * 0.09f, capR * 0.05f, LineCap::Round},
                      lightPaint(Color::white(), 0.45f * k.sheen));
        break;
    }
    case Cap::Disc: {
        // Fluorescent plastic: translucent, its edges brightest, and with light it glows around.
        if (light > 0.0f) {
            SoftShape halo;
            halo.sigma = k.glowRadius * 1.4f;
            p.fillSoftCircle(c, capR, halo, lightPaint(k.glow, 0.45f * light));
        }
        p.fillCircle(c, capR, Paint(lit.withAlpha(0.2f)).withEmission(0.6f));
        p.fillCircle(c, capR * 0.96f, Paint::radial(c, capR, {{0.0f, lit.withAlpha(0.04f)}, {0.7f, lit.withAlpha(0.12f)}, {1.0f, lit.withAlpha(0.42f)}})
                                          .withEmission(1.0f));
        StrokeStyle rim;
        rim.width = 1.8f;
        p.strokeCircle(c, capR - 0.9f, rim, Paint(lit).withEmission(0.6f));
        break;
    }
    case Cap::Fluted: {
        // Bakelite: a glossy dark body with scalloped flutes around its edge.
        constexpr int kLobes = 14;
        constexpr int kPoints = kLobes * 8;
        path.clear();
        for (int i = 0; i <= kPoints; ++i) {
            const float a = 2.0f * kPi * static_cast<float>(i) / static_cast<float>(kPoints);
            const float r = capR * (0.93f + 0.07f * std::cos(static_cast<float>(kLobes) * a));
            if (i == 0) {
                path.moveTo(polar(c, r, a));
            } else {
                path.lineTo(polar(c, r, a));
            }
        }
        path.close();
        p.fillPath(path, Paint::radial(c + kLightFrom * (capR * 0.45f), capR * 1.45f,
                                       {{0.0f, brighten(k.cap, 0.2f)}, {0.55f, k.cap}, {1.0f, darken(k.cap, 0.5f)}}));
        StrokeStyle edge;
        edge.width = 0.8f;
        p.strokePath(path, edge, darken(k.cap, 0.65f));
        StrokeStyle dimple;
        dimple.width = 0.8f;
        p.strokeCircle(c, capR * 0.56f, dimple, darken(k.cap, 0.35f).scaledAlpha(0.6f));
        SoftShape gloss;
        gloss.sigma = capR * 0.12f;
        p.fillSoftCircle(c + kLightFrom * (capR * 0.5f), capR * 0.16f, gloss, lightPaint(k.highlight, 0.75f * k.sheen));
        break;
    }
    case Cap::Sketch: {
        // Paint laid on a little off the line, then the line drawn twice by a quick hand.
        const float amount = 0.4f + 0.8f * k.roughness;
        sketchCircle(path, c + Point{capR * 0.05f * wobble(s.seed, 1), capR * 0.05f * wobble(s.seed, 2)}, capR * 0.97f, amount * 0.6f, s.seed);
        p.fillPath(path, k.cap);
        StrokeStyle line;
        line.width = std::max(1.4f, capR * 0.07f);
        line.cap = LineCap::Round;
        line.join = LineJoin::Round;
        sketchCircle(path2, c, capR, amount, s.seed ^ 0x51u);
        p.strokePath(path2, line, k.mark);
        line.width *= 0.6f;
        sketchCircle(path2, c, capR * 1.02f, amount * 1.3f, s.seed ^ 0xa7u);
        p.strokePath(path2, line, k.mark.scaledAlpha(0.6f));
        break;
    }
    case Cap::Polygon: {
        // A hexagonal nut: flat faces lit or shaded by where they face, with a bore.
        path.clear();
        Point corners[6];
        for (int i = 0; i < 6; ++i) {
            corners[i] = polar(c, capR, kPi / 6.0f + kPi / 3.0f * static_cast<float>(i));
            if (i == 0) {
                path.moveTo(corners[i]);
            } else {
                path.lineTo(corners[i]);
            }
        }
        path.close();
        p.fillPath(path, Paint::linear({c.x, c.y - capR}, {c.x, c.y + capR}, {{0.0f, brighten(k.cap, 0.2f)}, {1.0f, darken(k.cap, 0.3f)}}));
        StrokeStyle face;
        face.width = std::max(1.2f, capR * 0.06f);
        face.cap = LineCap::Round;
        for (int i = 0; i < 6; ++i) {
            const Point a = corners[i];
            const Point b = corners[(i + 1) % 6];
            const Point normal = (Point::lerp(a, b, 0.5f) - c).normalized();
            const float facing = 0.5f + 0.5f * Point::dot(normal, kLightFrom.normalized());
            p.strokeLine(a, b, face, Color::lerp(darken(k.cap, 0.55f), brighten(k.cap, 0.55f), facing));
        }
        p.fillCircle(c, capR * 0.34f, Paint::linear({c.x, c.y - capR * 0.34f}, {c.x, c.y + capR * 0.34f},
                                                   {{0.0f, darken(k.cap, 0.55f)}, {1.0f, darken(k.cap, 0.2f)}}));
        break;
    }
    case Cap::None:
        break;
    }
}

} // namespace

void paintKnob(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch) {
    const Point c = box.center();
    const float radius = std::min(box.width, box.height) * 0.5f;
    if (!(radius >= 4.0f)) {
        return;
    }
    const float value = std::clamp(s.value, 0.0f, 1.0f);
    const float origin = std::clamp(s.origin, 0.0f, 1.0f);
    const float w = std::min(k.scaleWidth, radius * 0.25f);
    const float scaleR = radius - w * 0.5f - 1.0f;
    const float capR = k.scale == Scale::None ? radius * std::max(k.capSize, 0.9f) : std::min(radius * k.capSize, scaleR - w * 1.2f);
    Color lit = s.enabled ? k.lit : k.mark.scaledAlpha(0.35f);
    if (s.enabled && (s.hovered || s.pressed)) {
        lit = brighten(lit, s.pressed ? 0.22f : 0.1f);
    }
    const float light = s.enabled ? k.light : 0.0f;

    scale(p, c, scaleR, w, std::min(origin, value), std::max(origin, value), value, lit, light, k, scratch.paths[0]);

    if (k.shadow > 0.0f && k.capShape != Cap::None && k.capShape != Cap::Disc && k.capShape != Cap::Sketch && k.capShape != Cap::Glass) {
        SoftShape cast;
        cast.sigma = k.shadowRadius;
        cast.offset = {0.0f, k.shadowOffset};
        p.fillSoftCircle(c, capR, cast, k.shadowInk.withAlpha(0.8f * k.shadow));
    }
    cap(p, c, capR, s, lit, light, k, scratch);

    // The indicator, from the cap's centre outward along the value's angle.
    const float angle = kDialStart + kDialSweep * value;
    const Point dir{std::cos(angle), std::sin(angle)};
    const float face = k.capShape == Cap::None ? scaleR - w * 1.5f : k.capShape == Cap::Machined ? capR * 0.78f : capR * 0.9f;
    const Color mark = s.enabled ? k.pointer : k.pointer.scaledAlpha(0.45f);
    // A dot or a glowing line is a light, and brightens under the hand as the lit scale does.
    const Color lamp = s.enabled && (s.hovered || s.pressed) ? brighten(mark, s.pressed ? 0.22f : 0.1f) : mark;
    StrokeStyle line;
    line.width = std::max(1.6f, radius * 0.055f);
    line.cap = LineCap::Round;
    switch (k.indicator) {
    case Indicator::Line:
        p.strokeLine(c + dir * (face * 0.38f), c + dir * face, line, mark);
        break;
    case Indicator::Dot: {
        const Point at = c + dir * (face - radius * 0.1f);
        if (light > 0.0f) {
            SoftShape halo;
            halo.sigma = k.glowRadius * 0.6f;
            p.fillSoftCircle(at, radius * 0.06f, halo, lightPaint(k.glow, light));
        }
        p.fillCircle(at, radius * 0.065f, lamp);
        break;
    }
    case Indicator::Notch: {
        Path& path = scratch.paths[3];
        const Point side = dir.perpendicular() * (radius * 0.075f);
        path.clear();
        path.moveTo(c + dir * face);
        path.lineTo(c + dir * (face - radius * 0.16f) + side);
        path.lineTo(c + dir * (face - radius * 0.16f) - side);
        path.close();
        p.fillPath(path, mark);
        break;
    }
    case Indicator::Needle: {
        StrokeStyle needle;
        needle.width = std::max(1.1f, radius * 0.03f);
        needle.cap = LineCap::Round;
        p.strokeLine(c - dir * (radius * 0.22f), c + dir * (scaleR + w * 0.3f), needle, mark);
        p.fillCircle(c, radius * 0.07f, mark);
        p.fillCircle(c, radius * 0.03f, k.cap);
        break;
    }
    case Indicator::Glow: {
        const Point from = c + dir * (face * 0.3f);
        const Point to = c + dir * face;
        glowLine(p, from, to, line.width, k, light);
        p.strokeLine(from, to, line, Paint(lamp).withEmission(0.5f));
        break;
    }
    case Indicator::None:
        break;
    }
}

} // namespace keel::ui::detail
