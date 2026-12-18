// The parametric look's sliders, toggles, buttons, panels and meters (docs/VISUAL_SYSTEM.md §5).

#include "parametric_look.hpp"

#include <keel/ui/paint/color_vision.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace keel::ui::detail {

namespace {

constexpr float kPi = std::numbers::pi_v<float>;
constexpr Point kLightFrom{-0.55f, -0.71f};

Color brighten(Color c, float amount) { return Color::lerp(c, Color::white().withAlpha(c.a), std::clamp(amount, 0.0f, 1.0f)); }
Color darken(Color c, float amount) { return Color::lerp(c, Color::black().withAlpha(c.a), std::clamp(amount, 0.0f, 1.0f)); }

Color litOf(const LookState& s, const LookTokens& k) {
    Color lit = s.enabled ? k.lit : k.mark.scaledAlpha(0.35f);
    if (s.enabled && (s.hovered || s.pressed)) {
        lit = brighten(lit, s.pressed ? 0.22f : 0.1f);
    }
    return lit;
}

// A surface's pattern over `shape`: `ink` where the pattern draws, clear elsewhere.
void overlay(Painter& p, const RoundedRect& shape, PatternKind kind, Color ink, float period, float angle, float weight, std::uint32_t seed) {
    Pattern pattern;
    pattern.kind = kind;
    pattern.other = Color::transparent();
    pattern.origin = shape.rect.origin();
    pattern.period = period;
    pattern.angle = angle;
    pattern.weight = weight;
    pattern.seed = seed;
    p.fillRoundedRect(shape, Paint::patterned(ink, pattern));
}

} // namespace

void castShadow(Painter& p, const RoundedRect& shape, const LookTokens& k, float scale) {
    if (k.shadow <= 0.0f) {
        return;
    }
    SoftShape cast;
    cast.sigma = k.shadowRadius * scale;
    cast.offset = {0.0f, k.shadowOffset * scale};
    p.fillSoftRoundedRect(shape, cast, k.shadowInk.withAlpha(std::clamp(kCastShadowInk * k.shadow, 0.0f, 1.0f)));
}

// ---- slider --------------------------------------------------------------------------------------

void paintSlider(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch) {
    static_cast<void>(scratch);
    constexpr float kThumb = 7.0f; // the widget's own thumb radius: the travel ends where its thumb stops
    const bool vertical = s.vertical;
    const float along = vertical ? box.height : box.width;
    const float across = vertical ? box.width : box.height;
    const float length = std::max(along - 2.0f * kThumb, 1.0f);
    const float middle = vertical ? box.x + box.width * 0.5f : box.y + box.height * 0.5f;
    const auto at = [&](float t) {
        return vertical ? Point{middle, box.bottom() - kThumb - length * t} : Point{box.x + kThumb + length * t, middle};
    };
    const float value = std::clamp(s.value, 0.0f, 1.0f);
    const float origin = std::clamp(s.origin, 0.0f, 1.0f);
    const float lo = std::min(origin, value);
    const float hi = std::max(origin, value);
    const Color lit = litOf(s, k);
    const float light = s.enabled ? k.light : 0.0f;
    const float w = std::min(k.scaleWidth, across * 0.4f);
    StrokeStyle line;
    line.width = w;
    line.cap = LineCap::Round;
    const auto litRange = [&](float width) {
        if (hi - lo <= 1.0e-4f) {
            return;
        }
        glowLine(p, at(lo), at(hi), width, k, light);
        StrokeStyle st = line;
        st.width = width;
        p.strokeLine(at(lo), at(hi), st, lit);
    };
    switch (k.track2) {
    case Track::Line:
        p.strokeLine(at(0.0f), at(1.0f), line, k.unlit);
        litRange(w);
        break;
    case Track::Groove: {
        // A channel cut into the panel: dark, shaded along its upper wall.
        const float g = w * 1.2f;
        const Rect channel = vertical ? Rect{middle - g, box.y + kThumb - g, 2.0f * g, length + 2.0f * g}
                                      : Rect{box.x + kThumb - g, middle - g, length + 2.0f * g, 2.0f * g};
        const RoundedRect shape{channel, g};
        p.fillRoundedRect(shape, darken(k.background, 0.25f));
        SoftShape wall;
        wall.sigma = g * 0.6f;
        wall.offset = {0.0f, g * 0.35f};
        wall.inset = true;
        p.fillSoftRoundedRect(shape, wall, k.shadowInk.withAlpha(0.6f));
        litRange(w * 0.8f);
        break;
    }
    case Track::Rail: {
        // A console fader's slot: two rails, a dark slot between them, and a printed scale.
        const float g = w * 0.9f;
        StrokeStyle rail;
        rail.width = 1.0f;
        const Point side = vertical ? Point{g, 0.0f} : Point{0.0f, g};
        p.strokeLine(at(0.0f) + side, at(1.0f) + side, rail, k.unlit);
        p.strokeLine(at(0.0f) - side, at(1.0f) - side, rail, k.unlit);
        StrokeStyle slot;
        slot.width = std::max(1.0f, g * 0.9f);
        slot.cap = LineCap::Round;
        p.strokeLine(at(0.0f), at(1.0f), slot, darken(k.background, 0.45f));
        StrokeStyle tick;
        tick.width = 0.8f;
        for (int i = 0; i <= 10; ++i) {
            const Point base = at(static_cast<float>(i) / 10.0f);
            const Point out = vertical ? Point{g * 2.6f, 0.0f} : Point{0.0f, g * 2.6f};
            const Point in = vertical ? Point{g * 1.6f, 0.0f} : Point{0.0f, g * 1.6f};
            p.strokeLine(base + in, base + out * (i % 5 == 0 ? 1.25f : 1.0f), tick, k.mark.scaledAlpha(0.45f));
            p.strokeLine(base - in, base - out * (i % 5 == 0 ? 1.25f : 1.0f), tick, k.mark.scaledAlpha(0.45f));
        }
        break;
    }
    case Track::Segments: {
        const int n = std::clamp(static_cast<int>(length / (w * 2.2f)), 4, 64);
        const float step = length / static_cast<float>(n);
        for (int i = 0; i < n; ++i) {
            const float t0 = static_cast<float>(i) / static_cast<float>(n);
            const float t1 = t0 + 0.7f / static_cast<float>(n);
            const float centre = (t0 + t1) * 0.5f;
            const bool on = hi - lo > 1.0e-4f && centre >= lo && centre <= hi;
            if (on) {
                glowLine(p, at(t0), at(t1), w * 1.6f, k, light, LineCap::Butt);
            }
            StrokeStyle seg;
            seg.width = w * 1.6f;
            seg.cap = LineCap::Butt;
            p.strokeLine(at(t0), at(t1), seg, on ? lit : k.unlit);
            static_cast<void>(step);
        }
        break;
    }
    case Track::Fill: {
        const float thick = std::max(w * 2.0f, across * 0.5f);
        const Rect bar = vertical ? Rect{middle - thick * 0.5f, box.y + kThumb, thick, length} : Rect{box.x + kThumb, middle - thick * 0.5f, length, thick};
        const float r = std::min(k.radius, thick * 0.5f);
        p.fillRoundedRect({bar, r}, k.unlit);
        if (hi - lo > 1.0e-4f) {
            const Rect filled = vertical ? Rect{bar.x, bar.bottom() - length * hi, thick, length * (hi - lo)}
                                         : Rect{bar.x + length * lo, bar.y, length * (hi - lo), thick};
            if (light > 0.0f) {
                SoftShape halo;
                halo.sigma = k.glowRadius;
                p.fillSoftRoundedRect({filled, r}, halo, lightPaint(k.glow, light));
            }
            p.fillRoundedRect({filled, r}, lit);
        }
        break;
    }
    }
    const Point thumb = at(value);
    switch (k.thumb) {
    case Thumb::Disc: {
        if (k.shadow > 0.0f) {
            SoftShape cast;
            cast.sigma = k.shadowRadius * 0.6f;
            cast.offset = {0.0f, k.shadowOffset * 0.6f};
            p.fillSoftCircle(thumb, kThumb, cast, k.shadowInk.withAlpha(0.7f * k.shadow));
        }
        const Color face = Color::lerp(k.cap, Color::white(), s.hovered || s.pressed ? 0.8f : 0.7f);
        p.fillCircle(thumb, kThumb, face);
        StrokeStyle edge;
        edge.width = 1.0f;
        p.strokeCircle(thumb, kThumb - 0.5f, edge, darken(k.edge, 0.2f));
        break;
    }
    case Thumb::Cap: {
        // A fader cap across the track: a ridged block with a line across its middle.
        const Size size = vertical ? Size{std::min(across * 0.9f, 30.0f), 14.0f} : Size{14.0f, std::min(across * 0.9f, 30.0f)};
        const Rect cap = Rect::fromCenter(thumb, size);
        castShadow(p, {cap, 2.0f}, k, 0.7f);
        p.fillRoundedRect({cap, 2.0f}, Paint::linear(cap.origin(), {cap.right(), cap.bottom()},
                                                       {{0.0f, brighten(k.cap, 0.3f)}, {0.5f, k.cap}, {1.0f, darken(k.cap, 0.3f)}}));
        StrokeStyle mid;
        mid.width = 1.5f;
        const Point a = vertical ? Point{cap.x + 2.0f, thumb.y} : Point{thumb.x, cap.y + 2.0f};
        const Point b = vertical ? Point{cap.right() - 2.0f, thumb.y} : Point{thumb.x, cap.bottom() - 2.0f};
        p.strokeLine(a, b, mid, s.enabled ? k.mark : k.mark.scaledAlpha(0.4f));
        break;
    }
    case Thumb::Bar: {
        StrokeStyle bar;
        bar.width = 2.0f;
        bar.cap = LineCap::Round;
        const Point half = vertical ? Point{across * 0.4f, 0.0f} : Point{0.0f, across * 0.4f};
        p.strokeLine(thumb - half, thumb + half, bar, s.enabled ? k.mark : k.mark.scaledAlpha(0.4f));
        break;
    }
    case Thumb::Glow: {
        if (light > 0.0f) {
            SoftShape halo;
            halo.sigma = k.glowRadius;
            p.fillSoftCircle(thumb, kThumb * 0.5f, halo, lightPaint(k.glow, light));
        }
        p.fillCircle(thumb, kThumb * 0.6f, Paint(lit).withEmission(0.5f));
        break;
    }
    case Thumb::None:
        break;
    }
}

// ---- toggle --------------------------------------------------------------------------------------

void paintToggle(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch) {
    static_cast<void>(scratch);
    const float t = std::clamp(s.value, 0.0f, 1.0f);
    const Color lit = litOf(s, k);
    const float light = s.enabled ? k.light : 0.0f;
    const float h = box.height;
    switch (k.switchShape) {
    case SwitchShape::Pill: {
        const RoundedRect track{box, h * 0.5f};
        if (light > 0.0f && t > 0.0f) {
            SoftShape halo;
            halo.sigma = k.glowRadius;
            p.fillSoftRoundedRect(track, halo, lightPaint(k.glow, light * t));
        }
        p.fillRoundedRect(track, Color::lerp(k.unlit, lit, t));
        const float r = h * 0.5f - 3.0f;
        const Point c{box.x + 3.0f + r + (box.width - 6.0f - 2.0f * r) * t, box.y + h * 0.5f};
        if (k.shadow > 0.0f) {
            SoftShape cast;
            cast.sigma = 1.5f;
            cast.offset = {0.0f, 1.0f};
            p.fillSoftCircle(c, r, cast, k.shadowInk.withAlpha(0.6f * k.shadow));
        }
        p.fillCircle(c, r, Color::lerp(k.cap, Color::white(), s.hovered ? 0.85f : 0.75f));
        break;
    }
    case SwitchShape::Rocker: {
        // A rocker: the half pressed in is shaded, the half standing proud is lit, and a lamp stripe
        // on the "on" half shows the state.
        const RoundedRect body{box, std::min(3.0f, h * 0.2f)};
        castShadow(p, body, k, 0.5f);
        const float split = box.x + box.width * 0.5f;
        const Rect left{box.x, box.y, split - box.x, h};
        const Rect right{split, box.y, box.right() - split, h};
        const Rect proud = t >= 0.5f ? left : right;
        const Rect pressed = t >= 0.5f ? right : left;
        p.fillRoundedRect(body, darken(k.cap, 0.2f));
        p.fillRect(proud, Paint::linear({proud.x, proud.y}, {proud.x, proud.bottom()}, {{0.0f, brighten(k.cap, 0.25f)}, {1.0f, k.cap}}));
        p.fillRect(pressed, Paint::linear({pressed.x, pressed.y}, {pressed.x, pressed.bottom()}, {{0.0f, darken(k.cap, 0.35f)}, {1.0f, darken(k.cap, 0.15f)}}));
        const Rect stripe = Rect::fromCenter(right.center(), {std::max(2.0f, right.width * 0.18f), h * 0.55f});
        if (t >= 0.5f && light > 0.0f) {
            SoftShape halo;
            halo.sigma = k.glowRadius * 0.6f;
            p.fillSoftRoundedRect({stripe, 1.0f}, halo, lightPaint(k.glow, light));
        }
        p.fillRoundedRect({stripe, 1.0f}, t >= 0.5f ? lit : k.unlit);
        StrokeStyle edge;
        edge.width = 1.0f;
        p.strokeRoundedRect({box.inset(0.5f, 0.5f), body.radii}, edge, darken(k.edge, 0.2f));
        break;
    }
    case SwitchShape::Lever: {
        // A bat-handle toggle seen from above: a nut and a lever leaning toward its state.
        const Point c{box.x + box.width * 0.5f, box.y + h * 0.5f};
        const float nut = h * 0.36f;
        p.fillCircle(c, nut, Paint::linear({c.x - nut, c.y - nut}, {c.x + nut, c.y + nut}, {{0.0f, brighten(k.cap, 0.35f)}, {1.0f, darken(k.cap, 0.35f)}}));
        StrokeStyle ring;
        ring.width = 1.0f;
        p.strokeCircle(c, nut * 0.62f, ring, darken(k.cap, 0.5f));
        const float lean = (t - 0.5f) * 2.0f;
        const Point tip{c.x + lean * box.width * 0.36f, c.y - (1.0f - std::abs(lean)) * h * 0.12f};
        StrokeStyle shaft;
        shaft.width = std::max(2.0f, h * 0.2f);
        shaft.cap = LineCap::Round;
        if (k.shadow > 0.0f) {
            p.fillSoftLine(c + Point{1.0f, 2.0f}, tip + Point{1.5f, 3.0f}, SoftStroke{shaft.width, 1.5f, LineCap::Round}, k.shadowInk.withAlpha(0.5f * k.shadow));
        }
        p.strokeLine(c, tip, shaft, Paint::linear(c, tip, {{0.0f, darken(k.cap, 0.1f)}, {1.0f, brighten(k.cap, 0.45f)}}));
        const float ball = h * 0.2f;
        p.fillCircle(tip, ball, Paint::radial(tip + kLightFrom * (ball * 0.5f), ball * 1.6f, {{0.0f, brighten(k.cap, 0.6f)}, {1.0f, darken(k.cap, 0.3f)}}));
        if (t >= 0.5f) {
            const Point lamp{box.right() - 2.0f, box.y + 3.0f};
            if (light > 0.0f) {
                SoftShape halo;
                halo.sigma = k.glowRadius * 0.6f;
                p.fillSoftCircle(lamp, 1.8f, halo, lightPaint(k.glow, light));
            }
            p.fillCircle(lamp, 2.0f, lit);
        }
        break;
    }
    case SwitchShape::Lamp: {
        // A square key with a lamp in it: lit when on, its unlit lens when off. The lens was once the
        // lit colour darkened, which a deep lit colour on a pale key left 1.5:1 from on
        // (docs/VISUAL_SYSTEM.md §13); the unlit ink is held 3:1 from the lit one.
        const RoundedRect key{box, std::min(3.0f, h * 0.2f)};
        castShadow(p, key, k, 0.5f);
        p.fillRoundedRect(key, Paint::linear({box.x, box.y}, {box.x, box.bottom()}, {{0.0f, brighten(k.cap, 0.1f)}, {1.0f, darken(k.cap, t >= 0.5f ? 0.2f : 0.08f)}}));
        const Rect lamp = Rect::fromCenter(box.center(), {box.width * 0.5f, h * 0.36f});
        if (light > 0.0f) {
            SoftShape halo;
            halo.sigma = k.glowRadius;
            p.fillSoftRoundedRect({lamp, lamp.height * 0.5f}, halo, lightPaint(k.glow, light * t));
        }
        p.fillRoundedRect({lamp, lamp.height * 0.5f}, Color::lerp(k.unlit, Paint(lit).color, t));
        StrokeStyle edge;
        edge.width = 1.0f;
        p.strokeRoundedRect({box.inset(0.5f, 0.5f), key.radii}, edge, k.edge);
        break;
    }
    case SwitchShape::Slide: {
        const RoundedRect slot{box.inset(0.0f, h * 0.18f), 2.0f};
        p.fillRoundedRect(slot, darken(k.background, 0.3f));
        const float blockW = box.width * 0.48f;
        const Rect block{box.x + (box.width - blockW) * t, box.y + h * 0.08f, blockW, h * 0.84f};
        const Rect exposed = t >= 0.5f ? Rect{slot.rect.x + 2.0f, slot.rect.y + 2.0f, block.x - slot.rect.x - 3.0f, slot.rect.height - 4.0f}
                                       : Rect{};
        if (!exposed.isEmpty()) {
            p.fillRect(exposed, lit);
        }
        castShadow(p, {block, 2.0f}, k, 0.4f);
        p.fillRoundedRect({block, 2.0f}, Paint::linear({block.x, block.y}, {block.x, block.bottom()}, {{0.0f, brighten(k.cap, 0.2f)}, {1.0f, darken(k.cap, 0.15f)}}));
        StrokeStyle grip;
        grip.width = 0.8f;
        for (int i = -1; i <= 1; ++i) {
            const float x = block.center().x + static_cast<float>(i) * 3.0f;
            p.strokeLine({x, block.y + block.height * 0.25f}, {x, block.bottom() - block.height * 0.25f}, grip, darken(k.cap, 0.45f));
        }
        break;
    }
    }
}

// ---- button --------------------------------------------------------------------------------------

void paintButton(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch) {
    const float h = box.height;
    const float r = std::min(k.radius, h * 0.5f);
    Color fill = k.key;
    if (s.enabled && s.hovered) {
        fill = brighten(fill, button::kHoverLift);
    }
    if (s.pressed) {
        fill = darken(fill, button::kPressShade);
    }
    if (!s.enabled) {
        fill = fill.scaledAlpha(0.55f);
    }
    const Color lit = litOf(s, k);
    const float light = s.enabled ? k.light : 0.0f;
    StrokeStyle edge;
    edge.width = std::max(k.border, 0.0f);
    switch (k.button) {
    case ButtonShape::Flat:
        p.fillRoundedRect({box, r}, fill);
        if (edge.width > 0.0f) {
            p.strokeRoundedRect({box.inset(edge.width * 0.5f, edge.width * 0.5f), r}, edge, k.edge);
        }
        break;
    case ButtonShape::Raised:
    case ButtonShape::Pill: {
        const float radius = k.button == ButtonShape::Pill ? h * 0.5f : r;
        castShadow(p, {box, radius}, k, s.pressed ? 0.4f : 1.0f);
        p.fillRoundedRect({box, radius}, Paint::linear({box.x, box.y}, {box.x, box.bottom()},
                                                       {{0.0f, brighten(fill, s.pressed ? 0.0f : button::kRaisedLift)},
                                                        {1.0f, darken(fill, s.pressed ? button::kPressedShade : button::kRaisedShade)}}));
        if (k.sheen > 0.0f && !s.pressed) {
            SoftShape top;
            top.sigma = h * 0.25f;
            top.offset = {0.0f, h * 0.35f};
            top.inset = true;
            p.fillSoftRoundedRect({box, radius}, top, k.highlight.withAlpha(0.12f * k.sheen));
        }
        if (edge.width > 0.0f) {
            p.strokeRoundedRect({box.inset(edge.width * 0.5f, edge.width * 0.5f), radius}, edge, k.edge);
        }
        break;
    }
    case ButtonShape::Outline: {
        // The light hugs the outline inside the button and leaves its middle dark: a halo filled
        // across the whole face washed the label out, worst when hovered (docs/VISUAL_SYSTEM.md §10).
        if (light > 0.0f) {
            SoftShape inner;
            inner.sigma = k.glowRadius * 0.6f;
            inner.inset = true;
            p.fillSoftRoundedRect({box, r}, inner, lightPaint(k.glow, light * (s.hovered ? 0.5f : 0.35f)));
        }
        p.fillRoundedRect({box, r}, lit.withAlpha(s.pressed ? button::kOutlinePress : s.hovered ? button::kOutlineHover : button::kOutlineRest));
        StrokeStyle outline;
        outline.width = std::max(1.2f, k.border);
        p.strokeRoundedRect({box.inset(outline.width * 0.5f, outline.width * 0.5f), r}, outline, light > 0.0f ? Paint(lit).withEmission(0.4f) : Paint(lit));
        break;
    }
    case ButtonShape::Glass: {
        p.fillBackdrop({box, r}, Backdrop{k.frost, 1.15f, 1.05f});
        p.fillRoundedRect({box, r}, fill.withAlpha(std::min(fill.a, 1.0f) * (s.pressed ? button::kGlassPress : button::kGlassRest)));
        p.fillRoundedRect({Rect{box.x + 1.0f, box.y + 1.0f, box.width - 2.0f, h * 0.45f}, Corners(r, r, 0.0f, 0.0f)},
                          Paint::linear({box.x, box.y}, {box.x, box.y + h * 0.45f},
                                        {{0.0f, Color(1.0f, 1.0f, 1.0f, button::kGlassSheen * k.sheen + button::kGlassGleam)},
                                         {1.0f, Color::transparent()}}));
        StrokeStyle rim;
        rim.width = 1.0f;
        p.strokeRoundedRect({box.inset(0.5f, 0.5f), r}, rim,
                            Paint::linear({box.x, box.y}, {box.right(), box.bottom()},
                                          {{0.0f, Color(1.0f, 1.0f, 1.0f, 0.45f * k.sheen + 0.1f)}, {1.0f, lit.withAlpha(0.3f)}}));
        break;
    }
    case ButtonShape::Key: {
        // A keycap: the skirt, and the top face above it, which sinks when pressed.
        castShadow(p, {box, r}, k, s.pressed ? 0.35f : 0.8f);
        p.fillRoundedRect({box, r}, darken(fill, 0.28f));
        const float lift = s.pressed ? 0.5f : 2.5f;
        const Rect top{box.x + 2.5f, box.y + 1.5f + (2.5f - lift), box.width - 5.0f, h - 6.0f};
        p.fillRoundedRect({top, std::max(r - 2.0f, 1.0f)}, Paint::linear({top.x, top.y}, {top.x, top.bottom()},
                                                                         {{0.0f, brighten(fill, button::kKeyTopLift)}, {1.0f, fill}}));
        StrokeStyle rim;
        rim.width = 0.8f;
        p.strokeRoundedRect({top.inset(0.4f, 0.4f), std::max(r - 2.0f, 1.0f)}, rim, brighten(fill, 0.25f).scaledAlpha(0.6f));
        break;
    }
    case ButtonShape::Sticker: {
        // A sticker slapped on: leaning, with a white margin and a hard little shadow.
        const Point c = box.center();
        const float lean = k.tilt * (wobble(s.seed, 7) >= 0.0f ? 1.0f : -1.0f);
        p.save();
        p.translate(c.x, c.y);
        p.rotate(lean);
        p.translate(-c.x, -c.y);
        const Rect paper = box.outset(2.0f, 2.0f);
        SoftShape cast;
        cast.sigma = 1.2f;
        cast.offset = {s.pressed ? 0.5f : 2.0f, s.pressed ? 0.8f : 2.5f};
        p.fillSoftRoundedRect({paper, 3.0f}, cast, Color(0.0f, 0.0f, 0.0f, 0.45f));
        p.fillRoundedRect({paper, 3.0f}, Color::lerp(k.highlight, Color::white(), 0.8f));
        p.fillRoundedRect({box, 2.0f}, fill);
        p.restore();
        break;
    }
    case ButtonShape::Sketch: {
        Path& path = scratch.paths[0];
        const float amount = 1.0f + 2.5f * k.roughness;
        p.fillRoundedRect({box.inset(1.0f, 1.0f).translated(wobble(s.seed, 3), wobble(s.seed, 4)), r}, fill.scaledAlpha(0.9f));
        StrokeStyle ink;
        ink.width = 1.6f;
        ink.cap = LineCap::Round;
        sketchRect(path, box.inset(1.0f, 1.0f), amount, s.seed);
        p.strokePath(path, ink, k.mark);
        ink.width = 1.0f;
        sketchRect(path, box.inset(1.5f, 1.5f), amount * 1.4f, s.seed ^ 0x3cu);
        p.strokePath(path, ink, k.mark.scaledAlpha(0.55f));
        break;
    }
    }
}

// ---- panel ---------------------------------------------------------------------------------------

void paintPanel(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, const Theme& theme, LookScratch& scratch) {
    const Color tone = s.tone != 0 ? theme.color(s.tone, k.surface) : k.surface;
    const float r = std::min(s.radius >= 0.0f ? s.radius : k.radius, std::min(box.width, box.height) * 0.5f);
    const RoundedRect shape{box, r};
    castShadow(p, shape, k);
    const float strength = k.texture * 2.0f;
    const auto period = [&](float natural) { return k.texturePeriod > 0.0f ? k.texturePeriod : natural; };
    switch (k.surfaceKind) {
    case Surface::Flat:
        p.fillRoundedRect(shape, tone);
        break;
    case Surface::Gradient:
        p.fillRoundedRect(shape, Paint::linear({box.x, box.y}, {box.x, box.bottom()},
                                               {{0.0f, brighten(tone, panel::kGradientLift)}, {1.0f, darken(tone, panel::kGradientShade)}}));
        break;
    case Surface::Glass:
        p.fillBackdrop(shape, Backdrop{k.frost, panel::kGlassFrostSaturation, panel::kGlassFrostBrightness});
        p.fillRoundedRect(shape, tone.withAlpha(std::min(tone.a, 1.0f) * panel::kGlassBody));
        p.fillRoundedRect(shape, Paint::linear({box.x, box.y}, {box.x, box.y + std::min(box.height, 120.0f)},
                                               {{0.0f, Color(1.0f, 1.0f, 1.0f, panel::kGlassSheen * k.sheen)}, {1.0f, Color::transparent()}}));
        break;
    case Surface::Brushed:
        p.fillRoundedRect(shape, Paint::linear({box.x, box.y}, {box.right(), box.bottom()},
                                               {{0.0f, brighten(tone, panel::kBrushedLift)}, {0.5f, tone}, {1.0f, darken(tone, panel::kBrushedShade)}}));
        overlay(p, shape, PatternKind::Brushed, Color(1.0f, 1.0f, 1.0f, panel::kBrushedWhite * strength), period(0.8f), 0.0f, 0.5f, s.seed);
        overlay(p, shape, PatternKind::Brushed, Color(0.0f, 0.0f, 0.0f, panel::kBrushedBlack * strength), period(0.8f), 0.0f, 0.5f, s.seed + 1u);
        break;
    case Surface::Paper:
        p.fillRoundedRect(shape, tone);
        overlay(p, shape, PatternKind::Noise, darken(tone, panel::kPaperMottleShade).withAlpha(panel::kPaperMottle * strength), period(90.0f), 0.3f,
                0.1f, s.seed);
        overlay(p, shape, PatternKind::Grain, darken(tone, panel::kPaperGrainShade).withAlpha(panel::kPaperGrain * strength), 1.0f, 0.0f, 0.5f,
                s.seed + 7u);
        break;
    case Surface::Grid:
        p.fillRoundedRect(shape, tone);
        overlay(p, shape, PatternKind::Grid, k.pattern.withAlpha(panel::kGrid * strength), period(12.0f), 0.0f, 1.0f / period(12.0f), 0);
        break;
    case Surface::Scanlines:
        p.fillRoundedRect(shape, tone);
        overlay(p, shape, PatternKind::Stripes, Color(0.0f, 0.0f, 0.0f, panel::kScanlines * strength), period(3.0f), 0.0f, 0.4f, 0);
        break;
    case Surface::Noise:
        p.fillRoundedRect(shape, tone);
        overlay(p, shape, PatternKind::Noise, brighten(tone, panel::kNoiseLift).withAlpha(panel::kNoise * strength), period(70.0f), 0.0f, 0.15f,
                s.seed);
        break;
    case Surface::Cells:
        p.fillRoundedRect(shape, tone);
        overlay(p, shape, PatternKind::Cells, k.pattern.withAlpha(panel::kCells * strength), period(26.0f), 0.0f, 0.12f, s.seed);
        break;
    case Surface::Dots:
        p.fillRoundedRect(shape, tone);
        overlay(p, shape, PatternKind::Dots, k.pattern.withAlpha(panel::kDots * strength), period(8.0f), kPi * 0.25f, 0.32f, 0);
        break;
    case Surface::Hatch:
        p.fillRoundedRect(shape, tone);
        overlay(p, shape, PatternKind::Stripes, k.pattern.withAlpha(panel::kHatch * strength), period(9.0f), kPi * 0.25f, 0.18f, 0);
        break;
    }
    if (!s.border) {
        return;
    }
    StrokeStyle line;
    line.width = std::max(k.border, 0.5f);
    const RoundedRect inside{box.inset(line.width * 0.5f, line.width * 0.5f), r};
    switch (k.edgeKind) {
    case Edge::Line:
        p.strokeRoundedRect(inside, line, k.edge);
        break;
    case Edge::Double:
        p.strokeRoundedRect(inside, line, k.edge);
        p.strokeRoundedRect({box.inset(line.width + 3.0f, line.width + 3.0f), std::max(r - 3.0f, 0.0f)}, line, k.edge.scaledAlpha(0.5f));
        break;
    case Edge::Bevel:
        p.strokeRoundedRect(inside, line,
                            Paint::linear({box.x, box.y}, {box.right(), box.bottom()},
                                          {{0.0f, brighten(tone, 0.45f)}, {0.5f, tone}, {1.0f, darken(tone, 0.5f)}}));
        break;
    case Edge::Glow: {
        const Color lit = k.lit;
        if (k.light > 0.0f) {
            SoftShape inner;
            inner.sigma = k.glowRadius;
            inner.inset = true;
            p.fillSoftRoundedRect(shape, inner, lightPaint(k.glow, 0.35f * k.light));
        }
        p.strokeRoundedRect(inside, line, Paint(lit).withEmission(0.5f));
        break;
    }
    case Edge::Rough: {
        Path& path = scratch.paths[0];
        StrokeStyle ink;
        ink.width = 1.8f;
        ink.cap = LineCap::Round;
        sketchRect(path, box.inset(1.0f, 1.0f), 1.0f + 3.0f * k.roughness, s.seed);
        p.strokePath(path, ink, k.mark);
        break;
    }
    case Edge::None:
        break;
    }
}

// ---- meter ---------------------------------------------------------------------------------------

Color panelGround(const LookTokens& k) noexcept {
    const Color top = k.surfaceKind == Surface::Glass ? k.surface.scaledAlpha(panel::kGlassBody) : k.surface;
    const Color below = k.background.withAlpha(1.0f);
    const float a = std::clamp(top.a, 0.0f, 1.0f);
    return {below.r + (top.r - below.r) * a, below.g + (top.g - below.g) * a, below.b + (top.b - below.b) * a, 1.0f};
}

bool meterGlows(const LookTokens& k, Color colour) noexcept {
    const Color ground = panelGround(k);
    const float a = std::clamp(colour.a, 0.0f, 1.0f);
    const Color cell{ground.r + (colour.r - ground.r) * a, ground.g + (colour.g - ground.g) * a, ground.b + (colour.b - ground.b) * a, 1.0f};
    return luminanceSeenWith(cell, ColorVision::Typical) > luminanceSeenWith(ground, ColorVision::Typical);
}

void paintMeter(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch) {
    static_cast<void>(scratch);
    const std::size_t channels = s.levels.size();
    if (channels == 0) {
        return;
    }
    const float gap = 2.0f;
    const float n = static_cast<float>(channels);
    const float thickness = ((s.vertical ? box.width : box.height) - gap * (n - 1.0f)) / n;
    const float light = s.enabled ? k.light : 0.0f;
    // Where on the scale each colour begins: the low colour, the high one above three quarters, and
    // the peak colour from "over" up.
    const auto colourAt = [&](float t) { return t >= s.over ? k.meterPeak : t >= 0.75f ? k.meterHigh : k.meterLow; };
    for (std::size_t c = 0; c < channels; ++c) {
        const float offset = static_cast<float>(c) * (thickness + gap);
        const Rect bar = s.vertical ? Rect{box.x + offset, box.y, thickness, box.height} : Rect{box.x, box.y + offset, box.width, thickness};
        const float level = std::clamp(s.levels[c], 0.0f, 1.0f);
        const float peak = c < s.peaks.size() ? std::clamp(s.peaks[c], 0.0f, 1.0f) : 0.0f;
        const float length = s.vertical ? bar.height : bar.width;
        const auto span = [&](float t0, float t1) {
            return s.vertical ? Rect{bar.x, bar.bottom() - length * t1, bar.width, length * (t1 - t0)}
                              : Rect{bar.x + length * t0, bar.y, length * (t1 - t0), bar.height};
        };
        switch (k.meter) {
        case MeterStyle::Bar: {
            p.fillRoundedRect({bar, 2.0f}, k.unlit);
            if (level > 0.0f) {
                const Rect filled = span(0.0f, level);
                if (light > 0.0f) {
                    SoftShape halo;
                    halo.sigma = k.glowRadius * 0.7f;
                    p.fillSoftRoundedRect({filled, 2.0f}, halo, lightPaint(colourAt(level), light * 0.7f));
                }
                const Paint gradient = s.vertical ? Paint::linear({bar.x, bar.bottom()}, {bar.x, bar.y}, {{0.0f, k.meterLow}, {0.75f, k.meterLow}, {1.0f, k.meterHigh}})
                                                  : Paint::linear({bar.x, bar.y}, {bar.right(), bar.y}, {{0.0f, k.meterLow}, {0.75f, k.meterLow}, {1.0f, k.meterHigh}});
                p.fillRoundedRect({filled, 2.0f}, gradient);
            }
            break;
        }
        case MeterStyle::Segments:
        case MeterStyle::Dots: {
            const int count = std::clamp(static_cast<int>(length / std::max(thickness * 0.55f, 4.0f)), 6, 48);
            for (int i = 0; i < count; ++i) {
                const float t0 = static_cast<float>(i) / static_cast<float>(count);
                const float t1 = static_cast<float>(i + 1) / static_cast<float>(count);
                const float centre = (t0 + t1) * 0.5f;
                const bool on = centre <= level || (peak > 0.0f && centre <= peak && centre > peak - 1.0f / static_cast<float>(count));
                const Color colour = colourAt(centre);
                // A light where it is lighter than the panel, ink where it is darker (meterGlows).
                const bool glows = meterGlows(k, colour);
                const Paint lit = glows ? Paint(colour).withEmission(kMeterEmission) : Paint(colour);
                Rect cell = span(t0, t1);
                cell = s.vertical ? cell.inset(0.0f, 0.75f) : cell.inset(0.75f, 0.0f);
                if (k.meter == MeterStyle::Dots) {
                    const float radius = std::min(cell.width, cell.height) * 0.42f;
                    if (on && glows && light > 0.0f) {
                        SoftShape halo;
                        halo.sigma = k.glowRadius * 0.5f;
                        p.fillSoftCircle(cell.center(), radius, halo, lightPaint(colour, light * 0.8f));
                    }
                    p.fillCircle(cell.center(), radius, on ? lit : Paint(colour.scaledAlpha(0.14f)));
                } else {
                    if (on && glows && light > 0.0f) {
                        SoftShape halo;
                        halo.sigma = k.glowRadius * 0.5f;
                        p.fillSoftRoundedRect({cell, 1.0f}, halo, lightPaint(colour, light * 0.7f));
                    }
                    p.fillRoundedRect({cell, 1.0f}, on ? lit : Paint(colour.scaledAlpha(0.14f)));
                }
            }
            break;
        }
        }
        if (k.meter == MeterStyle::Bar && peak > 0.0f) {
            const Color colour = peak >= s.over ? k.meterPeak : k.text;
            const Rect mark = s.vertical ? Rect{bar.x, bar.bottom() - bar.height * peak - 1.0f, bar.width, 2.0f}
                                         : Rect{bar.x + bar.width * peak - 1.0f, bar.y, 2.0f, bar.height};
            p.fillRect(mark, colour);
        }
        if (k.trackOutline > 0.0f && std::min(bar.width, bar.height) > 2.0f * k.trackOutline) {
            // The range outlined when the theme asks, as Keel's own meter does (docs/VISUAL_SYSTEM.md
            // §15): made high-contrast, a look's empty range stood as little as 1.00:1 from the panel,
            // and the border ink stands 3:1 from every ground. Inside the bar, so the gap between
            // channels stays the panel's and the look's reach is unchanged.
            StrokeStyle edge;
            edge.width = k.trackOutline;
            p.strokeRoundedRect({bar.inset(k.trackOutline * 0.5f, k.trackOutline * 0.5f), std::max(2.0f - k.trackOutline * 0.5f, 0.0f)}, edge,
                                k.borderInk);
        }
    }
}

} // namespace keel::ui::detail
