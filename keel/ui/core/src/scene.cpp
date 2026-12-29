#include <keel/ui/core/scene.hpp>

#include <keel/base/assert.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

namespace keel::ui {

namespace {
/// The tooltip box: its text is inset by this much from the left and right,
constexpr float kTooltipPadX = 8.0f;
/// and by this much from the top and bottom,
constexpr float kTooltipPadY = 4.0f;
/// and the box itself keeps this far from the scene's edges.
constexpr float kTooltipMargin = 2.0f;
constexpr float kTooltipRadius = 4.0f;
} // namespace

Scene::Scene(text::FontLibrary* fonts, SceneHost* host)
    : root_(std::make_unique<Element>()),
      images_(std::make_shared<ImageStore>()),
      semantics_(std::shared_ptr<SemanticSurface>(new SemanticSurface(*this))),
      fonts_(fonts),
      host_(host),
      theme_(Theme::defaultDark()) {
    images_->setChangeHandler([this](ImageId id) { imageChanged(id); });
    root_->setId("root");
    root_->attach(this);
    updateDamageSlack();
}

Scene::~Scene() {
    // A list can keep the store alive after this scene is gone; it must not call back into it.
    images_->setChangeHandler({});
    // The surface is closed before anything is destroyed, so a bridge that outlives this scene -
    // a screen reader holds references for minutes - finds every identity dead rather than
    // dangling, and no observer of it can run while the tree is coming apart.
    semantics_->close();
    inPaint_ = true; // no damage bookkeeping while the tree goes away
    root_->detach();
    root_.reset();
}

SemanticId Scene::rootId() const noexcept { return root_->semanticId(); }

// ---- size and theme ----------------------------------------------------------------------------

void Scene::setSize(Size size) {
    size = {std::max(size.width, 0.0f), std::max(size.height, 0.0f)};
    if (size == size_) {
        return;
    }
    size_ = size;
    root_->setBounds(bounds());
    markLayoutDirty();
    addDamage(bounds());
}

void Scene::setTheme(const Theme& theme) {
    theme_ = theme;
    updateDamageSlack();
    std::vector<Element*> stack{root_.get()};
    while (!stack.empty()) {
        Element* e = stack.back();
        stack.pop_back();
        e->onThemeChanged();
        for (const std::unique_ptr<Element>& c : e->children()) {
            stack.push_back(c.get());
        }
    }
    markLayoutDirty();
    addDamage(bounds());
}

// ---- the person's system preferences ------------------------------------------------------------

void Scene::setSystemPreferences(const SystemPreferences& preferences) {
    if (preferences == systemPreferences_) {
        return;
    }
    systemPreferences_ = preferences;
    // By token, each looked up at its turn: an observer may add others, which wait for the next
    // change, or remove one, which is then not called.
    std::vector<SystemObserver> tokens;
    tokens.reserve(systemObservers_.size());
    for (const auto& observer : systemObservers_) {
        tokens.push_back(observer.first);
    }
    for (const SystemObserver token : tokens) {
        const auto found = std::find_if(systemObservers_.begin(), systemObservers_.end(), [token](const auto& o) { return o.first == token; });
        if (found != systemObservers_.end()) {
            const std::function<void()> callback = found->second; // a copy: it may remove itself
            callback();
        }
    }
}

Scene::SystemObserver Scene::addSystemObserver(std::function<void()> callback) {
    const SystemObserver token = nextSystemObserver_++;
    systemObservers_.emplace_back(token, std::move(callback));
    return token;
}

void Scene::removeSystemObserver(SystemObserver token) noexcept {
    std::erase_if(systemObservers_, [token](const auto& o) { return o.first == token; });
}

void Scene::addLook(std::string_view name, std::shared_ptr<const Look> look) {
    looks_.add(name, std::move(look));
    addDamage(bounds());
}

void Scene::setFonts(text::FontLibrary* fonts) noexcept {
    if (fonts_ == fonts) return;
    fonts_ = fonts;
    fontFamilies_.clear();
    setTheme(theme_);
}

void Scene::setFontFamily(std::string_view family, text::FontId face) {
    if (family.empty()) return;
    for (auto& entry : fontFamilies_) {
        if (entry.first == family) {
            entry.second = face;
            setTheme(theme_);
            return;
        }
    }
    fontFamilies_.emplace_back(std::string(family), face);
    setTheme(theme_);
}

text::FontSpec Scene::resolveFont(const ThemeFont& role) const {
    text::FontSpec spec{text::kNoFont, role.sizePx, role.weight};
    if (fonts_ == nullptr) return spec;
    for (const auto& entry : fontFamilies_) {
        if (entry.first == role.family && entry.second != text::kNoFont) {
            spec.font = entry.second;
            return spec;
        }
    }
    auto fallback = fonts_->defaultFont();
    if (fallback.ok()) spec.font = fallback.value();
    return spec;
}

// ---- frames ------------------------------------------------------------------------------------

bool Scene::frame(double now) {
    // A GAP WITH NO FRAMES IS NOT ANIMATION TIME. A scene with nothing animating is not painted at
    // all, and an editor embedded in a host can have its paints throttled or coalesced around the
    // host's own compositing - so `now - lastFrame_` is the time since anyone last looked, which may
    // be seconds, and an element that resumed animating inside that gap was not animating through
    // it. Charging it the whole gap is how a meter fed after silence reached its floor before it was
    // ever drawn (ui_widgets_meter_survives_a_gap_with_no_frames), reported from a real host as an
    // output meter that "goes in and out".
    //
    // The scene cannot know when an element resumed: between frames it has no clock, and
    // Scene::time() is the last frame's time rather than the wall clock. So the step is capped
    // instead, which needs no such knowledge and is the ordinary discipline of a frame loop - an
    // animation runs slightly slow through a stall rather than teleporting past it. The cap is three
    // frames at 30 Hz: long enough that no normal frame is shortened, short enough that nothing
    // visible happens inside one.
    const double elapsed = hasFrame_ ? std::max(now - lastFrame_, 0.0) : 0.0;
    const double dt = std::min(elapsed, kMaxFrameStep);
    lastFrame_ = now;
    hasFrame_ = true;
    if (!animating_.empty()) {
        // Elements may stop animating (or add others) inside tick: iterate over a copy. One tick may
        // also take another animating element out of the scene and destroy it - a fade that removes its
        // sheet when it ends, with a focused text field inside - so elementDetached() empties that
        // element's place in the copy as well, and an empty place is passed over. Until 2026-11-11 only
        // animating_ forgot it, and the copy was read through a pointer to what had been destroyed.
        ticking_ = animating_;
        for (std::size_t i = 0; i < ticking_.size(); ++i) {
            Element* e = ticking_[i];
            if (e != nullptr && e->animating() && e->scene() == this) {
                e->tick(now, dt);
            }
        }
        ticking_.clear();
    }
    if (tooltipPending_ && !tooltipShown_ && tooltipHovered_ != nullptr && captured_ == nullptr &&
        now - hoverSince_ >= kTooltipDelay) {
        showTooltip();
    }
    // A defined delivery point: a bridge is told at the end of a frame and never in the middle of a
    // mutation, so it can never walk a half-changed tree.
    const auto surface = semantics_;
    surface->flush();
    return !surface->closed() && needsPaint();
}

void Scene::markLayoutDirty() {
    if (!layoutDirty_) {
        layoutDirty_ = true;
        if (host_ != nullptr) {
            host_->requestFrame();
        }
    }
}

void Scene::updateDamageSlack() noexcept {
    damageSlack_ = std::max(theme_.metric(theme::kMetricFocusRing, 2.0f) + 2.0f, 4.0f);
}

void Scene::addDamage(const Rect& scene) {
    if (inPaint_) {
        return;
    }
    const Rect clipped = scene.outset(damageSlack_, damageSlack_).intersection(bounds());
    if (clipped.isEmpty()) {
        return;
    }
    const bool wasClean = damage_.isEmpty();
    damage_ = damage_.unionWith(clipped);
    if (wasClean && host_ != nullptr) {
        host_->requestFrame();
    }
}

void Scene::layoutTree(Element& element) {
    if (!element.visible()) {
        return;
    }
    element.layoutChildren();
    for (const std::unique_ptr<Element>& c : element.children()) {
        layoutTree(*c);
    }
}

void Scene::layoutIfNeeded() {
    if (!layoutDirty_) {
        return;
    }
    // Layout runs until it settles: a layout pass may resize elements whose setBounds marks
    // the tree dirty again; two passes are the norm, the cap guards against oscillation.
    for (int pass = 0; pass < 4 && layoutDirty_; ++pass) {
        layoutDirty_ = false;
        root_->setBounds(bounds());
        layoutTree(*root_);
    }
    layoutDirty_ = false;
    ++layouts_;
    // One event for the whole pass, not one per element: everything an assistive technology holds a
    // rectangle for has just moved, and naming them individually would be a storm saying the same
    // thing.
    semantics_->post(SemanticChange::BoundsChanged, root_->semanticId(), kNoSemanticItem);
    damage_ = bounds();
}

void Scene::paintElement(Painter& painter, Element& element) {
    if (!element.visible()) {
        return;
    }
    const Rect local = element.localBounds();
    painter.save();
    painter.translate(element.bounds().x, element.bounds().y);
    const LayerEffect& effect = element.layerEffect();
    const bool layered = element.opacity() < 1.0f || effect.kind != LayerEffectKind::None;
    if (layered) {
        painter.saveLayer(local, element.opacity(), effect);
    }
    element.paint(painter);
    const bool clipped = element.clipsChildren();
    bool paintChildren = true;
    if (clipped) {
        const Rect clip = element.childClip();
        painter.save();
        painter.clipRect(clip);
        paintChildren = !painter.isClippedOut(clip);
    }
    if (paintChildren) {
        for (const std::unique_ptr<Element>& c : element.children()) {
            paintElement(painter, *c);
        }
    }
    if (clipped) {
        painter.restore();
    }
    element.paintOverlay(painter);
    if (layered) {
        painter.restore();
    }
    painter.restore();
}

Rect Scene::paint(DisplayList& list) {
    layoutIfNeeded();
    const Rect outstanding = damage_;
    inPaint_ = true;
    list.clear();
    // Every renderer that renders this list brings its atlas up to date with the store first, so
    // the scene's images draw in a window, a reopened window and an offscreen shot alike.
    list.setImageStore(images_);
    Painter painter(list, bounds());
    paintElement(painter, *root_);
    if (tooltipShown_) {
        // The tooltip is the scene's own ink, above every element. Its box is drawn by the look the
        // scene's theme names for tooltips (a product's own or Keel's), or plainly when none does.
        // Its text is clipped to the box, so a tooltip with more lines than its scene is tall loses
        // the last of them rather than painting over the window's edge.
        if (const Look* look = look::resolve(theme_, looks_, LookPart::Tooltip)) {
            LookState state;
            std::uint32_t seed = 2166136261u; // the same wobble for the same text, every frame
            for (const char c : tooltipText_) {
                seed = (seed ^ static_cast<unsigned char>(c)) * 16777619u;
            }
            state.seed = seed;
            look->paint(painter, LookPart::Tooltip, tooltipRect_, state, theme_, tooltipLook_);
        } else {
            painter.fillRoundedRect({tooltipRect_, kTooltipRadius}, theme_.color(theme::kColorSurfaceRaised));
            StrokeStyle stroke;
            stroke.width = theme_.metric(theme::kMetricBorder, 1.0f);
            painter.strokeRoundedRect({tooltipRect_.inset(stroke.width * 0.5f, stroke.width * 0.5f), kTooltipRadius}, stroke,
                                      theme_.color(theme::kColorBorder));
        }
        painter.save();
        painter.clipRect(tooltipRect_);
        painter.translate(tooltipRect_.x + kTooltipPadX, tooltipRect_.y + kTooltipPadY + tooltipMetrics_.ascent);
        for (const GlyphRun& line : tooltipRuns_) {
            if (!line.glyphs.empty()) {
                painter.drawGlyphs(line, theme_.color(theme::kColorText));
            }
            painter.translate(0.0f, tooltipLineHeight_);
        }
        painter.restore();
    }
    // Where each of the store's images landed, so that changing one repaints exactly that.
    drawnImages_.clear();
    for (const ImageDraw& draw : list.images()) {
        if (isStoreImage(draw.image)) {
            drawnImages_.push_back(DrawnImage{draw.image, draw.bounds});
        }
    }
    inPaint_ = false;
    damage_ = {};
    ++paints_;
    return outstanding;
}

void Scene::imageChanged(ImageId id) {
    for (const DrawnImage& drawn : drawnImages_) {
        if (drawn.id == id) {
            addDamage(drawn.bounds);
        }
    }
}

// ---- input -------------------------------------------------------------------------------------

namespace {

// `disabled` keeps disabled elements and what they hold in the search, for the tooltip's question
// alone: input never reaches them, but a person can still ask one why it is disabled.
Element* hitChildren(Element& element, Point local, bool disabled) noexcept {
    if (!element.visible() || (!disabled && !element.enabled())) {
        return nullptr;
    }
    const bool clips = element.clipsChildren();
    if (clips && !element.localBounds().contains(local)) {
        return nullptr;
    }
    // The children are reached only inside the child clip: a scroll container's gutters are its own.
    if (!clips || element.childClip().contains(local)) {
        const std::span<const std::unique_ptr<Element>> children = element.children();
        for (std::size_t i = children.size(); i > 0; --i) {
            Element& child = *children[i - 1];
            if (Element* hit = hitChildren(child, local - child.bounds().origin(), disabled)) {
                return hit;
            }
        }
    }
    // Ink is not a target: the pointer passes through to the control that owns it (setPointerTransparent).
    return !element.pointerTransparent() && element.hitTest(local) ? &element : nullptr;
}

} // namespace

Element* Scene::hitTest(Point scene) const noexcept { return hitChildren(*root_, scene, false); }

Element* Scene::tooltipHitTest(Point scene) const noexcept { return hitChildren(*root_, scene, true); }

// The first of `element` and its ancestors that has a tooltip. A control's interactive parts - a
// field and its browse button inside a PathField - are its parts, so the control's own sentence is
// what a pointer resting on them means to ask for. So is the thing under the pointer in an element
// that paints many (Element::tooltipAt): a label on a rack's faceplate, if it is a target at all,
// still asks the rack which jack or dial is there.
const Element* Scene::findTooltip(const Element* element, Point scene, bool& perItem) {
    perItem = false;
    Point local = element != nullptr ? element->fromScene(scene) : scene;
    for (const Element* e = element; e != nullptr; e = e->parent()) {
        tooltipItem_.id = 0;
        tooltipItem_.text.clear(); // keeps its storage: this runs on every move
        if (e->tooltipAt(local, tooltipItem_)) {
            perItem = true;
            return e;
        }
        if (!e->tooltip().empty()) {
            return e;
        }
        local += e->bounds().origin(); // into the parent's coordinates
    }
    return nullptr;
}

void Scene::armTooltip(const Element* source, bool perItem) {
    tooltipAnchor_ = perItem ? TooltipAnchor{source, tooltipItem_.id} : TooltipAnchor{};
    hideTooltip();
    // A thing with nothing to say is not waited for: no frames are asked for on its account.
    const bool says = source != nullptr && (!perItem || !tooltipItem_.text.empty());
    tooltipPending_ = tooltipsEnabled_ && says && captured_ == nullptr;
    hoverSince_ = lastFrame_;
}

void Scene::followTooltip(Point scene) {
    bool perItem = false;
    const Element* source = findTooltip(tooltipHovered_, scene, perItem);
    const TooltipAnchor anchor = perItem ? TooltipAnchor{source, tooltipItem_.id} : TooltipAnchor{};
    // The same thing, or no element answering tooltipAt on either side of the move: the same hover.
    // Every element that does not opt in ends here, as the whole move did before.
    if (anchor == tooltipAnchor_) {
        return;
    }
    armTooltip(source, perItem);
    if (host_ != nullptr && tooltipPending_) {
        host_->requestFrame();
    }
}

void Scene::tooltipChanged(const Element& element) {
    // Only a hover this element is part of can have changed; a press holding the pointer shows no
    // tooltip, and its release asks again anyway.
    if (tooltipHovered_ == nullptr || captured_ != nullptr ||
        (tooltipHovered_ != &element && !element.isAncestorOf(*tooltipHovered_))) {
        return;
    }
    followTooltip(pointerScene_);
}

Element* Scene::dispatchPointer(Element* target, PointerEvent event) {
    Element* e = target;
    while (e != nullptr) {
        if (!e->enabled()) {
            e = e->parent();
            continue;
        }
        // A handler may take itself out of the scene inside its own callback and be destroyed before it
        // returns: a popup that closes on a press outside its panel, whose owner removes it; a tab whose
        // selection rebuilds the strip it is part of. Its identity says whether it is still here - one is
        // never reissued (element.hpp) - and nothing of the element is read afterwards unless it is. One
        // that left ends the walk: the event went where it went, and what stood above it is not known.
        const SemanticId id = e->semanticId();
        event.position = e->fromScene(event.scenePosition);
        const bool took = e->onPointer(event);
        if (!semantics_->alive(id)) {
            return nullptr;
        }
        if (took) {
            return e;
        }
        e = e->parent();
    }
    return nullptr;
}

bool Scene::nearWheelLatch(Point scene) const noexcept {
    const float dx = scene.x - wheelLatchAt_.x;
    const float dy = scene.y - wheelLatchAt_.y;
    return dx * dx + dy * dy <= kWheelLatchSlop * kWheelLatchSlop;
}

Element* Scene::heldWheel(const PointerEvent& notch) noexcept {
    Element* latch = wheelLatch_;
    if (latch == nullptr) {
        return nullptr;
    }
    // A clock that ran backwards is no evidence of a scroll in progress, so it ends the latch too.
    const bool recent = notch.time >= wheelLatchTime_ && notch.time - wheelLatchTime_ < kWheelLatchSeconds;
    const Element* scope = modalScope();
    const bool holds = recent && nearWheelLatch(notch.scenePosition) && isOperable(*latch) &&
                       latch->sceneBounds().contains(notch.scenePosition) &&
                       (scope == nullptr || scope == latch || scope->isAncestorOf(*latch));
    if (!holds) {
        wheelLatch_ = nullptr;
        return nullptr;
    }
    return latch;
}

void Scene::setHovered(Element* element, const PointerEvent& event) {
    // A tooltip is looked for from the element under the pointer even when it is disabled, which input
    // never reaches, so a disabled control can still say what it needs (backlog row 136). A pointer
    // that left the scene is over nothing.
    Element* const tip = event.kind == PointerKind::Leave ? nullptr : tooltipHitTest(event.scenePosition);
    if (element == hovered_ && tip == tooltipHovered_) {
        // The same element, and perhaps another of the things it paints (Element::tooltipAt).
        followTooltip(event.scenePosition);
        return;
    }
    // The callbacks below may take elements out of the scene (dispatchPointer says how), so what is
    // read after one is read by identity: the element that was told, and the one the tooltip is
    // looked for from, which is held here across all of them.
    const SemanticId tipId = tip != nullptr ? tip->semanticId() : SemanticId{};
    const bool moved = element != hovered_;
    if (moved) {
        Element* previous = hovered_;
        hovered_ = element;
        if (previous != nullptr) {
            const SemanticId previousId = previous->semanticId();
            previous->hovered_ = false;
            previous->onHoverChanged(false);
            if (semantics_->alive(previousId)) {
                PointerEvent leave = event;
                leave.kind = PointerKind::Leave;
                leave.position = previous->fromScene(event.scenePosition);
                static_cast<void>(previous->onPointer(leave));
            }
        }
        if (hovered_ != nullptr) { // elementDetached() empties it when the element left in a callback above
            Element* const entered = hovered_;
            const SemanticId enteredId = entered->semanticId();
            entered->hovered_ = true;
            entered->onHoverChanged(true);
            if (semantics_->alive(enteredId)) {
                PointerEvent enter = event;
                enter.kind = PointerKind::Enter;
                enter.position = entered->fromScene(event.scenePosition);
                static_cast<void>(entered->onPointer(enter));
            }
        }
    }
    tooltipHovered_ = tip != nullptr && semantics_->alive(tipId) ? tip : nullptr;
    // A tooltip belongs to one hover: it goes with the old one and waits its delay for the new. Where
    // an element answers tooltipAt the hover is the thing under the pointer, so crossing into another
    // element inside the same thing (a target sitting on a key) is not a new one.
    bool perItem = false;
    const Element* source = findTooltip(tooltipHovered_, event.scenePosition, perItem);
    if (!perItem || tooltipAnchor_ != TooltipAnchor{source, tooltipItem_.id}) {
        armTooltip(source, perItem);
    }
    if (host_ != nullptr) {
        if (moved) {
            host_->cursorChanged(cursor());
        }
        if (tooltipPending_) {
            host_->requestFrame();
        }
    }
}

namespace {

/// Cuts shaped text into glyph runs no wider than `wrap` and returns the widest. A line breaks
/// after the last space that fits; a word with no such space is cut mid-word, so nothing is wider
/// than `wrap` except a single glyph that is wider on its own. A space that overflows hangs off the
/// end rather than starting a line, and trailing spaces are not measured. The rule is TextArea's
/// (`wrapLines`), narrowed to one paragraph and reusing what the shaper already produced: no text is
/// reshaped, and no glyph is dropped.
float wrapIntoRuns(const text::FontSpec& spec, std::string_view utf8, const std::vector<text::ShapedGlyph>& glyphs,
                   const text::FontMetrics& metrics, float wrap, std::vector<GlyphRun>& runs) {
    runs.clear();
    const float pad = spec.sizePx / 3.0f; // ink overhangs the advance a little; layoutLine pads the same
    float widest = 0.0f;
    std::size_t lineStart = 0;
    std::size_t lastBreak = std::string_view::npos; // a glyph a break before it is allowed at
    float x0 = 0.0f;
    const auto isSpace = [&](std::size_t glyph) {
        const std::size_t at = glyphs[glyph].cluster;
        return at < utf8.size() && utf8[at] == ' ';
    };
    const auto push = [&](std::size_t end) {
        // The line's width ends at its last glyph that is not a trailing space, so a break's space
        // does not widen the box.
        std::size_t last = end;
        while (last > lineStart && isSpace(last - 1)) {
            --last;
        }
        const float width = last > lineStart ? std::max(glyphs[last - 1].x + glyphs[last - 1].advance - x0, 0.0f) : 0.0f;
        GlyphRun& run = runs.emplace_back();
        run.font = spec.font;
        run.sizePx = spec.sizePx;
        run.weight = spec.weight;
        run.glyphs.reserve(end - lineStart);
        for (std::size_t g = lineStart; g < end; ++g) {
            run.glyphs.push_back(PositionedGlyph{glyphs[g].glyph, Point{glyphs[g].x - x0, glyphs[g].y}});
        }
        run.bounds = Rect::fromLTRB(-pad, -metrics.ascent - pad, width + pad, metrics.descent + pad);
        widest = std::max(widest, width);
    };
    for (std::size_t i = 0; i < glyphs.size(); ++i) {
        const std::size_t at = glyphs[i].cluster;
        if (i > lineStart && at > 0 && at <= utf8.size() && utf8[at - 1] == ' ') {
            lastBreak = i;
        }
        if (i > lineStart && !isSpace(i) && glyphs[i].x + glyphs[i].advance - x0 > wrap) {
            const std::size_t brk = lastBreak != std::string_view::npos && lastBreak > lineStart ? lastBreak : i;
            push(brk);
            lineStart = brk;
            x0 = glyphs[brk].x;
            lastBreak = std::string_view::npos;
            i = brk; // the loop's increment moves past the first glyph of the new line
        }
    }
    push(glyphs.size());
    return widest;
}

} // namespace

float Scene::tooltipWrapWidth() const noexcept {
    const float themed = theme_.metric(theme::kMetricTooltipWidth, 300.0f);
    const float room = size_.width - 2.0f * (kTooltipPadX + kTooltipMargin);
    // Never below one word's worth: a scene this narrow cannot show a tooltip properly either way,
    // and the box is clamped to it below.
    return std::max(std::min(themed, room), 16.0f);
}

void Scene::showTooltip() {
    tooltipPending_ = false;
    bool perItem = false;
    const Element* source = findTooltip(tooltipHovered_, pointerScene_, perItem);
    // The text is read now, as a tooltip()'s always was, and so is the thing under the pointer: if
    // the things moved under a pointer that did not, the one it rests on is what it rested for.
    tooltipAnchor_ = perItem ? TooltipAnchor{source, tooltipItem_.id} : TooltipAnchor{};
    if (source == nullptr || (perItem && tooltipItem_.text.empty())) {
        return;
    }
    tooltipText_ = perItem ? tooltipItem_.text : source->tooltip();
    const float wrap = tooltipWrapWidth();
    tooltipRuns_.clear();
    // Without fonts: a nominal box, wrapped by the same rule so a headless scene's rectangle is the
    // shape the real one would have.
    float width = static_cast<float>(tooltipText_.size()) * 7.0f;
    tooltipLines_ = static_cast<std::size_t>(std::ceil(std::max(width, 1.0f) / wrap));
    width = std::min(width, wrap);
    tooltipLineHeight_ = 18.0f;
    float height = static_cast<float>(tooltipLines_) * tooltipLineHeight_;
    if (fonts_ != nullptr) {
        const ThemeFont& role = theme_.font(theme::kFontSmall);
        text::FontSpec spec;
        spec.sizePx = role.sizePx;
        spec.weight = role.weight;
        const auto id = fonts_->defaultFont();
        spec.font = id.ok() ? id.value() : text::kNoFont;
        if (spec.font != text::kNoFont) {
            tooltipScratch_.clear();
            float advance = 0.0f;
            tooltipMetrics_ = fonts_->metrics(spec);
            if (fonts_->shaper().shape(spec, tooltipText_, tooltipScratch_, advance).ok()) {
                width = wrapIntoRuns(spec, tooltipText_, tooltipScratch_, tooltipMetrics_, wrap, tooltipRuns_);
                tooltipLines_ = tooltipRuns_.size();
                tooltipLineHeight_ = tooltipMetrics_.lineHeight();
                // The first line is the text's own height; every line after it adds a line's worth.
                height = tooltipMetrics_.ascent + tooltipMetrics_.descent +
                         static_cast<float>(tooltipLines_ - 1) * tooltipLineHeight_;
            }
        }
    }
    // Below and to the right of the pointer, above it when there is no room below, and inside the
    // scene either way: the width is bounded by the wrap, the height by the scene itself (a tooltip
    // too tall for the window is cut by the clip in paint() rather than drawn outside it).
    Rect r{pointerScene_.x + 12.0f, pointerScene_.y + 20.0f, width + 2.0f * kTooltipPadX, height + 2.0f * kTooltipPadY};
    r.width = std::min(r.width, std::max(size_.width - 2.0f * kTooltipMargin, 0.0f));
    r.height = std::min(r.height, std::max(size_.height - 2.0f * kTooltipMargin, 0.0f));
    if (r.bottom() > size_.height - kTooltipMargin) {
        r.y = pointerScene_.y - 8.0f - r.height;
    }
    r.x = std::clamp(r.x, kTooltipMargin, std::max(size_.width - kTooltipMargin - r.width, kTooltipMargin));
    r.y = std::clamp(r.y, kTooltipMargin, std::max(size_.height - kTooltipMargin - r.height, kTooltipMargin));
    tooltipRect_ = r;
    tooltipShown_ = true;
    // A look's shadow or glow reaches past the box; what it paints is damaged with it, and again
    // when the tooltip hides.
    const Look* look = look::resolve(theme_, looks_, LookPart::Tooltip);
    tooltipReach_ = look != nullptr ? std::max(look->reach(LookPart::Tooltip, r, theme_), 0.0f) : 0.0f;
    addDamage(r.outset(damageSlack_ + tooltipReach_, damageSlack_ + tooltipReach_));
    if (host_ != nullptr) {
        host_->requestFrame();
    }
}

void Scene::hideTooltip() {
    if (!tooltipShown_) {
        return;
    }
    tooltipShown_ = false;
    addDamage(tooltipRect_.outset(damageSlack_ + tooltipReach_, damageSlack_ + tooltipReach_));
    if (host_ != nullptr) {
        host_->requestFrame();
    }
}

void Scene::pointer(PointerEvent event) {
    if (event.kind == PointerKind::Move || event.kind == PointerKind::Down) {
        pointerScene_ = event.scenePosition;
    }
    if (event.kind == PointerKind::Down || event.kind == PointerKind::Wheel) {
        hideTooltip();
        tooltipPending_ = false; // until the pointer rests on something else
    }
    // A press, a pointer that leaves and a pointer that moves away each end a scroll gesture.
    if (wheelLatch_ != nullptr &&
        (event.kind == PointerKind::Down || event.kind == PointerKind::Leave || event.kind == PointerKind::Cancel ||
         (event.kind == PointerKind::Move && !nearWheelLatch(event.scenePosition)))) {
        wheelLatch_ = nullptr;
    }
    switch (event.kind) {
    case PointerKind::Move: {
        if (captured_ != nullptr) {
            event.position = captured_->fromScene(event.scenePosition);
            static_cast<void>(captured_->onPointer(event));
            return;
        }
        Element* target = hitTest(event.scenePosition);
        const SemanticId targetId = target != nullptr ? target->semanticId() : SemanticId{};
        setHovered(target, event);
        if (target == nullptr || semantics_->alive(targetId)) { // a hover callback may have removed it
            static_cast<void>(dispatchPointer(target, event));
        }
        return;
    }
    case PointerKind::Down: {
        Element* target = captured_ != nullptr ? captured_ : hitTest(event.scenePosition);
        // The hover, the focus and the press each run element callbacks, and any of them may take
        // elements out of the scene, the target among them (dispatchPointer says how). A press whose
        // target left before it was delivered is dropped; a handler that left inside its own callback is
        // not captured and not marked pressed - until 2026-11-11 both were written through the pointer.
        const SemanticId targetId = target != nullptr ? target->semanticId() : SemanticId{};
        if (captured_ == nullptr) {
            setHovered(target, event);
        }
        if (target != nullptr && !semantics_->alive(targetId)) {
            return;
        }
        // A press focuses the nearest focusable ancestor-or-self; clicking elsewhere blurs.
        Element* focusTarget = target;
        while (focusTarget != nullptr && !(focusTarget->focusable() && focusTarget->enabled())) {
            focusTarget = focusTarget->parent();
        }
        setFocus(focusTarget);
        if (target != nullptr && !semantics_->alive(targetId)) {
            return;
        }
        Element* handler = dispatchPointer(target, event);
        if (handler != nullptr && captured_ == nullptr) {
            captured_ = handler;
            captureButton_ = event.button;
            if (event.button == PointerButton::Primary) {
                handler->pressed_ = true;
                handler->requestPaint();
            }
        }
        return;
    }
    case PointerKind::Up: {
        Element* target = captured_ != nullptr ? captured_ : hitTest(event.scenePosition);
        if (target != nullptr) {
            const SemanticId targetId = target->semanticId();
            event.position = target->fromScene(event.scenePosition);
            const bool took = target->onPointer(event);
            if (!took && captured_ == nullptr && semantics_->alive(targetId)) { // still here: its parent can be asked
                static_cast<void>(dispatchPointer(target->parent(), event));
            }
        }
        if (captured_ != nullptr && event.button == captureButton_) {
            Element* released = captured_;
            captured_ = nullptr;
            captureButton_ = PointerButton::None;
            if (released->pressed_) {
                released->pressed_ = false;
                released->requestPaint();
            }
            // Hover follows the pointer again.
            PointerEvent move = event;
            move.kind = PointerKind::Move;
            setHovered(hitTest(event.scenePosition), move);
        }
        return;
    }
    case PointerKind::Wheel: {
        if (captured_ != nullptr) {
            static_cast<void>(dispatchPointer(captured_, event));
            return;
        }
        // While a scroll holds the wheel, the notch is the container's to take or to let pass up;
        // what the scroll has brought under the pointer is not asked.
        Element* held = heldWheel(event);
        Element* taker = dispatchPointer(held != nullptr ? held : hitTest(event.scenePosition), event);
        if (taker != nullptr && taker->latchesWheel()) {
            if (held == nullptr) {
                wheelLatchAt_ = event.scenePosition; // a scroll begins here
            }
            wheelLatch_ = taker;
            wheelLatchTime_ = event.time;
        } else if (taker != nullptr || held == nullptr) {
            wheelLatch_ = nullptr;
        }
        return;
    }
    case PointerKind::Leave: {
        if (captured_ == nullptr) {
            setHovered(nullptr, event);
        }
        return;
    }
    case PointerKind::Cancel: {
        cancelPointer();
        return;
    }
    case PointerKind::Enter:
        return;
    }
}

void Scene::cancelPointer() {
    hideTooltip();
    tooltipPending_ = false;
    wheelLatch_ = nullptr;
    if (dropTarget_ != nullptr) {
        // Whatever took the pointer away (the window deactivating, its host reclaiming it) ends
        // a drag over the scene as well; the platform's own Leave may never arrive.
        DropEvent leave;
        leave.kind = DropKind::Leave;
        leave.scenePosition = {-1.0f, -1.0f};
        setDropTarget(nullptr, leave);
    }
    if (captured_ != nullptr) {
        PointerEvent cancel;
        cancel.kind = PointerKind::Cancel;
        cancel.scenePosition = {-1.0f, -1.0f};
        cancel.position = captured_->fromScene(cancel.scenePosition);
        Element* released = captured_;
        const SemanticId releasedId = released->semanticId();
        captured_ = nullptr;
        captureButton_ = PointerButton::None;
        static_cast<void>(released->onPointer(cancel));
        if (semantics_->alive(releasedId) && released->pressed_) { // it may have left inside the callback
            released->pressed_ = false;
            released->requestPaint();
        }
    }
    PointerEvent leave;
    leave.kind = PointerKind::Leave;
    leave.scenePosition = {-1.0f, -1.0f};
    setHovered(nullptr, leave);
}

void Scene::key(const KeyEvent& event) {
    static_cast<void>(dispatchKey(event));
}

bool Scene::dispatchKey(const KeyEvent& event) {
    if (event.kind == KeyKind::Down) {
        hideTooltip();
        tooltipPending_ = false;
    }
    Element* e = focused_;
    while (e != nullptr) {
        if (e->enabled()) {
            // As for the pointer (dispatchPointer): a key may close and remove what handles it.
            const SemanticId id = e->semanticId();
            if (e->onKey(event)) {
                return true;
            }
            if (!semantics_->alive(id)) {
                break;
            }
        }
        e = e->parent();
    }
    if (shortcut_ && shortcut_(event)) {
        return true;
    }
    if (event.kind == KeyKind::Down && event.key == Key::Tab && !event.modifiers.control && !event.modifiers.alt) {
        return focusNext(event.modifiers.shift);
    }
    return false;
}

void Scene::setFocus(Element* element) {
    if (element != nullptr && (!element->focusable() || !element->enabled() || element->scene() != this)) {
        return;
    }
    // A modal scope keeps the focus, and Tab is not the only way in, so the programmatic route is
    // shut here too. Null is always allowed: closing a popup clears the focus before its owner
    // gives it back.
    if (element != nullptr) {
        const Element* scope = modalScope();
        if (scope != nullptr && element != scope && !scope->isAncestorOf(*element)) {
            return;
        }
    }
    if (element == focused_) {
        return;
    }
    Element* previous = focused_;
    focused_ = element;
    if (previous != nullptr) {
        // As for the pointer (dispatchPointer): a callback may take the element it is told through out
        // of the scene. elementDetached() empties focused_ of an element that leaves, which is what
        // keeps the next block from an element the blur removed - and what made focused_ null under
        // an element that left inside its own focus callback, which was then repainted through it.
        const SemanticId previousId = previous->semanticId();
        previous->focused_ = false;
        previous->onFocusChanged(false);
        if (semantics_->alive(previousId)) {
            previous->requestPaint();
        }
    }
    if (focused_ != nullptr) {
        Element* const taker = focused_;
        const SemanticId takerId = taker->semanticId();
        taker->focused_ = true;
        taker->onFocusChanged(true);
        if (semantics_->alive(takerId)) {
            taker->requestPaint();
            reveal(*taker); // scrolling ancestors bring the focus into view, nearest first
        }
    }
    semantics_->post(SemanticChange::FocusMoved, focused_ != nullptr ? focused_->semanticId() : SemanticId{},
                     kNoSemanticItem);
}

namespace {

void collectFocusable(Element& element, std::vector<Element*>& out) {
    if (!element.visible() || !element.enabled()) {
        return;
    }
    if (element.focusable()) {
        out.push_back(&element);
    }
    for (const std::unique_ptr<Element>& c : element.children()) {
        collectFocusable(*c, out);
    }
}

} // namespace

bool Scene::focusNext(bool reverse) {
    std::vector<Element*> order;
    // Inside an open modal scope the tab ring is the scope's own: without this, Tab walks straight
    // out of a sheet into the content behind it, which the pointer is already barred from.
    Element* scope = modalScope();
    collectFocusable(scope != nullptr ? *scope : *root_, order);
    if (order.empty()) {
        return false;
    }
    std::size_t index = 0;
    const auto current = std::find(order.begin(), order.end(), focused_);
    if (current == order.end()) {
        index = reverse ? order.size() - 1 : 0;
    } else {
        const std::size_t i = static_cast<std::size_t>(current - order.begin());
        index = reverse ? (i == 0 ? order.size() - 1 : i - 1) : (i + 1) % order.size();
    }
    setFocus(order[index]);
    return true;
}

Cursor Scene::cursor() const noexcept {
    const Element* e = captured_ != nullptr ? captured_ : hovered_;
    return e != nullptr ? e->cursor() : Cursor::Arrow;
}

// ---- clipboard ---------------------------------------------------------------------------------

void Scene::setClipboardText(std::string_view text) {
    clipboard_ = text;
    if (host_ != nullptr) {
        static_cast<void>(host_->writeClipboardText(text));
    }
}

std::string Scene::clipboardText() const {
    std::string out;
    if (host_ != nullptr && host_->readClipboardText(out)) {
        return out;
    }
    return clipboard_;
}

// ---- files ---------------------------------------------------------------------------------------

bool Scene::fileDialogsAvailable() const noexcept { return host_ != nullptr && host_->supportsFileDialogs(); }

bool Scene::chooseFiles(const FileDialogRequest& request, FileDialogCallback done) {
    return askForFiles(nullptr, request, std::move(done));
}

bool Scene::chooseFiles(Element& asker, const FileDialogRequest& request, FileDialogCallback done) {
    return askForFiles(&asker, request, std::move(done));
}

void Scene::forgetDialog(const PendingDialog* pending) noexcept {
    const auto it = std::find_if(pendingDialogs_.begin(), pendingDialogs_.end(),
                                 [pending](const std::shared_ptr<PendingDialog>& p) { return p.get() == pending; });
    if (it != pendingDialogs_.end()) {
        pendingDialogs_.erase(it);
    }
}

bool Scene::askForFiles(Element* asker, const FileDialogRequest& request, FileDialogCallback done) {
    if (host_ == nullptr || !done) {
        return false;
    }
    auto pending = std::make_shared<PendingDialog>();
    pending->asker = asker;
    // The scene holds the only owning reference: a weak one that no longer locks belongs to a scene
    // that has been destroyed since, and then there is nobody left to call back.
    std::weak_ptr<PendingDialog> weak = pending;
    const bool asked = host_->requestFileDialog(request, [this, weak, done = std::move(done)](const FileDialogResult& result) {
        const std::shared_ptr<PendingDialog> live = weak.lock();
        if (live == nullptr) {
            return;
        }
        const bool wanted = live->live;
        forgetDialog(live.get());
        if (wanted) {
            done(result);
        }
    });
    if (!asked) {
        return false;
    }
    pendingDialogs_.push_back(std::move(pending));
    return true;
}

bool Scene::fileDragsAvailable() const noexcept { return host_ != nullptr && host_->supportsFileDrags(); }

bool Scene::dragFiles(Element& asker, std::vector<std::string> paths, FileDragCallback done) {
    if (host_ == nullptr || paths.empty() || captured_ != &asker || !pendingDrags_.empty()) {
        return false;
    }
    auto pending = std::make_shared<PendingDialog>();
    pending->asker = &asker;
    std::weak_ptr<PendingDialog> weak = pending;
    // Held before the host is asked, so that even a host that answered at once would find it.
    pendingDrags_.push_back(pending);
    const bool started = host_->requestFileDrag(std::move(paths), [this, weak, done = std::move(done)](FileDragOutcome outcome) {
        const std::shared_ptr<PendingDialog> live = weak.lock();
        if (live == nullptr) {
            return; // the scene, or its host, has gone since: nobody to tell
        }
        const bool wanted = live->live;
        forgetDrag(live.get());
        if (wanted && done) {
            done(outcome);
        }
    });
    if (!started) {
        forgetDrag(pending.get());
        return false;
    }
    return true;
}

void Scene::forgetDrag(const PendingDialog* pending) noexcept {
    const auto it = std::find_if(pendingDrags_.begin(), pendingDrags_.end(),
                                 [pending](const std::shared_ptr<PendingDialog>& p) { return p.get() == pending; });
    if (it != pendingDrags_.end()) {
        pendingDrags_.erase(it);
    }
}

void Scene::setDropTarget(Element* element, const DropEvent& event) {
    if (element == dropTarget_) {
        return;
    }
    Element* previous = dropTarget_;
    dropTarget_ = element;
    if (previous != nullptr) {
        previous->dropHovered_ = false;
        previous->requestPaint();
        DropEvent leave;
        leave.kind = DropKind::Leave;
        leave.scenePosition = event.scenePosition;
        leave.position = previous->fromScene(event.scenePosition);
        leave.modifiers = event.modifiers;
        leave.time = event.time;
        static_cast<void>(previous->onDrop(leave));
    }
    if (dropTarget_ != nullptr) {
        dropTarget_->dropHovered_ = true;
        dropTarget_->requestPaint();
    }
}

bool Scene::drop(const DropEvent& event) {
    // Files this scene is dragging out, let go over the window they came from, are not a drop: a
    // flick of the wrist would otherwise hand a product its own render back as a new sample.
    if (!pendingDrags_.empty() && event.kind != DropKind::Leave) {
        return false;
    }
    // A drag is not a press: it never focuses, captures or hovers, and the tooltip that was waiting
    // for the pointer to rest has nothing to do with it.
    switch (event.kind) {
    case DropKind::Over: {
        // The tooltip's anchor belongs to the pointer, which has not moved; only the waiting
        // tooltip is called off, because a drag over an element is not a rest on it.
        hideTooltip();
        tooltipPending_ = false;
        Element* taker = nullptr;
        DropEvent over = event;
        for (Element* e = hitTest(event.scenePosition); e != nullptr; e = e->parent()) {
            if (!e->enabled()) {
                continue;
            }
            over.position = e->fromScene(event.scenePosition);
            if (e->onDrop(over)) {
                taker = e;
                break;
            }
        }
        // The element that took the Over is the target; the one that had it hears a Leave. The
        // taker was told by the very event that chose it, so it is not told again.
        setDropTarget(taker, event);
        return dropTarget_ != nullptr;
    }
    case DropKind::Leave:
        setDropTarget(nullptr, event);
        return false;
    case DropKind::Drop: {
        Element* target = dropTarget_;
        if (target == nullptr) {
            // A platform that lets go without a move first: the drop finds its own taker, the
            // way an Over would have.
            DropEvent over = event;
            over.kind = DropKind::Over;
            static_cast<void>(drop(over));
            target = dropTarget_;
        }
        if (target == nullptr) {
            return false;
        }
        // The target stops being one before it hears the drop, so that whatever the drop does to
        // the tree (loading a preset, replacing a panel) cannot leave a dangling target behind.
        dropTarget_ = nullptr;
        target->dropHovered_ = false;
        target->requestPaint();
        DropEvent drop = event;
        drop.position = target->fromScene(event.scenePosition);
        return target->onDrop(drop);
    }
    }
    return false;
}

// ---- element bookkeeping -----------------------------------------------------------------------

void Scene::elementAttached(Element& element) {
    // Minted here rather than lazily on a bridge's first look, because a bridge that attaches to a
    // scene already built must find the identities the tree is already carrying.
    element.semanticId_ = semantics_->mint(element);
    if (element.focusScope() != FocusScope::None) {
        ++scopeCount_;
        if (element.visible()) {
            scopeOpened(element);
        }
    }
    semantics_->post(SemanticChange::TreeChanged, element.parent() != nullptr ? element.parent()->semanticId() : SemanticId{},
                     kNoSemanticItem);
    markLayoutDirty();
}

void Scene::elementDetached(Element& element) {
    if (hovered_ == &element) {
        hovered_ = nullptr;
    }
    if (tooltipHovered_ == &element) {
        tooltipHovered_ = nullptr;
    }
    if (captured_ == &element) {
        captured_ = nullptr;
        captureButton_ = PointerButton::None;
    }
    if (focused_ == &element) {
        focused_ = nullptr;
    }
    if (dropTarget_ == &element) {
        dropTarget_ = nullptr;
    }
    if (tooltipAnchor_.source == &element) {
        tooltipAnchor_ = {}; // another element may be made at the same address
    }
    if (wheelLatch_ == &element) {
        wheelLatch_ = nullptr;
    }
    // A dialog this element asked for outlives it: the answer is thrown away rather than delivered
    // to something that has left the tree.
    for (const std::shared_ptr<PendingDialog>& pending : pendingDialogs_) {
        if (pending->asker == &element) {
            pending->live = false;
        }
    }
    for (const std::shared_ptr<PendingDialog>& pending : pendingDrags_) {
        if (pending->asker == &element) {
            pending->live = false; // the drag goes on (the platform has it); its end is not reported
        }
    }
    const auto it = std::find(animating_.begin(), animating_.end(), &element);
    if (it != animating_.end()) {
        animating_.erase(it);
    }
    // The frame in progress ticks from a copy (Scene::frame): its place there is emptied, not erased.
    std::replace(ticking_.begin(), ticking_.end(), &element, static_cast<Element*>(nullptr));
    if (!inPaint_) {
        addDamage(element.inkBounds());
        markLayoutDirty();
    }
    if (element.focusScope() != FocusScope::None && scopeCount_ > 0) {
        --scopeCount_;
    }
    // Last, so everything above still sees a resolvable identity. detach() runs while the element
    // is alive, so nothing here touches a destroyed object.
    semantics_->post(SemanticChange::Removed, element.semanticId_, kNoSemanticItem);
    semantics_->retire(element.semanticId_);
    element.semanticId_ = SemanticId{};
}

void Scene::setAnimating(Element& element, bool animating) {
    const auto it = std::find(animating_.begin(), animating_.end(), &element);
    if (animating && it == animating_.end()) {
        animating_.push_back(&element);
        if (host_ != nullptr) {
            host_->requestFrame();
        }
    } else if (!animating && it != animating_.end()) {
        animating_.erase(it);
    }
}

// ---- semantics ---------------------------------------------------------------------------------

void Scene::collectSemantics(const Element& element, const SemanticWalk& walk, SemanticTree& out) const {
    if (!element.visible()) {
        return;
    }
    SemanticWalk down = walk;
    // A clipping ancestor narrows what is on screen for everything below it. Clipped nodes are
    // MARKED, never pruned: an assistive technology moves to an off-screen row and then asks for it
    // to be scrolled in, which a node that is not in the tree can never be.
    if (element.clipsChildren()) {
        down.clip = walk.clip.intersection(element.childClip().translated(element.toScene({0.0f, 0.0f})));
    }
    if (&element == walk.modal) {
        down.insideModal = true;
        down.onModalPath = false;
    }
    SemanticNode node;
    detail::fillSemanticNode(element, node);
    if (node.role != SemanticRole::None) {
        node.parentId = walk.parentId;
        node.parent = walk.parent;
        node.depth = walk.depth;
        node.offscreen = !walk.clip.intersects(element.sceneBounds());
        node.modal = &element == walk.modal;
        // Everything outside an open modal scope is inert, except the scope's own ancestors: a
        // reader reaches a dialog by walking root to dialog, and calling that path unusable is
        // wrong.
        node.inert = walk.modal != nullptr && !walk.insideModal && !walk.onModalPath && &element != walk.modal;
        down.parent = static_cast<std::uint32_t>(out.nodes.size());
        down.parentId = node.id;
        down.depth = walk.depth + 1;
        out.nodes.push_back(std::move(node));
    }
    for (const std::unique_ptr<Element>& c : element.children()) {
        SemanticWalk childWalk = down;
        // An ancestor of the open scope is on the path to it; a sibling of that ancestor is not.
        childWalk.onModalPath = down.onModalPath && (walk.modal == nullptr || c->isAncestorOf(*walk.modal) || c.get() == walk.modal);
        collectSemantics(*c, childWalk, out);
    }
}

void Scene::semantics(SemanticTree& out) const {
    out.clear();
    SemanticWalk walk;
    walk.parentId = root_->semanticId();
    walk.clip = {0.0f, 0.0f, size_.width, size_.height};
    walk.modal = modalScope();
    walk.onModalPath = walk.modal != nullptr;
    collectSemantics(*root_, walk, out);
}

void Scene::flushSemanticEvents() {
    const auto surface = semantics_;
    surface->flush();
}

namespace {

/// The visible, enabled elements that declare a scope. Pruned rather than filtered: a scope inside
/// a hidden or disabled panel confines nothing, which is what stops a popup that was hidden without
/// being closed from trapping the keyboard inside an invisible subtree.
void collectScopes(Element& element, std::vector<Element*>& out) {
    if (!element.visible() || !element.enabled()) {
        return;
    }
    if (element.focusScope() == FocusScope::Modal) {
        out.push_back(&element);
    }
    for (const std::unique_ptr<Element>& c : element.children()) {
        collectScopes(*c, out);
    }
}

} // namespace

Element* Scene::modalScope() const noexcept {
    if (scopeCount_ == 0) {
        return nullptr;
    }
    std::vector<Element*> scopes;
    collectScopes(*root_, scopes);
    Element* innermost = nullptr;
    for (Element* scope : scopes) {
        // The highest serial is the one opened last. Tree order would be wrong: a dropdown builds
        // its popup once and thereafter only shows and hides it, so its position records when it
        // was first used, not when it was last opened.
        if (innermost == nullptr || scope->scopeSerial_ >= innermost->scopeSerial_) {
            innermost = scope;
        }
    }
    return innermost;
}

void Scene::setModalCollapseOpener(Element& modal, const Element* opener) noexcept {
    const SemanticId modalId = modal.semanticId();
    if (modal.parent() != root_.get() || modal.focusScope() != FocusScope::Modal ||
        semantics_->resolve(modalId) != &modal) {
        return;
    }
    auto& binding = semantics_->slots_[modalId.slot].collapseOpener;
    binding = {};
    if (opener != nullptr && opener != root_.get() && opener != &modal && !modal.isAncestorOf(*opener) &&
        isOperable(modal) && isOperable(*opener) && semantics_->resolve(opener->semanticId()) == opener) {
        binding = opener->semanticId();
    }
}

void Scene::scopeOpened(Element& element) {
    element.scopeSerial_ = nextScopeSerial_++;
    setModalCollapseOpener(element, nullptr);
}

void Scene::focusScopeChanged(Element& element, FocusScope was) {
    if (was == FocusScope::None && element.focusScope() != FocusScope::None) {
        ++scopeCount_;
        if (element.visible()) {
            scopeOpened(element);
        }
    } else if (was != FocusScope::None && element.focusScope() == FocusScope::None && scopeCount_ > 0) {
        --scopeCount_;
    }
}

void Scene::reveal(Element& element) {
    for (Element* p = element.parent(); p != nullptr; p = p->parent()) {
        p->revealDescendant(element);
    }
}

bool Scene::isOperable(const Element& element) const noexcept {
    if (element.scene() != this) {
        return false;
    }
    // setEnabled does not propagate, so the ancestors must be asked: a child of a disabled panel is
    // already unreachable by pointer, and a verb may not be a way around that.
    for (const Element* e = &element; e != nullptr; e = e->parent()) {
        if (!e->visible() || !e->enabled()) {
            return false;
        }
    }
    return true;
}

void Scene::notifySemantics(const Element& element, SemanticChange change, std::uint32_t item) {
    semantics_->post(change, element.semanticId(), item);
}

void Scene::requestSemanticFlush() {
    if (host_ != nullptr) {
        host_->requestFrame();
    }
}

} // namespace keel::ui
