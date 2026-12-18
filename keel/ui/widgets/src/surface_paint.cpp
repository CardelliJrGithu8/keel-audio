#include <keel/ui/widgets/surface_paint.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace keel::ui::visual {
namespace {
constexpr float pi = std::numbers::pi_v<float>;
void polygon(Path& path, Point c, float r, int sides, float roughness) {
    path.clear();
    for (int i = 0; i < sides; ++i) {
        const float angle = 2 * pi * static_cast<float>(i) / static_cast<float>(sides) - pi * 0.5f;
        const float rr = r * (1.0f + roughness * std::sin(static_cast<float>(i) * 7.1f));
        const Point p{c.x + rr * std::cos(angle), c.y + rr * std::sin(angle)};
        if (i == 0)
            path.moveTo(p);
        else
            path.lineTo(p);
    }
    path.close();
}
void motif(Painter& p, const Rect& b, const Theme& t) {
    const int kind = static_cast<int>(boundedMetric(t, token::motif, 0, 0, 5));
    const float intensity = boundedMetric(t, token::texture, 0, 0, 1);
    if (kind == 0 || intensity == 0 || b.width < 12 || b.height < 12)
        return;
    const Color ink = t.color(token::secondary, t.color(theme::kColorText)).scaledAlpha(0.20f * intensity);
    p.save();
    p.clipRect(b);
    // Counts do not scale with area: one panel can never explode into millions of marks.
    if (kind == static_cast<int>(Motif::Grain)) {
        std::uint32_t seed = 0x8192abcd;
        for (int i = 0; i < 64; ++i) {
            seed = seed * 1664525u + 1013904223u;
            const float x = static_cast<float>(seed >> 8) / 16777216.0f;
            seed = seed * 1664525u + 1013904223u;
            const float y = static_cast<float>(seed >> 8) / 16777216.0f;
            p.fillCircle({b.x + x * b.width, b.y + y * b.height}, 0.6f + intensity, ink);
        }
    } else if (kind == static_cast<int>(Motif::Orbits)) {
        StrokeStyle stroke;
        stroke.width = 1.2f;
        for (int i = 0; i < 7; ++i)
            p.strokeCircle({b.x + b.width * 0.83f, b.y + b.height * 0.22f},
                           b.width * (0.15f + 0.11f * static_cast<float>(i)), stroke, ink);
    } else {
        for (int i = 0; i < 18; ++i) {
            const float f = static_cast<float>(i) / 17;
            if (kind == static_cast<int>(Motif::Hatch))
                p.strokeLine({b.x + f * b.width, b.y}, {b.x + f * b.width - 24, b.bottom()}, 1, ink);
            else {
                p.strokeLine({b.x, b.y + f * b.height}, {b.right(), b.y + f * b.height}, 1, ink);
                if (kind == static_cast<int>(Motif::Grid))
                    p.strokeLine({b.x + f * b.width, b.y}, {b.x + f * b.width, b.bottom()}, 1, ink);
            }
        }
    }
    p.restore();
}
} // namespace
float boundedMetric(const Theme& t, ThemeKey key, float fallback, float low, float high) noexcept {
    const float v = t.metric(key, fallback);
    return std::isfinite(v) ? std::clamp(v, low, high) : fallback;
}
bool active(const Theme& t) noexcept {
    return boundedMetric(t, token::enabled, 0, 0, 1) > 0.5f;
}
void paintGlow(Painter& p, Point c, float r, Color ink, float strength) {
    if (!std::isfinite(c.x) || !std::isfinite(c.y) || !std::isfinite(r) || !std::isfinite(strength) ||
        !(r > 0) || !(strength > 0))
        return;
    strength = std::clamp(strength, 0.0f, 1.0f);
    p.fillCircle(c, r,
                 Paint::radial(c, r,
                               {{0, ink.scaledAlpha(0.35f * strength)},
                                {0.60f, ink.scaledAlpha(0.18f * strength)},
                                {1, ink.withAlpha(0)}}));
}
void paintSurface(Painter& p, const Rect& b, const Theme& t, Color base, Path& scratch, bool control,
                  bool highlighted, bool enabled, float radiusOverride, bool border) {
    if (b.isEmpty() || !std::isfinite(b.width) || !std::isfinite(b.height))
        return;
    const auto material = static_cast<Material>(static_cast<int>(boundedMetric(t, token::material, 1, 0, 5)));
    const float wanted = std::isfinite(radiusOverride) && radiusOverride >= 0
                             ? radiusOverride
                             : boundedMetric(t, theme::kMetricRadius, 6, 0, 40);
    const float r = std::min(wanted, std::min(b.width, b.height) * 0.5f);
    const float opacity = boundedMetric(t, token::opacity, 1, 0.2f, 1);
    const float shine = boundedMetric(t, token::highlight, 0.3f, 0, 1);
    const float glow = enabled ? boundedMetric(t, token::glow, 0, 0, 1) : 0;
    const float shadow = boundedMetric(t, token::shadow, 0.2f, 0, 1);
    const Color accent = t.color(theme::kColorAccent);
    const Color secondary = t.color(token::secondary, accent);
    if (!enabled)
        base = Color::lerp(base, t.color(theme::kColorBackground), 0.3f);
    if (highlighted && enabled)
        base = Color::lerp(base, accent, 0.12f);
    const Rect box = b.inset(2, 2);
    // Shadow is inside the allocation, so regular damage tracking covers every affected pixel.
    if (shadow > 0)
        p.fillRoundedRect(box.translated({0, 1}), r, t.color(theme::kColorShadow).scaledAlpha(shadow));
    Paint fill(base.withAlpha(opacity));
    if (material == Material::Glass)
        fill = Paint::linear({b.x, b.y}, {b.right(), b.bottom()},
                             {{0, Color::lerp(base, secondary, 0.24f).withAlpha(opacity)},
                              {0.42f, base.withAlpha(opacity)},
                              {1, Color::lerp(base, accent, 0.1f).withAlpha(opacity)}});
    else if (material == Material::Metal)
        fill = Paint::linear({b.x, b.y}, {b.right(), b.bottom()},
                             {{0, Color::lerp(base, Color::white(), shine * 0.4f)},
                              {0.3f, base},
                              {0.48f, Color::lerp(base, Color::white(), shine * 0.28f)},
                              {1, base}});
    if (material == Material::Ink) {
        scratch.clear();
        scratch.moveTo({box.x + 2, box.y + 1});
        scratch.lineTo({box.right(), box.y});
        scratch.lineTo({box.right() - 2, box.bottom()});
        scratch.lineTo({box.x, box.bottom() - 2});
        scratch.close();
        p.fillPath(scratch, fill);
    } else
        p.fillRoundedRect(box, r, fill);
    if (!control)
        motif(p, box.inset(std::min(r + 2, 16.0f), std::min(r + 2, 16.0f)), t);
    const float width = boundedMetric(t, theme::kMetricBorder, 1, 0, 4);
    StrokeStyle stroke;
    stroke.width = width;
    const Color edge =
        material == Material::Emission ? accent.scaledAlpha(0.5f) : t.color(theme::kColorBorder);
    if (border && width > 0) {
        if (material == Material::Ink)
            p.strokePath(scratch, stroke, edge);
        else
            p.strokeRoundedRect({box.inset(width * 0.5f, width * 0.5f), r}, stroke, edge);
    }
    if (material == Material::Glass) {
        stroke.width = 1;
        p.strokeRoundedRect({box.inset(2, 2), r}, stroke,
                            Paint::linear({box.x, box.y}, {box.right(), box.bottom()},
                                          {{0, Color::white().scaledAlpha(shine * 0.7f)},
                                           {0.45f, secondary.scaledAlpha(0.08f)},
                                           {1, accent.scaledAlpha(0.25f)}}));
        const Rect reflection{box.x + r * 0.4f, box.y + 3, std::max(0.0f, box.width - r * 0.8f),
                              std::max(0.0f, box.height * 0.22f)};
        p.fillRoundedRect(
            reflection, r,
            Paint::linear({box.x, box.y}, {box.x, reflection.bottom()},
                          {{0, Color::white().scaledAlpha(shine * 0.12f)}, {1, Color::transparent()}}));
    }
    if (glow > 0 && control && highlighted)
        p.fillRoundedRect(box.inset(2, 2), r, accent.scaledAlpha(glow * 0.10f));
}
void paintDial(Painter& p, const Rect& face, const Theme& t, float value, float origin, bool hovered,
               bool enabled, Path& scratch) {
    if (!std::isfinite(face.width) || !std::isfinite(face.height) || face.width < 4 || face.height < 4)
        return;
    value = std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : 0;
    origin = std::isfinite(origin) ? std::clamp(origin, 0.0f, 1.0f) : 0;
    const Point c = face.center();
    const float radius = std::min(face.width, face.height) * 0.5f;
    const float track = std::max(1.0f, radius - 5);
    const float body = std::max(0.5f, radius * 0.68f);
    const auto material = static_cast<Material>(static_cast<int>(boundedMetric(t, token::material, 1, 0, 5)));
    const auto dial = static_cast<Dial>(static_cast<int>(boundedMetric(t, token::dial, 0, 0, 3)));
    const Color accent = t.color(enabled ? theme::kColorAccent : theme::kColorTextMuted);
    const Color base = t.color(theme::kColorSurfaceRaised);
    const Color text = t.color(theme::kColorText);
    const Color secondary = t.color(token::secondary, accent);
    const float glow = enabled ? boundedMetric(t, token::glow, 0, 0, 1) : 0;
    const float glowExtent = boundedMetric(t, token::glowRadius, 8, 0, 20);
    paintGlow(p, c, std::min(radius, body + glowExtent), accent, glow * (hovered ? 1.0f : 0.6f));
    Paint fill(base);
    const float highlight = boundedMetric(t, token::highlight, 0.3f, 0, 1);
    if (material == Material::Metal || material == Material::Glass)
        fill = Paint::linear({c.x - body, c.y - body}, {c.x + body, c.y + body},
                             {{0, Color::lerp(base, Color::white(), highlight * 0.45f)},
                              {0.45f, base},
                              {1, Color::lerp(base, secondary, 0.18f)}});
    if (dial == Dial::Polygon || dial == Dial::Sketch) {
        polygon(scratch, c, body, dial == Dial::Sketch ? 19 : 8, dial == Dial::Sketch ? 0.045f : 0);
        p.fillPath(scratch, fill);
        StrokeStyle line;
        line.width = dial == Dial::Sketch ? 2.3f : 1;
        p.strokePath(scratch, line, t.color(theme::kColorBorder));
    } else if (dial != Dial::Ring) {
        p.fillCircle(c, body, fill);
        StrokeStyle line;
        line.width = 1;
        p.strokeCircle(c, body, line, t.color(theme::kColorBorder));
    } else {
        p.fillCircle(c, body * 0.70f, t.color(theme::kColorSurface));
        StrokeStyle ring;
        ring.width = 1;
        p.strokeCircle(c, body * 0.75f, ring, secondary.scaledAlpha(0.5f));
    }
    if (material == Material::Metal || material == Material::Emission) {
        for (int i = 0; i <= 12; ++i) {
            const float a = pi * 0.75f + pi * 1.5f * static_cast<float>(i) / 12;
            const Point dir{std::cos(a), std::sin(a)};
            p.strokeLine(c + dir * (body * 0.79f), c + dir * (body * 0.93f), 1, text.scaledAlpha(0.6f));
        }
    }
    StrokeStyle arc;
    arc.width = std::min(track * 0.5f, boundedMetric(t, token::dialStroke, 3, 1, 8));
    arc.cap = LineCap::Round;
    scratch.clear();
    scratch.addArc(c, track, pi * 0.75f, pi * 1.5f);
    p.strokePath(scratch, arc, t.color(theme::kColorTrack));
    if (value != origin) {
        scratch.clear();
        scratch.addArc(c, track, pi * 0.75f + pi * 1.5f * origin, pi * 1.5f * (value - origin));
        if (glow > 0) {
            StrokeStyle halo = arc;
            halo.width = arc.width + 3;
            p.strokePath(scratch, halo, accent.scaledAlpha(glow * 0.15f));
        }
        p.strokePath(scratch, arc, accent);
    }
    const float a = pi * 0.75f + pi * 1.5f * value;
    const Point dir{std::cos(a), std::sin(a)};
    // A dark/light under-stroke isolates the pointer from material highlights.
    p.strokeLine(c + dir * (body * 0.24f), c + dir * (body * 0.78f), 4, t.color(theme::kColorSurface));
    p.strokeLine(c + dir * (body * 0.24f), c + dir * (body * 0.78f), 2.2f, text);
}
} // namespace keel::ui::visual
