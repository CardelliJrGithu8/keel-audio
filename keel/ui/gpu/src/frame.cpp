#include "frame.hpp"

#include <keel/base/assert.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

namespace keel::ui::gpu::detail {

namespace {

constexpr std::int32_t kCacheableSide = 512; ///< masks up to this size are kept across frames
constexpr float kTolerance = 0.1f;            ///< flattening tolerance in device pixels

std::uint64_t mix(std::uint64_t h, std::uint64_t v) noexcept {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h;
}

std::uint64_t mixFloat(std::uint64_t h, float v) noexcept { return mix(h, std::bit_cast<std::uint32_t>(v)); }

void setRect(float* out, const Rect& r) noexcept {
    out[0] = r.x;
    out[1] = r.y;
    out[2] = r.width;
    out[3] = r.height;
}

void setRect(float* out, const IntRect& r) noexcept { setRect(out, r.toRect()); }

[[nodiscard]] float finiteOr(float v, float fallback) noexcept { return std::isfinite(v) ? v : fallback; }

void setColor(float* out, const Color& c) noexcept {
    const Color pm = c.clamped().premultiplied();
    out[0] = pm.r;
    out[1] = pm.g;
    out[2] = pm.b;
    out[3] = pm.a;
}

// Corner radii in device pixels under an axis-aligned transform of scale `s`: a mirrored axis
// swaps the corners it mirrors.
Corners deviceRadii(const Corners& radii, const Transform& t, float s) noexcept {
    Corners out{radii.topLeft * s, radii.topRight * s, radii.bottomRight * s, radii.bottomLeft * s};
    if (t.isAxisAligned()) {
        if (t.a < 0.0f) {
            std::swap(out.topLeft, out.topRight);
            std::swap(out.bottomLeft, out.bottomRight);
        }
        if (t.d < 0.0f) {
            std::swap(out.topLeft, out.bottomLeft);
            std::swap(out.topRight, out.bottomRight);
        }
    }
    return out;
}

void setRadii(float* out, const Corners& c) noexcept {
    out[0] = c.topLeft;
    out[1] = c.topRight;
    out[2] = c.bottomRight;
    out[3] = c.bottomLeft;
}

} // namespace

std::uint32_t blurDownsample(float sigmaPixels) noexcept {
    if (sigmaPixels > 32.0f) {
        return 8;
    }
    if (sigmaPixels > 16.0f) {
        return 4;
    }
    if (sigmaPixels > 8.0f) {
        return 2;
    }
    return 1;
}

Rect FrameBuilder::deviceClip(const Rect& clip) const noexcept {
    // Clips are recorded in list space; the list maps to device space by the uniform scale.
    return clip.scaled(scale_).translated(-origin_.x, -origin_.y).intersection(targetBounds_.toRect());
}

void FrameBuilder::beginDraw(Frame& frame) {
    if (!drawing_) {
        drawStart_ = static_cast<std::uint32_t>(frame.instances.size());
        drawing_ = true;
    }
}

void FrameBuilder::endDraw(Frame& frame) {
    if (drawing_) {
        const std::uint32_t count = static_cast<std::uint32_t>(frame.instances.size()) - drawStart_;
        if (count > 0) {
            frame.steps.push_back(Step{StepKind::Draw, drawStart_, count, 0});
            ++frame.stats.drawCalls;
        }
        drawing_ = false;
    }
}

std::uint32_t FrameBuilder::rampFor(const Paint& paint, Frame& frame) {
    std::uint64_t key = static_cast<std::uint64_t>(paint.stops.size());
    for (const GradientStop& s : paint.stops) {
        key = mixFloat(key, s.offset);
        key = mixFloat(key, s.color.r);
        key = mixFloat(key, s.color.g);
        key = mixFloat(key, s.color.b);
        key = mixFloat(key, s.color.a);
    }
    for (std::uint32_t i = 0; i < rampKeys_.size(); ++i) {
        if (rampKeys_[i] == key) {
            return i;
        }
    }
    if (frame.rampRows >= kMaxRamps) {
        return 0; // beyond the per-frame budget: documented limit
    }
    rampKeys_.push_back(key);
    const std::uint32_t row = frame.rampRows++;
    frame.ramps.resize(static_cast<std::size_t>(frame.rampRows) * kRampWidth * 4);
    std::uint8_t* out = frame.ramps.data() + static_cast<std::size_t>(row) * kRampWidth * 4;
    const std::uint32_t n = paint.stops.size();
    for (std::uint32_t x = 0; x < kRampWidth; ++x) {
        const float t = static_cast<float>(x) / static_cast<float>(kRampWidth - 1);
        Color c;
        if (n == 0) {
            c = Color::transparent();
        } else if (n == 1 || t <= paint.stops[0].offset) {
            c = paint.stops[0].color;
        } else if (t >= paint.stops[n - 1].offset) {
            c = paint.stops[n - 1].color;
        } else {
            std::uint32_t i = 0;
            while (i + 1 < n && paint.stops[i + 1].offset < t) {
                ++i;
            }
            const GradientStop& a = paint.stops[i];
            const GradientStop& b = paint.stops[std::min(i + 1, n - 1)];
            const float span = b.offset - a.offset;
            const float u = span > 1.0e-6f ? (t - a.offset) / span : 0.0f;
            c = Color::lerp(a.color, b.color, std::clamp(u, 0.0f, 1.0f));
        }
        const Color pm = c.clamped().premultiplied();
        out[x * 4 + 0] = static_cast<std::uint8_t>(pm.r * 255.0f + 0.5f);
        out[x * 4 + 1] = static_cast<std::uint8_t>(pm.g * 255.0f + 0.5f);
        out[x * 4 + 2] = static_cast<std::uint8_t>(pm.b * 255.0f + 0.5f);
        out[x * 4 + 3] = static_cast<std::uint8_t>(pm.a * 255.0f + 0.5f);
    }
    return row;
}

void FrameBuilder::applyPaint(Instance& inst, const Paint& paint, const Transform& t, Frame& frame) {
    inst.opacity = 1.0f;
    inst.ramp = 0;
    inst.gradient[0] = inst.gradient[1] = inst.gradient[2] = inst.gradient[3] = 0.0f;
    switch (paint.kind) {
    case PaintKind::Solid: {
        const Color pm = paint.color.clamped().premultiplied();
        inst.paintKind = 0;
        inst.color[0] = pm.r;
        inst.color[1] = pm.g;
        inst.color[2] = pm.b;
        inst.color[3] = pm.a;
        break;
    }
    case PaintKind::LinearGradient: {
        const Point a = toLayer(t.apply(paint.start));
        const Point b = toLayer(t.apply(paint.end));
        inst.paintKind = 1;
        inst.gradient[0] = a.x;
        inst.gradient[1] = a.y;
        inst.gradient[2] = b.x;
        inst.gradient[3] = b.y;
        inst.ramp = rampFor(paint, frame);
        break;
    }
    case PaintKind::RadialGradient: {
        const Point c = toLayer(t.apply(paint.start));
        inst.paintKind = 2;
        inst.gradient[0] = c.x;
        inst.gradient[1] = c.y;
        inst.gradient[2] = paint.radius * t.uniformScale();
        inst.ramp = rampFor(paint, frame);
        break;
    }
    case PaintKind::Pattern: {
        // The lattice follows the shape's transform: its origin moves, its period scales, and it
        // turns with a rotation (docs/VISUAL_SYSTEM.md §2).
        const Pattern& pattern = paint.pattern;
        const Point o = toLayer(t.apply(pattern.origin));
        inst.paintKind = kPatternPaint + static_cast<std::uint32_t>(pattern.kind);
        setColor(inst.color, paint.color);
        setColor(inst.aux, pattern.other);
        inst.gradient[0] = finiteOr(o.x, 0.0f);
        inst.gradient[1] = finiteOr(o.y, 0.0f);
        inst.gradient[2] = std::max(finiteOr(pattern.period * t.uniformScale(), 1.0f), 1.0e-3f);
        inst.gradient[3] = finiteOr(pattern.angle + std::atan2(t.b, t.a), 0.0f);
        inst.params[0] = std::clamp(finiteOr(pattern.weight, 0.5f), 0.0f, 1.0f);
        inst.params[1] = static_cast<float>(pattern.seed & 0xFFFFFFu);
        break;
    }
    }
    inst.params[3] = std::clamp(finiteOr(paint.emission, 0.0f), 0.0f, 1.0f);
}

void FrameBuilder::fillRect(const Command& c, const DisplayList& list, const Transform& t, Frame& frame) {
    if (!t.isAxisAligned()) {
        fillShape(c, list, t, false, frame);
        return;
    }
    const Rect device = t.mapBounds(list.rects()[c.geometry]).translated(-origin_.x, -origin_.y);
    const Rect clip = deviceClip(c.clip);
    if (!device.intersects(clip)) {
        return;
    }
    beginDraw(frame);
    Instance inst{};
    inst.kind = static_cast<std::uint32_t>(ShapeKind::Rect);
    setRect(inst.rect, device);
    setRect(inst.clip, clip);
    applyPaint(inst, list.paints()[c.paint], t, frame);
    frame.instances.push_back(inst);
}

void FrameBuilder::fillRoundedRect(const Command& c, const DisplayList& list, const Transform& t, Frame& frame) {
    const RoundedRect& rr = list.roundedRects()[c.geometry];
    const bool uniform = t.isAxisAligned() && std::abs(std::abs(t.a) - std::abs(t.d)) < 1.0e-5f;
    if (!uniform) {
        fillShape(c, list, t, false, frame);
        return;
    }
    const Rect device = t.mapBounds(rr.rect).translated(-origin_.x, -origin_.y);
    const Rect clip = deviceClip(c.clip);
    if (!device.intersects(clip)) {
        return;
    }
    const float s = std::abs(t.a);
    Corners radii{rr.radii.topLeft * s, rr.radii.topRight * s, rr.radii.bottomRight * s, rr.radii.bottomLeft * s};
    if (t.a < 0.0f) {
        std::swap(radii.topLeft, radii.topRight);
        std::swap(radii.bottomLeft, radii.bottomRight);
    }
    if (t.d < 0.0f) {
        std::swap(radii.topLeft, radii.bottomLeft);
        std::swap(radii.topRight, radii.bottomRight);
    }
    beginDraw(frame);
    Instance inst{};
    inst.kind = static_cast<std::uint32_t>(ShapeKind::RoundedRect);
    setRect(inst.rect, device);
    inst.extra[0] = radii.topLeft;
    inst.extra[1] = radii.topRight;
    inst.extra[2] = radii.bottomRight;
    inst.extra[3] = radii.bottomLeft;
    setRect(inst.clip, clip);
    applyPaint(inst, list.paints()[c.paint], t, frame);
    frame.instances.push_back(inst);
}

// The outline of a rounded rectangle is a ring of the boundary's signed distance: no mask, so a
// panel border costs one instance at any size. Gradients, bevel joins and non-uniform transforms
// go through the stroker like any path.
void FrameBuilder::strokeRoundedRect(const Command& c, const DisplayList& list, const Transform& t, Frame& frame) {
    const RoundedRect& rr = list.roundedRects()[c.geometry];
    const StrokeStyle& style = list.strokes()[c.stroke];
    const Paint& paint = list.paints()[c.paint];
    const bool uniform = t.isAxisAligned() && std::abs(std::abs(t.a) - std::abs(t.d)) < 1.0e-5f;
    if (!uniform || paint.kind != PaintKind::Solid || style.join == LineJoin::Bevel) {
        fillShape(c, list, t, true, frame);
        return;
    }
    const float s = std::abs(t.a);
    const float width = style.width * s;
    const Rect centre = t.mapBounds(rr.rect).translated(-origin_.x, -origin_.y);
    const Rect device = centre.outset(width * 0.5f, width * 0.5f);
    const Rect clip = deviceClip(c.clip);
    if (!device.intersects(clip)) {
        return;
    }
    Corners radii{rr.radii.topLeft * s, rr.radii.topRight * s, rr.radii.bottomRight * s, rr.radii.bottomLeft * s};
    if (t.a < 0.0f) {
        std::swap(radii.topLeft, radii.topRight);
        std::swap(radii.bottomLeft, radii.bottomRight);
    }
    if (t.d < 0.0f) {
        std::swap(radii.topLeft, radii.bottomLeft);
        std::swap(radii.topRight, radii.bottomRight);
    }
    beginDraw(frame);
    Instance inst{};
    inst.kind = static_cast<std::uint32_t>(ShapeKind::RoundedRectStroke);
    setRect(inst.rect, device);
    inst.extra[0] = radii.topLeft;
    inst.extra[1] = radii.topRight;
    inst.extra[2] = radii.bottomRight;
    inst.extra[3] = radii.bottomLeft;
    setRect(inst.clip, clip);
    applyPaint(inst, paint, t, frame);
    // A solid paint leaves the gradient fields free: the stroke width and the join kind ride there.
    inst.gradient[0] = width;
    inst.gradient[1] = style.join == LineJoin::Round ? 1.0f : 0.0f;
    frame.instances.push_back(inst);
}

void FrameBuilder::emitRectInstance(const IntRect& target, const Rect& clip, const Paint& paint, const Transform& t, float coverage,
                                    Frame& frame) {
    beginDraw(frame);
    Instance inst{};
    inst.kind = static_cast<std::uint32_t>(ShapeKind::Rect);
    setRect(inst.rect, target.translated(-static_cast<std::int32_t>(origin_.x), -static_cast<std::int32_t>(origin_.y)));
    setRect(inst.clip, clip);
    applyPaint(inst, paint, t, frame);
    inst.opacity *= coverage; // a uniform tile below full coverage (rare: the running sum's rounding)
    frame.instances.push_back(inst);
}

void FrameBuilder::emitCoverageInstance(const AtlasEntry& entry, const IntRect& target, const Rect& clip,
                                        const Paint& paint, const Transform& t, Frame& frame) {
    beginDraw(frame);
    Instance inst{};
    inst.kind = static_cast<std::uint32_t>(ShapeKind::Coverage);
    setRect(inst.rect, target.translated(-static_cast<std::int32_t>(origin_.x), -static_cast<std::int32_t>(origin_.y)));
    inst.extra[0] = static_cast<float>(entry.rect.x);
    inst.extra[1] = static_cast<float>(entry.rect.y);
    setRect(inst.clip, clip);
    applyPaint(inst, paint, t, frame);
    frame.instances.push_back(inst);
}

// Large masks are clipped to the visible area and rasterised every frame. As tiles (M33), a
// shape's uniform segments (the tiles no edge crosses) become rectangle instances, no mask and no
// upload, and its mixed segments alone go into the transient region, in parts no wider than the
// page; as a dense mask (tile sides 0), the whole mask goes in, split into page-sized tiles.
void FrameBuilder::emitLargeCoverage(const FlatPath& flat, FillRule rule, const Rect& clip, const Paint& paint,
                                     const Transform& t, Frame& frame) {
    const IntRect deviceBounds = IntRect::enclosing(flat.bounds());
    const IntRect clipBounds = IntRect::enclosing(clip.translated(origin_.x, origin_.y));
    const IntRect maskBounds = deviceBounds.intersection(clipBounds);
    if (maskBounds.isEmpty()) {
        return;
    }
    ++frame.stats.rasterizations;
    if (tileWidth_ > 0 && tileHeight_ > 0) {
        if (!rasterizer_.rasterizeTiles(flat, rule, maskBounds, tileWidth_, tileHeight_, tiles_)) {
            return;
        }
        const std::int32_t page = static_cast<std::int32_t>(coverage_->size()) - 2;
        for (const CoverageTiles::Row& row : tiles_.rows) {
            for (std::uint32_t i = row.first; i < row.first + row.count; ++i) {
                const CoverageTiles::Segment& seg = tiles_.segments[i];
                if (!seg.mixed) {
                    if (seg.value != 0) {
                        emitRectInstance(IntRect{seg.x, row.y, seg.width, row.height}, clip, paint, t,
                                         static_cast<float>(seg.value) / 255.0f, frame);
                        ++frame.stats.interiorRects;
                    }
                    continue;
                }
                for (std::int32_t x = 0; x < seg.width; x += page) {
                    const std::int32_t partWidth = std::min(page, seg.width - x);
                    const std::uint8_t* data = tiles_.pixels.data() + seg.pixels;
                    if (partWidth != seg.width) {
                        tileScratch_.resize(static_cast<std::size_t>(partWidth) * static_cast<std::size_t>(row.height));
                        for (std::int32_t r = 0; r < row.height; ++r) {
                            std::copy_n(data + static_cast<std::size_t>(r) * static_cast<std::size_t>(seg.width) + static_cast<std::size_t>(x), partWidth,
                                        tileScratch_.data() + static_cast<std::size_t>(r) * static_cast<std::size_t>(partWidth));
                        }
                        data = tileScratch_.data();
                    }
                    bool reset = false;
                    AtlasEntry entry;
                    if (!coverage_->insertTransient(static_cast<std::uint32_t>(partWidth), static_cast<std::uint32_t>(row.height), data, 0, 0,
                                                    frameIndex_, reset, entry)) {
                        ++frame.stats.atlasRefusals;
                        return;
                    }
                    if (reset) {
                        ++frame.stats.atlasResets;
                    }
                    frame.stats.coverageBytesUploaded += static_cast<std::uint64_t>(partWidth) * static_cast<std::uint64_t>(row.height);
                    ++frame.stats.coverageTiles;
                    emitCoverageInstance(entry, IntRect{seg.x + x, row.y, partWidth, row.height}, clip, paint, t, frame);
                }
            }
        }
        return;
    }
    if (!rasterizer_.rasterize(flat, rule, maskBounds, mask_)) {
        return;
    }
    const IntRect maskRect = mask_.bounds; // device pixels
    const std::int32_t tile = static_cast<std::int32_t>(coverage_->size()) - 2;
    for (std::int32_t y = maskRect.y; y < maskRect.bottom(); y += tile) {
        for (std::int32_t x = maskRect.x; x < maskRect.right(); x += tile) {
            const IntRect part{x, y, std::min(tile, maskRect.right() - x), std::min(tile, maskRect.bottom() - y)};
            tileScratch_.resize(static_cast<std::size_t>(part.width) * static_cast<std::size_t>(part.height));
            for (std::int32_t row = 0; row < part.height; ++row) {
                const std::uint8_t* src = mask_.coverage.data() +
                                          static_cast<std::size_t>(part.y + row - maskRect.y) * static_cast<std::size_t>(maskRect.width) +
                                          static_cast<std::size_t>(part.x - maskRect.x);
                std::copy_n(src, part.width, tileScratch_.data() + static_cast<std::size_t>(row) * static_cast<std::size_t>(part.width));
            }
            bool reset = false;
            AtlasEntry entry;
            if (!coverage_->insertTransient(static_cast<std::uint32_t>(part.width), static_cast<std::uint32_t>(part.height),
                                            tileScratch_.data(), 0, 0, frameIndex_, reset, entry)) {
                ++frame.stats.atlasRefusals;
                return;
            }
            if (reset) {
                ++frame.stats.atlasResets;
            }
            frame.stats.coverageBytesUploaded += static_cast<std::uint64_t>(part.width) * static_cast<std::uint64_t>(part.height);
            emitCoverageInstance(entry, part, clip, paint, t, frame);
        }
    }
}

// Paths and strokes. Small shapes are cached by content and fractional offset: a hit costs one
// lookup and no geometry work; a miss is rasterised relative to the integer part of the
// translation, so whole-pixel moves and repeated frames hit. A key that misses twice in a row
// goes into the persistent region; a key seen once (animated shapes produce a new key every
// frame) stays transient and never churns the cache.
void FrameBuilder::fillShape(const Command& c, const DisplayList& list, const Transform& t, bool stroke, Frame& frame) {
    const Rect clip = deviceClip(c.clip);
    if (clip.isEmpty()) {
        return;
    }
    std::uint64_t key = 0;
    std::span<const PathVerb> verbs;
    std::span<const Point> points;
    if (c.kind == CommandKind::FillRect) {
        scratchPath_.clear();
        scratchPath_.addRect(list.rects()[c.geometry]);
        verbs = scratchPath_.verbs();
        points = scratchPath_.points();
        key = mix(0x51ull, hashPath(verbs, points));
    } else if (c.kind == CommandKind::FillRoundedRect || c.kind == CommandKind::StrokeRoundedRect) {
        scratchPath_.clear();
        scratchPath_.addRoundedRect(list.roundedRects()[c.geometry]);
        verbs = scratchPath_.verbs();
        points = scratchPath_.points();
        key = mix(stroke ? 0x55ull : 0x52ull, hashPath(verbs, points));
    } else {
        const PathView view = list.path(c.geometry);
        verbs = view.verbs;
        points = view.points;
        key = mix(stroke ? 0x53ull : 0x54ull, hashPath(verbs, points));
    }
    const float ix = std::floor(t.tx);
    const float iy = std::floor(t.ty);
    Transform frac = t;
    frac.tx -= ix;
    frac.ty -= iy;
    key = mixFloat(key, frac.a);
    key = mixFloat(key, frac.b);
    key = mixFloat(key, frac.c);
    key = mixFloat(key, frac.d);
    key = mixFloat(key, frac.tx);
    key = mixFloat(key, frac.ty);
    key = mix(key, static_cast<std::uint64_t>(c.fillRule));
    StrokeStyle device;
    float outset = 0.0f;
    if (stroke) {
        const StrokeStyle& style = list.strokes()[c.stroke];
        key = mixFloat(key, style.width);
        key = mix(key, static_cast<std::uint64_t>(style.cap) | (static_cast<std::uint64_t>(style.join) << 8));
        key = mixFloat(key, style.miterLimit);
        device = style;
        device.width = style.width * t.uniformScale();
        outset = device.width * 0.5f * (style.join == LineJoin::Miter ? std::max(style.miterLimit, 1.0f) : 1.0f);
    }
    const Rect bounds = pathBounds(verbs, points, t).outset(outset, outset).translated(-origin_.x, -origin_.y);
    if (!bounds.intersects(clip)) {
        return;
    }
    const bool cacheable = bounds.width <= static_cast<float>(kCacheableSide) && bounds.height <= static_cast<float>(kCacheableSide);
    const FillRule rule = stroke ? FillRule::NonZero : c.fillRule;
    const Paint& paint = list.paints()[c.paint];

    if (cacheable) {
        AtlasEntry entry;
        const std::int32_t ox = static_cast<std::int32_t>(ix);
        const std::int32_t oy = static_cast<std::int32_t>(iy);
        if (coverage_->find(key, frameIndex_, entry)) {
            emitCoverageInstance(entry, IntRect{ox + entry.offsetX, oy + entry.offsetY, entry.rect.width, entry.rect.height},
                                 clip, paint, t, frame);
            return;
        }
        flatWork_.clear();
        if (stroke) {
            stroked_.clear();
            flattenPath(verbs, points, frac, kTolerance, stroked_);
            stroker_.stroke(stroked_, device, kTolerance, flatWork_);
        } else {
            flattenPath(verbs, points, frac, kTolerance, flatWork_);
        }
        ++frame.stats.rasterizations;
        if (!rasterizer_.rasterize(flatWork_, rule, IntRect{-4096, -4096, 8192, 8192}, mask_)) {
            return;
        }
        bool reset = false;
        bool stored = false;
        if (missesPrevious_.contains(key)) {
            stored = coverage_->insert(key, static_cast<std::uint32_t>(mask_.bounds.width), static_cast<std::uint32_t>(mask_.bounds.height),
                                       mask_.coverage.data(), mask_.bounds.x, mask_.bounds.y, frameIndex_, reset, entry);
        } else {
            missesCurrent_.insert(key);
            stored = coverage_->insertTransient(static_cast<std::uint32_t>(mask_.bounds.width), static_cast<std::uint32_t>(mask_.bounds.height),
                                                mask_.coverage.data(), mask_.bounds.x, mask_.bounds.y, frameIndex_, reset, entry);
        }
        if (reset) {
            ++frame.stats.atlasResets;
        }
        if (!stored) {
            ++frame.stats.atlasRefusals;
            return;
        }
        frame.stats.coverageBytesUploaded += static_cast<std::uint64_t>(mask_.bounds.width) * static_cast<std::uint64_t>(mask_.bounds.height);
        emitCoverageInstance(entry, IntRect{ox + mask_.bounds.x, oy + mask_.bounds.y, mask_.bounds.width, mask_.bounds.height}, clip,
                             paint, t, frame);
        return;
    }

    flatWork_.clear();
    if (stroke) {
        stroked_.clear();
        flattenPath(verbs, points, t, kTolerance, stroked_);
        stroker_.stroke(stroked_, device, kTolerance, flatWork_);
    } else {
        flattenPath(verbs, points, t, kTolerance, flatWork_);
    }
    emitLargeCoverage(flatWork_, rule, clip, paint, t, frame);
}

void FrameBuilder::drawImage(const Command& c, const DisplayList& list, const Transform& t, Frame& frame) {
    const ImageDraw& draw = list.images()[c.geometry];
    if (isStoreImage(draw.image)) {
        // A store's image draws only when it belongs to the store this list names and the atlas
        // holds it; one the atlas had no room for draws nothing, and is counted.
        switch (mirror_.presence(draw.image)) {
        case ImageMirror::Presence::Held:
            break;
        case ImageMirror::Presence::Refused:
            ++frame.stats.imageRefusals;
            return;
        case ImageMirror::Presence::Absent:
            return;
        }
    }
    const IntRect* atlasRect = images_->find(draw.image);
    if (atlasRect == nullptr) {
        return;
    }
    const Rect device = t.mapBounds(draw.dest).translated(-origin_.x, -origin_.y);
    const Rect clip = deviceClip(c.clip);
    if (!device.intersects(clip)) {
        return;
    }
    const Rect source = draw.source.intersection(
        Rect{0.0f, 0.0f, static_cast<float>(atlasRect->width), static_cast<float>(atlasRect->height)});
    if (source.isEmpty()) {
        return;
    }
    beginDraw(frame);
    Instance inst{};
    inst.kind = static_cast<std::uint32_t>(ShapeKind::Image);
    setRect(inst.rect, device);
    inst.extra[0] = static_cast<float>(atlasRect->x) + source.x;
    inst.extra[1] = static_cast<float>(atlasRect->y) + source.y;
    inst.extra[2] = source.width;
    inst.extra[3] = source.height;
    setRect(inst.clip, clip);
    inst.paintKind = 0;
    inst.opacity = draw.opacity;
    frame.instances.push_back(inst);
}

// Glyphs: one coverage mask per (font, glyph, size, weight, quarter-pixel offset), always in the
// persistent region since text repeats; origins snap to whole pixels vertically and to quarter
// pixels horizontally. Rotation is not applied to glyph images in this version.
void FrameBuilder::drawGlyphs(const Command& c, const DisplayList& list, const Transform& t, Frame& frame) {
    if (glyphs_ == nullptr) {
        return;
    }
    const GlyphRunRange& run = list.glyphRuns()[c.geometry];
    const Rect clip = deviceClip(c.clip);
    if (clip.isEmpty() || run.count == 0) {
        return;
    }
    const float scale = t.uniformScale();
    const float sizePx = std::round(run.sizePx * scale * 16.0f) / 16.0f; // quantised to 1/16 px
    if (sizePx <= 0.0f) {
        return;
    }
    const Paint& paint = list.paints()[c.paint];
    const std::span<const PositionedGlyph> glyphs = list.glyphs().subspan(run.begin, run.count);
    for (const PositionedGlyph& g : glyphs) {
        const Point origin = t.apply(g.position);
        // Ink lies within about one and a half sizes of the origin: a glyph that cannot touch the
        // clip costs neither a lookup nor a rasterisation (a partial frame leaves most outside).
        const float reach = sizePx * 1.5f;
        const Rect around{origin.x - reach - origin_.x, origin.y - reach - origin_.y, reach * 2.0f, reach * 2.0f};
        if (!around.intersects(clip)) {
            continue;
        }
        const float fx = std::floor(origin.x);
        const std::uint8_t subpixel = static_cast<std::uint8_t>(std::clamp(static_cast<int>((origin.x - fx) * 4.0f), 0, 3));
        const std::int32_t ox = static_cast<std::int32_t>(fx);
        const std::int32_t oy = static_cast<std::int32_t>(std::round(origin.y));
        std::uint64_t key = mix(0x61ull, run.font);
        key = mix(key, g.glyph);
        key = mixFloat(key, sizePx);
        key = mixFloat(key, run.weight);
        key = mix(key, subpixel);
        AtlasEntry entry;
        if (emptyGlyphs_.contains(key)) {
            continue;
        }
        if (!coverage_->find(key, frameIndex_, entry)) {
            text::GlyphKey gk;
            gk.font = run.font;
            gk.glyph = g.glyph;
            gk.sizePx = sizePx;
            gk.weight = run.weight;
            gk.subpixel = subpixel;
            ++frame.stats.rasterizations;
            if (!glyphs_->rasterize(gk, glyphBitmap_)) {
                emptyGlyphs_.insert(key); // no ink (space) or unknown glyph: remembered
                continue;
            }
            bool reset = false;
            if (!coverage_->insert(key, static_cast<std::uint32_t>(glyphBitmap_.bounds.width),
                                   static_cast<std::uint32_t>(glyphBitmap_.bounds.height), glyphBitmap_.coverage.data(),
                                   glyphBitmap_.bounds.x, glyphBitmap_.bounds.y, frameIndex_, reset, entry)) {
                ++frame.stats.atlasRefusals;
                continue;
            }
            if (reset) {
                ++frame.stats.atlasResets;
            }
            frame.stats.coverageBytesUploaded += glyphBitmap_.coverage.size();
        }
        const IntRect target{ox + entry.offsetX, oy + entry.offsetY, entry.rect.width, entry.rect.height};
        const Rect targetRect = target.toRect().translated(-origin_.x, -origin_.y);
        if (!targetRect.intersects(clip)) {
            continue;
        }
        emitCoverageInstance(entry, target, clip, paint, t, frame);
    }
}

// A layer with an effect is grown by the effect's reach, so the blur has room for what it spreads;
// its content is still clipped to the bounds it was recorded with (Painter::saveLayer).
void FrameBuilder::pushLayer(const Command& c, const DisplayList& list, const Transform& t, Frame& frame) {
    endDraw(frame);
    const LayerInfo& info = list.layers()[c.geometry];
    const float reach = info.effect.reach();
    const Rect deviceBounds = t.mapBounds(info.bounds.outset(reach, reach)).translated(-origin_.x, -origin_.y);
    const IntRect bounds = IntRect::enclosing(deviceBounds.intersection(deviceClip(c.clip)));
    LayerFrame lf;
    lf.bounds = bounds;
    lf.parentOrigin = origin_;
    lf.parentTarget = targetBounds_;
    lf.info = c.geometry;
    lf.effectOffset = t.applyVector(info.effect.offset);
    lf.split = info.effect.radius * t.uniformScale();
    lf.suppressed = bounds.isEmpty() || (!layerStack_.empty() && layerStack_.back().suppressed);
    lf.index = static_cast<std::uint32_t>(frame.layers.size());
    LayerStep step{bounds, std::clamp(info.opacity, 0.0f, 1.0f)};
    step.effect = info.effect.kind;
    if (step.effect == LayerEffectKind::Blur || step.effect == LayerEffectKind::Glow || step.effect == LayerEffectKind::Shadow) {
        step.sigma = std::min(info.effect.radius * t.uniformScale(), kMaxBlurPixels);
        step.downsample = blurDownsample(step.sigma);
    }
    frame.layers.push_back(step);
    if (!lf.suppressed) {
        frame.steps.push_back(Step{StepKind::BeginLayer, 0, 0, lf.index});
        ++frame.stats.layers;
        origin_ = origin_ + Point{static_cast<float>(bounds.x), static_cast<float>(bounds.y)};
        targetBounds_ = IntRect{0, 0, bounds.width, bounds.height};
    }
    layerStack_.push_back(lf);
}

void FrameBuilder::popLayer(const Command& c, const DisplayList& list, const Transform& t, Frame& frame) {
    static_cast<void>(list);
    static_cast<void>(t);
    if (layerStack_.empty()) {
        return;
    }
    endDraw(frame);
    const LayerFrame lf = layerStack_.back();
    layerStack_.pop_back();
    if (lf.suppressed) {
        return;
    }
    origin_ = lf.parentOrigin;
    targetBounds_ = lf.parentTarget;
    const LayerStep& step = frame.layers[lf.index];
    const LayerEffect& effect = list.layers()[lf.info].effect;
    const Rect clip = deviceClip(c.clip);
    const float width = static_cast<float>(lf.bounds.width);
    const float height = static_cast<float>(lf.bounds.height);
    const std::uint32_t first = static_cast<std::uint32_t>(frame.instances.size());
    bool content = true;
    if (effect.kind != LayerEffectKind::None) {
        // The effect composites first, under the content: params are strength, mode (0 tinted from
        // the effect texture, 1 its own colours, 2 pixelated, 3 split channels, 4 seen with a colour
        // vision), block, split or vision, emission (ui.hlsl).
        Instance fx{};
        fx.kind = static_cast<std::uint32_t>(ShapeKind::LayerEffect);
        Rect rect = lf.bounds.toRect();
        float mode = 1.0f;
        float strength = 1.0f;
        float detail = std::max(lf.split, 1.0f);
        switch (effect.kind) {
        case LayerEffectKind::Blur:
            content = false;
            break;
        case LayerEffectKind::Glow:
        case LayerEffectKind::Shadow:
            rect = rect.translated(lf.effectOffset);
            mode = effect.kind == LayerEffectKind::Shadow || !effect.color.isTransparent() ? 0.0f : 1.0f;
            strength = effect.strength;
            setColor(fx.color, effect.color);
            content = !effect.knockout;
            break;
        case LayerEffectKind::Pixelate:
            mode = 2.0f;
            content = false;
            break;
        case LayerEffectKind::Chromatic: {
            mode = 3.0f;
            content = false;
            const Point direction = lf.effectOffset.lengthSquared() > 0.0f ? lf.effectOffset.normalized() : Point{1.0f, 0.0f};
            fx.aux[0] = direction.x * lf.split;
            fx.aux[1] = direction.y * lf.split;
            break;
        }
        case LayerEffectKind::Vision:
            // The renderer holds every vision's transform (color_vision.hpp); this picks one.
            mode = 4.0f;
            content = false;
            detail = static_cast<float>(effect.vision);
            break;
        case LayerEffectKind::None:
            break;
        }
        setRect(fx.rect, rect);
        if (mode < 2.0f) {
            // The effect texture is the layer reduced `downsample` times and rounded up: a texel
            // covers that many layer pixels on a side.
            const float f = static_cast<float>(step.downsample);
            fx.extra[0] = 1.0f / (f * std::ceil(width / f));
            fx.extra[1] = 1.0f / (f * std::ceil(height / f));
        }
        fx.extra[2] = width;
        fx.extra[3] = height;
        setRect(fx.clip, clip);
        fx.params[0] = strength;
        fx.params[1] = mode;
        fx.params[2] = detail;
        fx.params[3] = effect.emission;
        fx.opacity = step.opacity;
        frame.instances.push_back(fx);
    }
    if (content) {
        Instance inst{};
        inst.kind = static_cast<std::uint32_t>(ShapeKind::Layer);
        setRect(inst.rect, lf.bounds);
        inst.extra[0] = 0.0f;
        inst.extra[1] = 0.0f;
        inst.extra[2] = width;
        inst.extra[3] = height;
        setRect(inst.clip, clip);
        inst.opacity = step.opacity;
        inst.paintKind = 0;
        frame.instances.push_back(inst);
    }
    const std::uint32_t count = static_cast<std::uint32_t>(frame.instances.size()) - first;
    frame.steps.push_back(Step{StepKind::EndLayer, first, count, lf.index});
    ++frame.stats.drawCalls;
}

// A soft shape's quad is the blurred shape's reach; an inset one's is the shape itself, with the
// hole it shades from riding in `aux` (ui.hlsl softCoverage).
void FrameBuilder::fillSoftRoundedRect(const Command& c, const DisplayList& list, const Transform& t, Frame& frame) {
    const SoftShapeDraw& d = list.softShapes()[c.geometry];
    const float s = t.uniformScale();
    if (!(s > 0.0f)) {
        return;
    }
    const Rect shape = t.mapBounds(d.shape.rect).translated(-origin_.x, -origin_.y);
    Corners radii = deviceRadii(d.shape.radii, t, s);
    const float sigma = std::min(d.soft.sigma * s, kMaxBlurPixels);
    const float spread = d.soft.spread * s;
    const Point offset = t.applyVector(d.soft.offset);
    Rect quad;
    Rect second;
    if (d.soft.inset) {
        quad = shape;
        second = shape.inset(spread, spread).translated(offset);
    } else {
        second = shape.outset(spread, spread).translated(offset);
        if (second.width <= 0.0f || second.height <= 0.0f) {
            return;
        }
        const auto grow = [spread](float r) { return std::max(r + spread, 0.0f); };
        radii = Corners{grow(radii.topLeft), grow(radii.topRight), grow(radii.bottomRight), grow(radii.bottomLeft)}.limitedTo(second.size());
        const float reach = 3.0f * sigma + 1.0f;
        quad = second.outset(reach, reach);
    }
    const Rect clip = deviceClip(c.clip);
    if (!quad.intersects(clip)) {
        return;
    }
    beginDraw(frame);
    Instance inst{};
    inst.kind = static_cast<std::uint32_t>(ShapeKind::SoftRoundedRect);
    setRect(inst.rect, quad);
    setRadii(inst.extra, radii);
    setRect(inst.clip, clip);
    applyPaint(inst, list.paints()[c.paint], t, frame);
    if (inst.paintKind >= kPatternPaint) {
        inst.paintKind = 0; // documented: a pattern draws as its first colour, which applyPaint left in `color`
    }
    setRect(inst.aux, second);
    inst.params[0] = sigma;
    inst.params[1] = d.soft.inset ? 1.0f : 0.0f;
    inst.params[2] = spread;
    frame.instances.push_back(inst);
}

// A soft line or arc: the quad is the stroke's reach (for an arc, its whole circle's), and the
// geometry rides in `aux` and `extra` (ui.hlsl softLineCoverage, softArcCoverage).
void FrameBuilder::fillSoftStroke(const Command& c, const DisplayList& list, const Transform& t, Frame& frame) {
    const SoftStrokeDraw& d = list.softStrokes()[c.geometry];
    const float s = t.uniformScale();
    if (!(s > 0.0f)) {
        return;
    }
    const float sigma = std::min(d.stroke.sigma * s, kMaxBlurPixels);
    const float half = 0.5f * d.stroke.width * s;
    // A round end is drawn with a round cap's area as a flat extension of the stroke: π/4 of the
    // half width. The blur of a half-disc has no closed form; one of equal area is within a few
    // levels of it once the blur is as wide as the stroke, and a crisp round-ended line is
    // Painter::strokePath's (docs/VISUAL_SYSTEM.md §2).
    const float cap = d.stroke.cap == LineCap::Square ? half : d.stroke.cap == LineCap::Round ? half * std::numbers::pi_v<float> * 0.25f : 0.0f;
    const float reach = half + cap + 3.0f * sigma + 1.0f;
    Instance inst{};
    Rect quad;
    if (d.arc) {
        const Point centre = toLayer(t.apply(d.a));
        const float radius = d.radius * s;
        // The start direction goes through the transform; a mirror reverses the sweep.
        const Point startDirection = t.applyVector({std::cos(d.start), std::sin(d.start)});
        quad = Rect::fromCenter(centre, {2.0f * (radius + reach), 2.0f * (radius + reach)});
        inst.kind = static_cast<std::uint32_t>(ShapeKind::SoftArc);
        inst.aux[0] = centre.x;
        inst.aux[1] = centre.y;
        inst.aux[2] = radius;
        inst.aux[3] = half;
        inst.extra[0] = std::atan2(startDirection.y, startDirection.x);
        inst.extra[1] = t.determinant() < 0.0f ? -d.sweep : d.sweep;
        inst.extra[2] = cap;
    } else {
        const Point a = toLayer(t.apply(d.a));
        const Point b = toLayer(t.apply(d.b));
        quad = Rect::fromLTRB(std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)).outset(reach, reach);
        inst.kind = static_cast<std::uint32_t>(ShapeKind::SoftLine);
        inst.aux[0] = a.x;
        inst.aux[1] = a.y;
        inst.aux[2] = b.x;
        inst.aux[3] = b.y;
        inst.extra[0] = half;
        inst.extra[1] = cap;
    }
    const Rect clip = deviceClip(c.clip);
    if (!quad.intersects(clip)) {
        return;
    }
    beginDraw(frame);
    // The paint first: a pattern writes `aux`, which the stroke's geometry then takes (a pattern
    // draws as its first colour, as on a soft shape).
    float geometry[8];
    std::copy_n(inst.aux, 4, geometry);
    std::copy_n(inst.extra, 4, geometry + 4);
    applyPaint(inst, list.paints()[c.paint], t, frame);
    if (inst.paintKind >= kPatternPaint) {
        inst.paintKind = 0;
    }
    std::copy_n(geometry, 4, inst.aux);
    std::copy_n(geometry + 4, 4, inst.extra);
    setRect(inst.rect, quad);
    setRect(inst.clip, clip);
    inst.params[0] = sigma;
    frame.instances.push_back(inst);
}

// A backdrop captures the pixels its blur reads (the shape grown by three sigma, within the current
// target), blurs them offscreen, and draws them back inside the shape: one step of its own between
// draws, since it must see everything drawn before it.
void FrameBuilder::backdrop(const Command& c, const DisplayList& list, const Transform& t, Frame& frame) {
    const BackdropDraw& d = list.backdrops()[c.geometry];
    const bool uniform = t.isAxisAligned() && std::abs(std::abs(t.a) - std::abs(t.d)) < 1.0e-5f;
    if (!uniform) {
        return; // documented limit (Painter::fillBackdrop)
    }
    const float s = std::abs(t.a);
    const Rect device = t.mapBounds(d.shape.rect).translated(-origin_.x, -origin_.y);
    const Rect clip = deviceClip(c.clip);
    if (!device.intersects(clip)) {
        return;
    }
    const float sigma = std::min(d.backdrop.sigma * s, kMaxBlurPixels);
    const IntRect source = IntRect::enclosing(device.outset(3.0f * sigma + 2.0f, 3.0f * sigma + 2.0f)).intersection(targetBounds_);
    if (source.isEmpty()) {
        return;
    }
    endDraw(frame);
    const std::uint32_t factor = blurDownsample(sigma);
    const float f = static_cast<float>(factor);
    Instance inst{};
    inst.kind = static_cast<std::uint32_t>(ShapeKind::Backdrop);
    setRect(inst.rect, device);
    setRadii(inst.extra, deviceRadii(d.shape.radii, t, s));
    setRect(inst.clip, clip);
    inst.aux[0] = static_cast<float>(source.x);
    inst.aux[1] = static_cast<float>(source.y);
    inst.aux[2] = 1.0f / (f * std::ceil(static_cast<float>(source.width) / f));
    inst.aux[3] = 1.0f / (f * std::ceil(static_cast<float>(source.height) / f));
    inst.params[0] = d.backdrop.saturation;
    inst.params[1] = d.backdrop.brightness;
    inst.opacity = 1.0f;
    const std::uint32_t index = static_cast<std::uint32_t>(frame.instances.size());
    frame.instances.push_back(inst);
    frame.steps.push_back(Step{StepKind::Backdrop, index, 1, static_cast<std::uint32_t>(frame.backdrops.size())});
    frame.backdrops.push_back(BackdropStep{source, sigma, factor});
    ++frame.stats.drawCalls;
}

IntRect FrameBuilder::expandRegion(const DisplayList& list, float scale, const IntRect& region, const IntRect& full) {
    IntRect grown = region.intersection(full);
    if (grown.isEmpty()) {
        return grown;
    }
    const std::span<const Transform> transforms = list.transforms();
    // Taking one effect whole can bring another into the region; a handful of rounds settles any
    // real editor, and the cap keeps a pathological list from looping.
    for (int round = 0; round < 8; ++round) {
        bool grew = false;
        for (const Command& c : list.commands()) {
            Rect reach;
            if (c.kind == CommandKind::PushLayer) {
                const LayerInfo& info = list.layers()[c.geometry];
                if (!info.effect.spreads()) {
                    continue; // each of its pixels depends on that pixel alone
                }
                const float r = info.effect.reach();
                reach = transforms[c.transform].mapBounds(info.bounds.outset(r, r)).intersection(c.clip);
            } else if (c.kind == CommandKind::Backdrop) {
                const BackdropDraw& d = list.backdrops()[c.geometry];
                const float r = d.backdrop.reach() + 2.0f / std::max(scale, 1.0e-3f);
                reach = transforms[c.transform].mapBounds(d.shape.rect.outset(r, r)).intersection(c.clip);
            } else {
                continue;
            }
            if (reach.isEmpty()) {
                continue;
            }
            const IntRect device = IntRect::enclosing(reach.scaled(scale)).outsetBy(1).intersection(full);
            if (device.isEmpty() || device.intersection(grown).isEmpty()) {
                continue;
            }
            const IntRect merged = grown.unionWith(device);
            if (merged != grown) {
                grown = merged;
                grew = true;
            }
        }
        if (!grew) {
            break;
        }
    }
    return grown;
}

void FrameBuilder::pass(const DisplayList& list, const IntRect& bounds, Frame& frame) {
    frame.clear();
    origin_ = {};
    // A region narrows the root target: every clip meets it in deviceClip(), which is what culls
    // and clips each command; layers inherit it through their bounds.
    targetBounds_ = bounds;
    layerStack_.clear();
    rampKeys_.clear();
    drawing_ = false;
    coverage_->beginFrame();
    const std::span<const Transform> transforms = list.transforms();
    const Transform toDevice = Transform::scaling(scale_);
    for (const Command& c : list.commands()) {
        const Transform t = transforms[c.transform].then(toDevice);
        switch (c.kind) {
        case CommandKind::FillRect:
            fillRect(c, list, t, frame);
            break;
        case CommandKind::FillRoundedRect:
            fillRoundedRect(c, list, t, frame);
            break;
        case CommandKind::FillPath:
            fillShape(c, list, t, false, frame);
            break;
        case CommandKind::StrokePath:
            fillShape(c, list, t, true, frame);
            break;
        case CommandKind::StrokeRoundedRect:
            strokeRoundedRect(c, list, t, frame);
            break;
        case CommandKind::DrawImage:
            drawImage(c, list, t, frame);
            break;
        case CommandKind::DrawGlyphs:
            if (drawText_) {
                drawGlyphs(c, list, t, frame);
            }
            break;
        case CommandKind::PushLayer:
            pushLayer(c, list, t, frame);
            break;
        case CommandKind::PopLayer:
            popLayer(c, list, t, frame);
            break;
        case CommandKind::FillSoftRoundedRect:
            fillSoftRoundedRect(c, list, t, frame);
            break;
        case CommandKind::Backdrop:
            backdrop(c, list, t, frame);
            break;
        case CommandKind::FillSoftStroke:
            fillSoftStroke(c, list, t, frame);
            break;
        }
    }
    // Layers left open by a malformed list are closed here.
    while (!layerStack_.empty()) {
        Command close;
        close.kind = CommandKind::PopLayer;
        close.clip = Rect::infinite();
        popLayer(close, list, toDevice, frame);
    }
    endDraw(frame);
}

void FrameBuilder::build(const DisplayList& list, std::uint32_t targetWidth, std::uint32_t targetHeight, float scale,
                         Frame& frame, const IntRect* region) {
    // The images first: this is the one place any renderer brings its atlas up to date with the store
    // the list names, and it runs before a single instance points into the atlas.
    const ImageMirror::Synced synced = mirror_.sync(list.imageStore(), *images_);
    ++frameIndex_;
    scale_ = scale;
    const IntRect full{0, 0, static_cast<std::int32_t>(targetWidth), static_cast<std::int32_t>(targetHeight)};
    const IntRect bounds = region != nullptr ? region->intersection(full) : full;
    std::swap(missesPrevious_, missesCurrent_);
    missesCurrent_.clear();
    const std::uint64_t generationBefore = coverage_->generation();
    coverage_->setResetAllowed(true);
    pass(list, bounds, frame);
    if (frame.stats.atlasResets > 0) {
        // The reset reused pixels that instances emitted before it still point at. Build again on
        // the fresh atlas with further resets refused, so nothing emitted can go stale; a mask
        // that still finds no room is skipped (counted as a refusal) rather than misdrawn.
        const std::uint32_t resets = frame.stats.atlasResets;
        coverage_->setResetAllowed(false);
        missesCurrent_.clear();
        pass(list, bounds, frame);
        coverage_->setResetAllowed(true);
        frame.stats.atlasResets = resets;
        frame.stats.atlasRebuilds = 1;
    }
    frame.stats.atlasSpills = coverage_->spills();
    frame.stats.coverageAtlasSize = coverage_->size();
    frame.stats.region = bounds;
    frame.stats.partial = bounds != full;
    frame.coverageGeneration = coverage_->generation();
    frame.coverageDirty = coverage_->takeDirty();
    if (frame.coverageGeneration != generationBefore) {
        const std::int32_t side = static_cast<std::int32_t>(coverage_->size());
        frame.coverageDirty = IntRect{0, 0, side, side};
    }
    frame.imageDirty = images_->takeDirty();
    frame.stats.imagesUploaded = synced.uploads;
    frame.stats.imagesHeld = static_cast<std::uint32_t>(images_->count());
    frame.stats.commands = static_cast<std::uint32_t>(list.size());
    frame.stats.instances = static_cast<std::uint32_t>(frame.instances.size());
}

} // namespace keel::ui::gpu::detail
