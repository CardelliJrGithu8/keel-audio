#include <keel/ui/paint/display_list.hpp>

#include <keel/base/assert.hpp>

namespace keel::ui {

void DisplayList::clear() noexcept {
    commands_.clear();
    transforms_.clear();
    paints_.clear();
    rects_.clear();
    roundedRects_.clear();
    paths_.clear();
    pathVerbs_.clear();
    pathPoints_.clear();
    strokes_.clear();
    images_.clear();
    layers_.clear();
    softShapes_.clear();
    backdrops_.clear();
    softStrokes_.clear();
    glyphRuns_.clear();
    glyphs_.clear();
    contentBounds_ = {};
}

PathView DisplayList::path(std::uint32_t index) const noexcept {
    KEEL_EXPECT(index < paths_.size());
    if (index >= paths_.size()) {
        return {};
    }
    const PathRange& r = paths_[index];
    return {std::span<const PathVerb>(pathVerbs_.data() + r.verbBegin, r.verbCount),
            std::span<const Point>(pathPoints_.data() + r.pointBegin, r.pointCount)};
}

std::uint32_t DisplayList::addTransform(const Transform& t) {
    transforms_.push_back(t);
    return static_cast<std::uint32_t>(transforms_.size() - 1);
}

std::uint32_t DisplayList::addPaint(const Paint& p) {
    paints_.push_back(p);
    return static_cast<std::uint32_t>(paints_.size() - 1);
}

std::uint32_t DisplayList::addRect(const Rect& r) {
    rects_.push_back(r);
    return static_cast<std::uint32_t>(rects_.size() - 1);
}

std::uint32_t DisplayList::addRoundedRect(const RoundedRect& r) {
    roundedRects_.push_back(r);
    return static_cast<std::uint32_t>(roundedRects_.size() - 1);
}

std::uint32_t DisplayList::addPath(std::span<const PathVerb> verbs, std::span<const Point> points) {
    PathRange range;
    range.verbBegin = static_cast<std::uint32_t>(pathVerbs_.size());
    range.verbCount = static_cast<std::uint32_t>(verbs.size());
    range.pointBegin = static_cast<std::uint32_t>(pathPoints_.size());
    range.pointCount = static_cast<std::uint32_t>(points.size());
    pathVerbs_.insert(pathVerbs_.end(), verbs.begin(), verbs.end());
    pathPoints_.insert(pathPoints_.end(), points.begin(), points.end());
    paths_.push_back(range);
    return static_cast<std::uint32_t>(paths_.size() - 1);
}

std::uint32_t DisplayList::addStroke(const StrokeStyle& s) {
    strokes_.push_back(s);
    return static_cast<std::uint32_t>(strokes_.size() - 1);
}

std::uint32_t DisplayList::addImage(const ImageDraw& i) {
    images_.push_back(i);
    return static_cast<std::uint32_t>(images_.size() - 1);
}

std::uint32_t DisplayList::addLayer(const LayerInfo& l) {
    layers_.push_back(l);
    return static_cast<std::uint32_t>(layers_.size() - 1);
}

std::uint32_t DisplayList::addSoftShape(const SoftShapeDraw& s) {
    softShapes_.push_back(s);
    return static_cast<std::uint32_t>(softShapes_.size() - 1);
}

std::uint32_t DisplayList::addBackdrop(const BackdropDraw& b) {
    backdrops_.push_back(b);
    return static_cast<std::uint32_t>(backdrops_.size() - 1);
}

std::uint32_t DisplayList::addSoftStroke(const SoftStrokeDraw& s) {
    softStrokes_.push_back(s);
    return static_cast<std::uint32_t>(softStrokes_.size() - 1);
}

std::uint32_t DisplayList::addGlyphRun(const GlyphRun& run) {
    GlyphRunRange range;
    range.font = run.font;
    range.sizePx = run.sizePx;
    range.weight = run.weight;
    range.begin = static_cast<std::uint32_t>(glyphs_.size());
    range.count = static_cast<std::uint32_t>(run.glyphs.size());
    glyphs_.insert(glyphs_.end(), run.glyphs.begin(), run.glyphs.end());
    glyphRuns_.push_back(range);
    return static_cast<std::uint32_t>(glyphRuns_.size() - 1);
}

void DisplayList::addCommand(const Command& c, const Rect& deviceBounds) {
    commands_.push_back(c);
    if (!deviceBounds.isEmpty()) {
        contentBounds_ = contentBounds_.unionWith(deviceBounds);
    }
}

} // namespace keel::ui
