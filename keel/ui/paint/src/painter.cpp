#include <keel/ui/paint/painter.hpp>

#include <keel/base/assert.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace keel::ui {

Painter::Painter(DisplayList& list, const Rect& bounds) : list_(&list), stack_(&list.painterStack()) {
    stack_->clear();
    PainterState initial;
    initial.clip = bounds;
    stack_->push_back(initial);
}

// ---- state -----------------------------------------------------------------------------------

void Painter::save() {
    PainterState child = stack_->back();
    child.layer = false;
    stack_->push_back(child);
}

void Painter::restore() {
    if (stack_->size() <= 1) {
        KEEL_EXPECT(false && "Painter::restore without save");
        return;
    }
    const bool layer = stack_->back().layer;
    stack_->pop_back();
    if (layer) {
        Command c;
        c.kind = CommandKind::PopLayer;
        c.transform = transformIndex();
        c.clip = stack_->back().clip;
        list_->addCommand(c, {});
    }
}

void Painter::translate(float dx, float dy) { concat(Transform::translation(dx, dy)); }

void Painter::scale(float sx, float sy) { concat(Transform::scaling(sx, sy)); }

void Painter::rotate(float radians) { concat(Transform::rotation(radians)); }

void Painter::concat(const Transform& t) {
    PainterState& s = stack_->back();
    s.transform = t.then(s.transform);
    s.transformIndexed = false;
}

void Painter::clipRect(const Rect& rect) {
    PainterState& s = stack_->back();
    s.clip = s.clip.intersection(s.transform.mapBounds(rect));
}

bool Painter::isClippedOut(const Rect& localBounds) const noexcept {
    const PainterState& s = stack_->back();
    return !s.transform.mapBounds(localBounds).intersects(s.clip);
}

std::uint32_t Painter::transformIndex() {
    PainterState& s = stack_->back();
    if (!s.transformIndexed) {
        s.transformIndex = list_->addTransform(s.transform);
        s.transformIndexed = true;
    }
    return s.transformIndex;
}

bool Painter::prepare(const Rect& localBounds, Command& command, Rect& deviceBounds) {
    const PainterState& s = stack_->back();
    deviceBounds = s.transform.mapBounds(localBounds).intersection(s.clip);
    if (deviceBounds.isEmpty()) {
        ++droppedCommands_;
        return false;
    }
    command.transform = transformIndex();
    command.clip = s.clip;
    return true;
}

float Painter::strokeOutset(const StrokeStyle& style) noexcept {
    // Miter joins can reach miterLimit * width / 2 from the path; round and bevel stay within
    // the half width. Square caps extend a half width along the line.
    const float half = style.width * 0.5f;
    return style.join == LineJoin::Miter ? half * std::max(style.miterLimit, 1.0f) : half;
}

// ---- fills -----------------------------------------------------------------------------------

void Painter::fillRect(const Rect& rect, const Paint& paint) {
    if (rect.isEmpty() || !paint.isVisible()) {
        return;
    }
    Command c;
    Rect deviceBounds;
    if (!prepare(rect, c, deviceBounds)) {
        return;
    }
    c.kind = CommandKind::FillRect;
    c.paint = list_->addPaint(paint);
    c.geometry = list_->addRect(rect);
    list_->addCommand(c, deviceBounds);
}

void Painter::fillRoundedRect(const RoundedRect& rounded, const Paint& paint) {
    if (rounded.rect.isEmpty() || !paint.isVisible()) {
        return;
    }
    if (rounded.radii.isZero()) {
        fillRect(rounded.rect, paint);
        return;
    }
    Command c;
    Rect deviceBounds;
    if (!prepare(rounded.rect, c, deviceBounds)) {
        return;
    }
    c.kind = CommandKind::FillRoundedRect;
    c.paint = list_->addPaint(paint);
    c.geometry = list_->addRoundedRect(RoundedRect{rounded.rect, rounded.radii.limitedTo(rounded.rect.size())});
    list_->addCommand(c, deviceBounds);
}

void Painter::fillCircle(Point center, float radius, const Paint& paint) {
    if (radius <= 0.0f) {
        return;
    }
    fillRoundedRect(RoundedRect{Rect::fromCenter(center, {radius * 2.0f, radius * 2.0f}), radius}, paint);
}

void Painter::fillPath(const Path& path, const Paint& paint, FillRule rule) {
    if (path.empty() || !paint.isVisible()) {
        return;
    }
    const Rect bounds = path.bounds();
    Command c;
    Rect deviceBounds;
    if (!prepare(bounds, c, deviceBounds)) {
        return;
    }
    c.kind = CommandKind::FillPath;
    c.fillRule = rule;
    c.paint = list_->addPaint(paint);
    c.geometry = list_->addPath(path.verbs(), path.points());
    list_->addCommand(c, deviceBounds);
}

// ---- light and shade -------------------------------------------------------------------------

namespace {

[[nodiscard]] bool finite(Point p) noexcept { return std::isfinite(p.x) && std::isfinite(p.y); }
[[nodiscard]] bool finite(const Rect& r) noexcept {
    return std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.width) && std::isfinite(r.height);
}

// The widest blur a recording can ask for, in its own units: beyond this a blur is a wash, and the
// renderer's passes are budgeted for it (docs/VISUAL_SYSTEM.md §3).
constexpr float kMaxBlur = 256.0f;

} // namespace

void Painter::fillSoftRoundedRect(const RoundedRect& shape, const SoftShape& soft, const Paint& paint) {
    if (!finite(shape.rect) || shape.rect.width < 0.0f || shape.rect.height < 0.0f || !paint.isVisible() ||
        !std::isfinite(soft.sigma) || !std::isfinite(soft.spread) || !finite(soft.offset)) {
        return;
    }
    SoftShape s = soft;
    s.sigma = std::clamp(s.sigma, 0.0f, kMaxBlur);
    // A point with a spread is a disc, so only an inset needs area of its own.
    if (s.inset ? shape.rect.isEmpty() : (shape.rect.isEmpty() && s.spread <= 0.0f)) {
        return;
    }
    const float reach = s.reach();
    const Rect bounds = s.inset ? shape.rect : shape.rect.outset(reach, reach);
    Command c;
    Rect deviceBounds;
    if (!prepare(bounds, c, deviceBounds)) {
        return;
    }
    c.kind = CommandKind::FillSoftRoundedRect;
    c.paint = list_->addPaint(paint);
    c.geometry = list_->addSoftShape(SoftShapeDraw{RoundedRect{shape.rect, shape.radii.limitedTo(shape.rect.size())}, s});
    list_->addCommand(c, deviceBounds);
}

void Painter::fillSoftCircle(Point center, float radius, const SoftShape& soft, const Paint& paint) {
    if (!(radius >= 0.0f)) {
        return;
    }
    fillSoftRoundedRect(RoundedRect{Rect::fromCenter(center, {radius * 2.0f, radius * 2.0f}), radius}, soft, paint);
}

namespace {

[[nodiscard]] bool finite(const SoftStroke& s) noexcept { return std::isfinite(s.width) && std::isfinite(s.sigma); }

[[nodiscard]] SoftStroke sanitized(SoftStroke s) noexcept {
    s.width = std::clamp(s.width, 0.0f, kMaxBlur);
    s.sigma = std::clamp(s.sigma, 0.0f, kMaxBlur);
    return s;
}

} // namespace

void Painter::fillSoftLine(Point from, Point to, const SoftStroke& stroke, const Paint& paint) {
    if (!finite(from) || !finite(to) || !finite(stroke) || !paint.isVisible()) {
        return;
    }
    const SoftStroke s = sanitized(stroke);
    const float reach = s.reach() + (s.cap == LineCap::Butt ? 0.0f : 0.5f * s.width);
    const Rect bounds = Rect::fromLTRB(std::min(from.x, to.x), std::min(from.y, to.y), std::max(from.x, to.x), std::max(from.y, to.y))
                            .outset(reach, reach);
    Command c;
    Rect deviceBounds;
    if (!prepare(bounds, c, deviceBounds)) {
        return;
    }
    SoftStrokeDraw draw;
    draw.a = from;
    draw.b = to;
    draw.stroke = s;
    c.kind = CommandKind::FillSoftStroke;
    c.paint = list_->addPaint(paint);
    c.geometry = list_->addSoftStroke(draw);
    list_->addCommand(c, deviceBounds);
}

void Painter::fillSoftArc(Point center, float radius, float start, float sweep, const SoftStroke& stroke, const Paint& paint) {
    if (!finite(center) || !std::isfinite(radius) || !std::isfinite(start) || !std::isfinite(sweep) || !finite(stroke) ||
        !(radius > 0.0f) || sweep == 0.0f || !paint.isVisible()) {
        return;
    }
    const SoftStroke s = sanitized(stroke);
    // The whole circle bounds the arc: an arc of most of a turn covers nearly all of it anyway.
    const float reach = radius + s.reach() + (s.cap == LineCap::Butt ? 0.0f : 0.5f * s.width);
    Command c;
    Rect deviceBounds;
    if (!prepare(Rect::fromCenter(center, {reach * 2.0f, reach * 2.0f}), c, deviceBounds)) {
        return;
    }
    SoftStrokeDraw draw;
    draw.arc = true;
    draw.a = center;
    draw.radius = radius;
    draw.start = start;
    draw.sweep = std::clamp(sweep, -2.0f * std::numbers::pi_v<float>, 2.0f * std::numbers::pi_v<float>);
    draw.stroke = s;
    c.kind = CommandKind::FillSoftStroke;
    c.paint = list_->addPaint(paint);
    c.geometry = list_->addSoftStroke(draw);
    list_->addCommand(c, deviceBounds);
}

void Painter::fillBackdrop(const RoundedRect& shape, const Backdrop& backdrop) {
    if (!finite(shape.rect) || shape.rect.isEmpty() || !std::isfinite(backdrop.sigma) || !std::isfinite(backdrop.saturation) ||
        !std::isfinite(backdrop.brightness)) {
        return;
    }
    Command c;
    Rect deviceBounds;
    if (!prepare(shape.rect, c, deviceBounds)) {
        return;
    }
    Backdrop b = backdrop;
    b.sigma = std::clamp(b.sigma, 0.0f, kMaxBlur);
    b.saturation = std::clamp(b.saturation, 0.0f, 4.0f);
    b.brightness = std::clamp(b.brightness, 0.0f, 4.0f);
    c.kind = CommandKind::Backdrop;
    c.geometry = list_->addBackdrop(BackdropDraw{RoundedRect{shape.rect, shape.radii.limitedTo(shape.rect.size())}, b});
    list_->addCommand(c, deviceBounds);
}

// ---- strokes ---------------------------------------------------------------------------------

void Painter::strokePath(const Path& path, const StrokeStyle& style, const Paint& paint) {
    if (path.empty() || style.width <= 0.0f || !paint.isVisible()) {
        return;
    }
    const float outset = strokeOutset(style);
    const Rect bounds = path.bounds().outset(outset, outset);
    Command c;
    Rect deviceBounds;
    if (!prepare(bounds, c, deviceBounds)) {
        return;
    }
    c.kind = CommandKind::StrokePath;
    c.paint = list_->addPaint(paint);
    c.geometry = list_->addPath(path.verbs(), path.points());
    c.stroke = list_->addStroke(style);
    list_->addCommand(c, deviceBounds);
}

void Painter::strokeLine(Point from, Point to, const StrokeStyle& style, const Paint& paint) {
    Path& path = list_->scratchPath();
    path.clear();
    path.addLine(from, to);
    strokePath(path, style, paint);
}

void Painter::strokeRect(const Rect& rect, const StrokeStyle& style, const Paint& paint) {
    Path& path = list_->scratchPath();
    path.clear();
    path.addRect(rect);
    strokePath(path, style, paint);
}

// Rounded rectangles and circles keep their geometry: the renderer draws their outlines as
// signed-distance rings (no coverage mask, whatever their size) and falls back to a stroked path
// only for gradients, bevel joins or non-uniform transforms.
void Painter::strokeRoundedRect(const RoundedRect& rounded, const StrokeStyle& style, const Paint& paint) {
    if (rounded.rect.width < 0.0f || rounded.rect.height < 0.0f || style.width <= 0.0f || !paint.isVisible()) {
        return;
    }
    const float outset = strokeOutset(style);
    Command c;
    Rect deviceBounds;
    if (!prepare(rounded.rect.outset(outset, outset), c, deviceBounds)) {
        return;
    }
    c.kind = CommandKind::StrokeRoundedRect;
    c.paint = list_->addPaint(paint);
    c.geometry = list_->addRoundedRect(RoundedRect{rounded.rect, rounded.radii.limitedTo(rounded.rect.size())});
    c.stroke = list_->addStroke(style);
    list_->addCommand(c, deviceBounds);
}

void Painter::strokeCircle(Point center, float radius, const StrokeStyle& style, const Paint& paint) {
    if (radius <= 0.0f) {
        return;
    }
    strokeRoundedRect(RoundedRect{Rect::fromCenter(center, {radius * 2.0f, radius * 2.0f}), radius}, style, paint);
}

// ---- text ------------------------------------------------------------------------------------

void Painter::drawGlyphs(const GlyphRun& run, const Paint& paint) {
    if (run.glyphs.empty() || run.font == 0 || run.sizePx <= 0.0f || !paint.isVisible()) {
        return;
    }
    Command c;
    Rect deviceBounds;
    if (!prepare(run.bounds, c, deviceBounds)) {
        return;
    }
    c.kind = CommandKind::DrawGlyphs;
    c.paint = list_->addPaint(paint);
    c.geometry = list_->addGlyphRun(run);
    list_->addCommand(c, deviceBounds);
}

// ---- images and layers -----------------------------------------------------------------------

void Painter::drawImage(ImageId image, const Rect& dest, const Rect& source, float opacity) {
    if (image == kNoImage || dest.isEmpty() || source.isEmpty() || opacity <= 0.0f) {
        return;
    }
    Command c;
    Rect deviceBounds;
    if (!prepare(dest, c, deviceBounds)) {
        return;
    }
    c.kind = CommandKind::DrawImage;
    c.geometry = list_->addImage(ImageDraw{image, source, dest, std::min(opacity, 1.0f), deviceBounds});
    list_->addCommand(c, deviceBounds);
}

void Painter::saveLayer(const Rect& bounds, float opacity) { saveLayer(bounds, opacity, LayerEffect{}); }

void Painter::saveLayer(const Rect& bounds, float opacity, const LayerEffect& effect) {
    LayerEffect e = effect;
    if (!std::isfinite(e.radius) || !std::isfinite(e.strength) || !std::isfinite(e.emission) || !finite(e.offset)) {
        e = LayerEffect{}; // a malformed effect composites the layer as it is
    }
    if (e.kind == LayerEffectKind::Vision && (e.vision == ColorVision::Typical || e.vision >= ColorVision::Count)) {
        e = LayerEffect{}; // typical eyes see the layer as it is
    }
    e.radius = std::clamp(e.radius, 0.0f, kMaxBlur);
    e.strength = std::clamp(e.strength, 0.0f, 4.0f);
    e.emission = std::clamp(e.emission, 0.0f, 1.0f);
    e.color = e.color.clamped();
    save();
    stack_->back().layer = true;
    Command c;
    c.kind = CommandKind::PushLayer;
    c.transform = transformIndex();
    c.clip = stack_->back().clip;
    c.geometry = list_->addLayer(LayerInfo{bounds, std::clamp(opacity, 0.0f, 1.0f), e});
    // What the effect can paint counts toward the list's content; the content itself is counted as
    // it is drawn.
    Rect reach;
    if (e.kind != LayerEffectKind::None) {
        const float r = e.reach();
        reach = stack_->back().transform.mapBounds(bounds.outset(r, r)).intersection(c.clip);
    }
    list_->addCommand(c, reach);
    clipRect(bounds);
}

} // namespace keel::ui
