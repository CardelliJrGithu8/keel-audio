#include <keel/ui/paint/image_store.hpp>
#include <keel/ui/widgets/artwork.hpp>
#include <keel/ui/widgets/looks.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace keel::ui::artwork {
namespace {
constexpr float kStart = std::numbers::pi_v<float> * 0.75f;
constexpr float kSweep = std::numbers::pi_v<float> * 1.5f;
float bounded(float v, float lo, float hi, float fallback) {
    return std::clamp(std::isfinite(v) ? v : fallback, lo, hi);
}
bool valid(Rect r) {
    return std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.width) && std::isfinite(r.height) &&
           r.width > 0.0f && r.height > 0.0f && std::isfinite(r.right()) && std::isfinite(r.bottom());
}
struct Picture {
    Rect source;
    bool available = false;
};
Picture picture(Painter& p, Image image) {
    const ImageStore* store = p.imageStore();
    if (store == nullptr || !valid(image.crop) || image.crop.x < 0.0f || image.crop.y < 0.0f ||
        image.crop.x >= 1.0f || image.crop.y >= 1.0f || image.crop.width > 1.0f - image.crop.x ||
        image.crop.height > 1.0f - image.crop.y) {
        return {};
    }
    const auto* pixels = store->pixels(image.id);
    if (pixels == nullptr) {
        return {};
    }
    const float w = static_cast<float>(pixels->width());
    const float h = static_cast<float>(pixels->height());
    return {{image.crop.x * w, image.crop.y * h, image.crop.width * w, image.crop.height * h},
            store->status(image.id).ok()};
}
bool enabled(const Theme& t) {
    return bounded(t.metric(kEnabled, 1.0f), 0.0f, 1.0f, 1.0f) > 0.0f;
}
Color controlLit(const Theme& t, const LookState& s) {
    const Color lit = s.enabled ? look::effectiveInk(t, look::ink::kLit) : t.color(theme::kColorTextMuted);
    return s.enabled && (s.hovered || s.pressed) ? Color::lerp(lit, Color::white(), s.pressed ? 0.20f : 0.10f)
                                                 : lit;
}
void materialThumb(Painter& p, Image image, const Rect& body, float radius, bool vertical, const LookState& s,
                   const Theme& t) {
    const float smallest = std::min(body.width, body.height);
    const float edgeWidth = std::min(s.enabled && s.pressed ? 2.0f : 1.0f, smallest * 0.2f);
    const Color cap = look::effectiveInk(t, look::ink::kCap);
    const Color edge =
        s.enabled && (s.hovered || s.pressed) ? controlLit(t, s) : look::effectiveInk(t, look::ink::kEdge);
    const auto underlay = [&] {
        p.fillRoundedRect(body, radius, s.enabled ? cap : t.color(theme::kColorTextMuted));
    };
    underlay();
    // A rectangular material well fits inside the rounded native thumb, including an opaque
    // image's corners. For a circular thumb, 0.3 of its radius is beyond the inscribed-square inset.
    const float inset = std::max(edgeWidth, radius * 0.30f);
    const Rect well = body.inset(inset, inset);
    const Picture pic = enabled(t) && valid(well) ? picture(p, image) : Picture{};
    if (valid(pic.source)) {
        p.drawImage(image.id, well, coverCrop(pic.source, well.size()), s.enabled ? 1.0f : 0.45f);
        // Keep refused ids observed so atlas recovery damages the owning control. The native
        // underlay is present on first refusal; subsequent refused frames cover the recorded image.
        if (!pic.available) {
            underlay();
        }
    }
    StrokeStyle border;
    border.width = edgeWidth;
    p.strokeRoundedRect(
        {body.inset(edgeWidth * 0.5f, edgeWidth * 0.5f), std::max(0.0f, radius - edgeWidth * 0.5f)}, border,
        edge);
    // A two-tone index stays visible over either a light or a dark material. It crosses the travel
    // axis, so the value is a precise native line rather than a feature guessed from a photograph.
    const float cross = vertical ? body.width : body.height;
    const float markWidth = std::min(2.0f, smallest * 0.20f);
    const float half = std::max(0.0f, cross * 0.30f - markWidth);
    const Point c = body.center();
    const Point delta = vertical ? Point{half, 0.0f} : Point{0.0f, half};
    const Color mark = look::effectiveInk(t, look::ink::kPointer);
    const float brightness = 0.2126f * mark.r + 0.7152f * mark.g + 0.0722f * mark.b;
    const Color contrast = brightness > 0.5f ? Color::black() : Color::white();
    StrokeStyle line;
    line.width = markWidth + std::min(2.0f, smallest * 0.20f);
    line.cap = LineCap::Round;
    p.strokeLine(c - delta, c + delta, line, contrast);
    line.width = markWidth;
    p.strokeLine(c - delta, c + delta, line, mark);
}
} // namespace

Rect coverCrop(const Rect& source, Size destination) noexcept {
    if (!valid(source) || !(destination.width > 0.0f) || !(destination.height > 0.0f) ||
        !std::isfinite(destination.width) || !std::isfinite(destination.height)) {
        return {};
    }
    // Double precision keeps finite extreme input ratios from overflowing intermediate floats.
    const double fit = std::min(static_cast<double>(source.width) / destination.width,
                                static_cast<double>(source.height) / destination.height);
    const float w = static_cast<float>(destination.width * fit);
    const float h = static_cast<float>(destination.height * fit);
    return {source.x + (source.width - w) * 0.5f, source.y + (source.height - h) * 0.5f, w, h};
}

void KnobLook::paint(Painter& p, LookPart part, const Rect& box, const LookState& s, const Theme& t,
                     LookScratch& scratch) const {
    if (!paints(part) || !valid(box)) {
        return;
    }
    const float r = std::min(box.width, box.height) * 0.5f;
    if (r < 4.0f) {
        return;
    }
    const Point c = box.center();
    const float body = r * bounded(style_.bodyRatio, 0.35f, 0.85f, 0.74f);
    const float width =
        std::min(bounded(t.metric(look::metric::kScaleWidth, 3.0f), 1.0f, 6.0f, 3.0f), r * 0.12f);
    const float outlineWidth = bounded(t.metric(theme::kMetricTrackOutline, 0.0f), 0.0f, r * 0.1f, 0.0f);
    const float track = r - width * 0.5f - 1.0f - outlineWidth;
    const float value = bounded(s.value, 0.0f, 1.0f, 0.0f);
    const float origin = bounded(s.origin, 0.0f, 1.0f, 0.0f);
    const float alpha = s.enabled ? 1.0f : 0.45f;
    Color lit = look::effectiveInk(t, look::ink::kLit).scaledAlpha(alpha);
    if (s.enabled && (s.hovered || s.pressed)) {
        lit = Color::lerp(lit, Color::white(), s.pressed ? 0.2f : 0.1f);
    }
    StrokeStyle arc;
    arc.width = width;
    arc.cap = LineCap::Round;
    Path& path = scratch.paths[0];
    path.clear();
    path.addArc(c, track, kStart, kSweep);
    if (outlineWidth > 0.0f) {
        StrokeStyle edge = arc;
        edge.width += outlineWidth * 2.0f;
        p.strokePath(path, edge, t.color(theme::kColorBorder));
    }
    p.strokePath(path, arc, look::effectiveInk(t, look::ink::kUnlit).scaledAlpha(alpha));
    if (value != origin) {
        path.clear();
        path.addArc(c, track, kStart + kSweep * std::min(value, origin), kSweep * std::abs(value - origin));
        p.strokePath(path, arc, lit);
    }
    // A renderer can refuse an id for the first time after recording this frame. Keep a vector
    // body underneath even while status is optimistic, so that first refusal never leaves a hole.
    const auto vectorBody = [&] {
        p.fillCircle(c, body, look::effectiveInk(t, look::ink::kCap));
        StrokeStyle edge;
        edge.width = 1.0f;
        p.strokeCircle(c, body - 0.5f, edge, look::effectiveInk(t, look::ink::kEdge));
    };
    vectorBody();
    const Picture pic = enabled(t) ? picture(p, image_) : Picture{};
    if (valid(pic.source)) {
        // Retain the draw on atlas refusal. ImageStore notifications can then damage this element
        // when a different renderer or newly freed atlas accepts the id. Vector fallback covers it.
        const Rect dest = Rect::fromCenter(c, {body * 2.0f, body * 2.0f});
        p.drawImage(image_.id, dest, coverCrop(pic.source, dest.size()), alpha);
    }
    if (!pic.available && valid(pic.source)) {
        vectorBody();
    }
    const float angle = kStart + kSweep * value;
    const Point dir{std::cos(angle), std::sin(angle)};
    const Color mark = look::effectiveInk(t, look::ink::kPointer).scaledAlpha(alpha);
    // A contrasting outer stroke plus the theme's mark: light and dark caps can show the pointer
    // without baking a value into the source art.
    const float brightness = 0.2126f * mark.r + 0.7152f * mark.g + 0.0722f * mark.b;
    const Color outline = (brightness > 0.5f ? Color::black() : Color::white()).withAlpha(alpha);
    if (style_.indicator == Indicator::Dot) {
        const Point at = c + dir * (body * 0.69f);
        const float dot = std::min(std::max(1.3f, r * 0.065f), body * 0.18f);
        p.fillCircle(at, dot + std::min(1.0f, r * 0.1f), outline);
        p.fillCircle(at, dot, mark);
    } else {
        StrokeStyle line;
        line.width = std::min(std::max(1.6f, r * 0.055f), r * 0.15f);
        line.cap = LineCap::Round;
        const Point from = c + dir * (body * 0.3f), to = c + dir * (body * 0.77f);
        StrokeStyle edge = line;
        edge.width += std::min(2.0f, r * 0.2f);
        p.strokeLine(from, to, edge, outline);
        p.strokeLine(from, to, line, mark);
    }
}

void SliderLook::paint(Painter& p, LookPart part, const Rect& box, const LookState& s, const Theme& t,
                       LookScratch&) const {
    if (!paints(part) || !valid(box)) {
        return;
    }
    constexpr float inset = 7.0f; // Slider::kThumbRadius: also its valueAt/dragExtent endpoint inset
    const float along = s.vertical ? box.height : box.width;
    const float across = s.vertical ? box.width : box.height;
    if (along < inset * 2.0f) {
        p.fillRoundedRect(box, std::min(along, across) * 0.25f, t.color(theme::kColorTextMuted));
        return;
    }
    const float length = std::max(along - inset * 2.0f, 1.0f);
    const auto at = [&](float value) {
        return s.vertical ? Point{box.center().x, box.y + inset + length * (1.0f - value)}
                          : Point{box.x + inset + length * value, box.center().y};
    };
    const float value = bounded(s.value, 0.0f, 1.0f, 0.0f);
    const float origin = bounded(s.origin, 0.0f, 1.0f, 0.0f);
    const float railWidth =
        std::min(across * 0.25f, bounded(t.metric(look::metric::kScaleWidth, 3.0f), 1.0f, 6.0f, 3.0f));
    const Rect rail = s.vertical ? Rect{box.center().x - railWidth * 0.5f, box.y + inset, railWidth, length}
                                 : Rect{box.x + inset, box.center().y - railWidth * 0.5f, length, railWidth};
    if (valid(rail)) {
        p.fillRoundedRect(rail, railWidth * 0.5f, look::effectiveInk(t, look::ink::kUnlit));
        const float outline =
            bounded(t.metric(theme::kMetricTrackOutline, 0.0f), 0.0f, railWidth * 0.5f, 0.0f);
        if (outline > 0.0f) {
            StrokeStyle edge;
            edge.width = outline;
            p.strokeRoundedRect({rail.inset(outline * 0.5f, outline * 0.5f),
                                 std::max(0.0f, railWidth * 0.5f - outline * 0.5f)},
                                edge, t.color(theme::kColorBorder));
        }
        const Point a = at(std::min(value, origin)), b = at(std::max(value, origin));
        const Rect fill =
            s.vertical ? Rect{rail.x, b.y, rail.width, a.y - b.y} : Rect{a.x, rail.y, b.x - a.x, rail.height};
        if (valid(fill)) {
            p.fillRoundedRect(fill, railWidth * 0.5f, controlLit(t, s));
        }
        StrokeStyle notch;
        notch.width = std::min(1.0f, across * 0.1f);
        const float half = std::min(across * 0.25f, railWidth + 2.0f);
        const Point delta = s.vertical ? Point{half, 0.0f} : Point{0.0f, half};
        p.strokeLine(at(origin) - delta, at(origin) + delta, notch, look::effectiveInk(t, look::ink::kMark));
    }
    // The native minimum travel is 1 DIP even on a 14 DIP face. Its far endpoint then has only
    // 6 DIP of clearance: shrink the thumb for that tighter end without moving the value marker.
    const float endpointClearance = std::min(inset, along - inset - length);
    const float thumbAlong =
        std::min(endpointClearance * 2.0f, bounded(style_.thumbLength, 2.0f, 14.0f, 12.0f));
    const float thumbAcross = std::min(across, bounded(style_.thumbWidth, 2.0f, 48.0f, 20.0f));
    const Size thumb = s.vertical ? Size{thumbAcross, thumbAlong} : Size{thumbAlong, thumbAcross};
    const Rect body = Rect::fromCenter(at(value), thumb);
    materialThumb(p, image_, body, std::min(2.0f, std::min(thumb.width, thumb.height) * 0.2f), s.vertical, s,
                  t);
}

void ToggleLook::paint(Painter& p, LookPart part, const Rect& box, const LookState& s, const Theme& t,
                       LookScratch&) const {
    if (!paints(part) || !valid(box)) {
        return;
    }
    const float radius = std::min(box.width, box.height) * 0.5f;
    const Color track = s.checked ? controlLit(t, s) : look::effectiveInk(t, look::ink::kUnlit);
    p.fillRoundedRect(box, radius, track);
    StrokeStyle edge;
    edge.width = std::min(bounded(t.metric(theme::kMetricBorder, 1.0f), 1.0f, 3.0f, 1.0f), radius * 0.3f);
    p.strokeRoundedRect(
        {box.inset(edge.width * 0.5f, edge.width * 0.5f), std::max(0.0f, radius - edge.width * 0.5f)}, edge,
        look::effectiveInk(t, look::ink::kEdge));
    // Match Toggle's fixed 3 DIP padding and native thumb radius, not a separate hit geometry.
    const float padding = std::min(3.0f, radius * 0.3f);
    const float nativeRadius = std::max(0.0f, radius - padding);
    const float travel = std::max(0.0f, box.width - padding * 2.0f - nativeRadius * 2.0f);
    const Point c{box.x + padding + nativeRadius +
                      travel * bounded(s.value, 0.0f, 1.0f, s.checked ? 1.0f : 0.0f),
                  box.center().y};
    const float bodyRadius = nativeRadius * bounded(style_.thumbRatio, 0.5f, 1.0f, 0.90f);
    if (bodyRadius > 0.0f) {
        materialThumb(p, image_, Rect::fromCenter(c, {bodyRadius * 2.0f, bodyRadius * 2.0f}), bodyRadius,
                      false, s, t);
    }
}

void ButtonLook::paint(Painter& p, LookPart part, const Rect& box, const LookState& s, const Theme& t,
                       LookScratch&) const {
    if (!paints(part) || !valid(box)) {
        return;
    }
    const float maxRadius = std::min(box.width, box.height) * 0.5f;
    const float radius = bounded(t.metric(theme::kMetricRadius, 6.0f), 0.0f, maxRadius, 6.0f);
    const Color face =
        (s.enabled ? t.color(theme::kColorSurfaceRaised)
                   : Color::lerp(t.color(theme::kColorBackground), t.color(theme::kColorSurfaceRaised), 0.5f))
            .withAlpha(1.0f);
    const auto underlay = [&] { p.fillRoundedRect(box, radius, face); };
    underlay();
    const float pad = std::max(radius, bounded(style_.padding, 0.0f, maxRadius, 4.0f));
    const Rect well = box.inset(pad, pad);
    const float feedback = !s.enabled ? 0.45f : (s.pressed ? 0.60f : (s.hovered ? 0.80f : 1.0f));
    const float opacity = bounded(style_.opacity, 0.0f, 0.25f, 0.18f) *
                          bounded(t.metric(kStrength, 1.0f), 0.0f, 1.0f, 1.0f) * feedback;
    const Picture pic = enabled(t) && valid(well) && opacity > 0.0f ? picture(p, image_) : Picture{};
    if (valid(pic.source)) {
        if (!pic.available) {
            // Keep image observation/upload without compositing fractional-edge coverage twice.
            p.saveLayer(well, 0.0f);
        }
        p.drawImage(image_.id, well, coverCrop(pic.source, well.size()), opacity);
        if (!pic.available) {
            p.restore();
        }
    }
    if (s.enabled && (s.hovered || s.pressed)) {
        p.fillRoundedRect(box, radius, t.color(s.pressed ? theme::kColorPressed : theme::kColorHover));
    }
    StrokeStyle edge;
    edge.width = std::min(bounded(t.metric(theme::kMetricBorder, 1.0f), 0.0f, 8.0f, 1.0f), maxRadius);
    if (edge.width > 0.0f) {
        p.strokeRoundedRect(
            {box.inset(edge.width * 0.5f, edge.width * 0.5f), std::max(0.0f, radius - edge.width * 0.5f)},
            edge, t.color(theme::kColorBorder));
    }
}

void PanelLook::paint(Painter& p, LookPart part, const Rect& box, const LookState& s, const Theme& t,
                      LookScratch&) const {
    if (!paints(part) || !valid(box)) {
        return;
    }
    const float maxRadius = std::min(box.width, box.height) * 0.5f;
    const float radius =
        bounded(s.radius < 0.0f ? t.metric(theme::kMetricRadius, 6.0f) : s.radius, 0.0f, maxRadius, 6.0f);
    p.fillRoundedRect(box, radius, t.color(s.tone));
    const float pad = std::max(radius, bounded(style_.padding, 0.0f, maxRadius, 8.0f));
    const Rect well = box.inset(pad, pad);
    const float opacity =
        bounded(style_.opacity, 0.0f, 1.0f, 0.18f) * bounded(t.metric(kStrength, 1.0f), 0.0f, 1.0f, 1.0f);
    const Picture pic = enabled(t) ? picture(p, image_) : Picture{};
    if (valid(well) && valid(pic.source) && opacity > 0.0f) {
        p.drawImage(image_.id, well, coverCrop(pic.source, well.size()), opacity);
        if (!pic.available) {
            p.fillRect(well, t.color(s.tone));
        }
    }
    if (s.border) {
        StrokeStyle edge;
        edge.width = std::min(bounded(t.metric(theme::kMetricBorder, 1.0f), 0.0f, 8.0f, 1.0f), maxRadius);
        p.strokeRoundedRect(
            {box.inset(edge.width * 0.5f, edge.width * 0.5f), std::max(0.0f, radius - edge.width * 0.5f)},
            edge, t.color(theme::kColorBorder));
    }
}
} // namespace keel::ui::artwork
