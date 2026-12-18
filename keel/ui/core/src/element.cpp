#include <keel/ui/core/element.hpp>

#include <keel/base/assert.hpp>
#include <keel/ui/core/layout.hpp>
#include <keel/ui/core/scene.hpp>

#include <algorithm>
#include <cmath>

namespace keel::ui {

Element::Element() = default;

Element::~Element() {
    // Children go first, while the parent chain is still intact for their detach hooks.
    clearChildren();
    KEEL_ASSERT(scene_ == nullptr || parent_ == nullptr || true);
}

// ---- tree --------------------------------------------------------------------------------------

Element& Element::add(std::unique_ptr<Element> child) {
    KEEL_EXPECT(child != nullptr && child->parent_ == nullptr);
    Element& ref = *child;
    ref.parent_ = this;
    children_.push_back(std::move(child));
    if (scene_ != nullptr) {
        ref.attach(scene_);
    }
    requestLayout();
    return ref;
}

std::unique_ptr<Element> Element::remove(Element& child) {
    const auto it = std::find_if(children_.begin(), children_.end(),
                                 [&child](const std::unique_ptr<Element>& c) { return c.get() == &child; });
    if (it == children_.end()) {
        return nullptr;
    }
    std::unique_ptr<Element> owned = std::move(*it);
    children_.erase(it);
    if (owned->scene_ != nullptr) {
        owned->detach();
    }
    owned->parent_ = nullptr;
    requestPaint(owned->bounds());
    requestLayout();
    return owned;
}

void Element::clearChildren() {
    while (!children_.empty()) {
        std::unique_ptr<Element> owned = std::move(children_.back());
        children_.pop_back();
        if (owned->scene_ != nullptr) {
            owned->detach();
        }
        owned->parent_ = nullptr;
    }
    if (scene_ != nullptr) {
        requestLayout();
        requestPaint();
    }
}

bool Element::isAncestorOf(const Element& other) const noexcept {
    for (const Element* e = other.parent_; e != nullptr; e = e->parent_) {
        if (e == this) {
            return true;
        }
    }
    return false;
}

Element* Element::find(std::string_view id) noexcept {
    if (!id.empty() && id_ == id) {
        return this;
    }
    for (const std::unique_ptr<Element>& c : children_) {
        if (Element* found = c->find(id)) {
            return found;
        }
    }
    return nullptr;
}

void Element::attach(Scene* scene) {
    scene_ = scene;
    scene_->elementAttached(*this);
    onAttached();
    for (const std::unique_ptr<Element>& c : children_) {
        c->attach(scene);
    }
}

void Element::detach() {
    for (const std::unique_ptr<Element>& c : children_) {
        c->detach();
    }
    onDetached();
    if (scene_ != nullptr) {
        scene_->elementDetached(*this);
    }
    scene_ = nullptr;
    hovered_ = false;
    focused_ = false;
    pressed_ = false;
    dropHovered_ = false;
}

// ---- geometry ----------------------------------------------------------------------------------

void Element::setBounds(const Rect& bounds) {
    if (bounds == bounds_) {
        return;
    }
    if (scene_ != nullptr && parent_ != nullptr) {
        // Damage both the old and the new place, with whatever the element paints beyond them; the
        // parent's coordinates map to the scene.
        const Point origin = parent_->toScene({0.0f, 0.0f});
        scene_->addDamage(bounds_.translated(origin).outset(inkOutset_, inkOutset_));
        scene_->addDamage(bounds.translated(origin).outset(inkOutset_, inkOutset_));
    }
    const bool resized = bounds.size() != bounds_.size();
    bounds_ = bounds;
    if (resized && !children_.empty() && scene_ != nullptr && !scene_->inPaint_) {
        scene_->markLayoutDirty();
    }
}

Point Element::toScene(Point local) const noexcept {
    Point p = local;
    for (const Element* e = this; e != nullptr; e = e->parent_) {
        p += e->bounds_.origin();
    }
    return p;
}

Point Element::fromScene(Point scene) const noexcept {
    Point p = scene;
    for (const Element* e = this; e != nullptr; e = e->parent_) {
        p -= e->bounds_.origin();
    }
    return p;
}

Rect Element::sceneBounds() const noexcept { return {toScene({0.0f, 0.0f}), bounds_.size()}; }

Rect Element::inkBounds() const noexcept { return sceneBounds().outset(inkOutset_, inkOutset_); }

void Element::setLook(std::string_view name) {
    if (look_ == name) {
        return;
    }
    look_ = name;
    requestPaint();
}

void Element::setInkOutset(float dips) {
    const float outset = std::isfinite(dips) ? std::max(dips, 0.0f) : 0.0f;
    if (outset == inkOutset_) {
        return;
    }
    if (scene_ != nullptr) {
        scene_->addDamage(inkBounds()); // what the old outset painted goes
    }
    inkOutset_ = outset;
    requestPaint();
}

Rect Element::contentBounds() const noexcept {
    const Edges& p = layout_.padding;
    return {p.left, p.top, std::max(bounds_.width - p.horizontal(), 0.0f), std::max(bounds_.height - p.vertical(), 0.0f)};
}

// ---- style -------------------------------------------------------------------------------------

void Element::setLayout(const LayoutStyle& style) {
    layout_ = style;
    requestLayout();
}

void Element::setVisible(bool visible) {
    if (visible_ == visible) {
        return;
    }
    visible_ = visible;
    requestPaint();
    requestLayout();
    if (!visible && scene_ != nullptr) {
        // A hidden element keeps no focus. Popup::close said so for itself and nothing else did: a page
        // hidden by its tabs, or any panel hidden by a product, kept the keyboard for the field inside it,
        // which went on taking typed text unseen and went on animating its caret, so the window's frame
        // timer never stopped (found by reading, 2026-11-11). Whoever hides it may place the focus after.
        const Element* focused = scene_->focused();
        if (focused != nullptr && (focused == this || isAncestorOf(*focused))) {
            scene_->setFocus(nullptr);
        }
    }
    // A scope that becomes visible takes the keyboard from whatever held it before, and a subtree
    // appearing or disappearing is a structural change a bridge must re-read.
    if (scene_ != nullptr && scope_ != FocusScope::None && visible) {
        scene_->scopeOpened(*this);
    }
    semanticChanged(SemanticChange::TreeChanged);
}

void Element::setEnabled(bool enabled) {
    if (enabled_ == enabled) {
        return;
    }
    enabled_ = enabled;
    onEnabledChanged(enabled);
    semanticChanged(SemanticChange::StateChanged);
    requestPaint();
}

void Element::setOpacity(float opacity) {
    opacity = std::clamp(opacity, 0.0f, 1.0f);
    if (opacity_ == opacity) {
        return;
    }
    opacity_ = opacity;
    requestPaint();
}

void Element::setLayerEffect(const LayerEffect& effect) {
    // Typical eyes see the subtree as it is: no layer at all.
    const LayerEffect e = effect.kind == LayerEffectKind::Vision && effect.vision == ColorVision::Typical ? LayerEffect{} : effect;
    if (layerEffect_ == e) {
        return;
    }
    layerEffect_ = e;
    requestPaint();
}

void Element::setClipsChildren(bool clips) {
    if (clips_ == clips) {
        return;
    }
    clips_ = clips;
    requestPaint();
}

Rect Element::childClip() const noexcept { return localBounds(); }

const Theme& Element::theme() const noexcept {
    for (const Element* e = this; e != nullptr; e = e->parent_) {
        if (e->themeOverride_) return *e->themeOverride_;
    }
    if (scene_ != nullptr) {
        return scene_->theme();
    }
    static const Theme fallback = Theme::defaultDark();
    return fallback;
}

text::FontLibrary* Element::fonts() const noexcept { return scene_ != nullptr ? scene_->fonts() : nullptr; }

void Element::notifyThemeChanged() {
    onThemeChanged();
    for (const auto& c : children_) c->notifyThemeChanged();
    requestLayout();
    requestPaint();
}

void Element::setThemeOverride(const Theme& value) {
    themeOverride_ = std::make_unique<Theme>(value);
    notifyThemeChanged();
}

void Element::clearThemeOverride() {
    if (!themeOverride_) return;
    themeOverride_.reset();
    notifyThemeChanged();
}

// ---- invalidation ------------------------------------------------------------------------------

void Element::requestPaint() {
    if (scene_ != nullptr) {
        scene_->addDamage(inkBounds());
    }
}

void Element::requestPaint(const Rect& local) {
    if (scene_ != nullptr) {
        scene_->addDamage(local.translated(toScene({0.0f, 0.0f})));
    }
}

void Element::requestLayout() {
    if (scene_ != nullptr) {
        scene_->markLayoutDirty();
    }
}

void Element::setAnimating(bool animating) {
    if (animating_ == animating) {
        return;
    }
    animating_ = animating;
    if (scene_ != nullptr) {
        scene_->setAnimating(*this, animating);
    }
}

// ---- behaviour defaults ------------------------------------------------------------------------

Size Element::measure(const BoxConstraints& constraints) {
    return layout::applySizeStyle(layout_, layout::measureFlex(*this, constraints), constraints);
}

void Element::layoutChildren() { layout::layoutFlex(*this); }

void Element::paint(Painter& painter) { static_cast<void>(painter); }

void Element::paintOverlay(Painter& painter) { static_cast<void>(painter); }

bool Element::hitTest(Point local) const noexcept { return localBounds().contains(local); }

bool Element::tooltipAt(Point local, TooltipItem& out) const {
    static_cast<void>(local);
    static_cast<void>(out);
    return false;
}

void Element::revealDescendant(const Element& target) { static_cast<void>(target); }

bool Element::onPointer(const PointerEvent& event) {
    static_cast<void>(event);
    return false;
}

bool Element::onKey(const KeyEvent& event) {
    static_cast<void>(event);
    return false;
}

bool Element::onDrop(const DropEvent& event) {
    static_cast<void>(event);
    return false;
}

void Element::onFocusChanged(bool focused) { static_cast<void>(focused); }

void Element::onHoverChanged(bool hovered) { static_cast<void>(hovered); }

void Element::onEnabledChanged(bool enabled) { static_cast<void>(enabled); }

void Element::onThemeChanged() {}

void Element::onAttached() {
    if (animating_ && scene_ != nullptr) {
        scene_->setAnimating(*this, true);
    }
}

void Element::onDetached() {}

void Element::tick(double now, double dt) {
    static_cast<void>(now);
    static_cast<void>(dt);
}

void Element::describe(SemanticNode& node) const { static_cast<void>(node); }

base::Status Element::perform(const SemanticRequest& request) {
    static_cast<void>(request);
    return semanticError(SemanticError::Unsupported, "this element offers no such action");
}

std::uint32_t Element::itemCount() const noexcept { return 0; }

bool Element::describeItem(std::uint32_t index, SemanticItem& out) const {
    static_cast<void>(index);
    static_cast<void>(out);
    return false;
}

std::uint32_t Element::itemAtPoint(Point local) const noexcept {
    static_cast<void>(local);
    return kNoSemanticItem;
}

void Element::semanticChanged(SemanticChange change, std::uint32_t item) {
    // The epoch moves even when nothing is listening, because a bridge that attaches later must
    // still be able to tell that the rows it is looking at are not the rows it was told about.
    if (change == SemanticChange::ItemsChanged) {
        ++itemEpoch_;
    }
    if (scene_ != nullptr) {
        scene_->notifySemantics(*this, change, item);
    }
}

void Element::tooltipChanged() {
    if (scene_ != nullptr) {
        scene_->tooltipChanged(*this);
    }
}

void Element::setAccessibleName(std::string name) {
    if (accessibleName_ == name) {
        return;
    }
    accessibleName_ = std::move(name);
    semanticChanged(SemanticChange::NameChanged);
}

void Element::setFocusScope(FocusScope scope) {
    if (scope_ == scope) {
        return;
    }
    const FocusScope was = scope_;
    scope_ = scope;
    if (scene_ != nullptr) {
        scene_->focusScopeChanged(*this, was);
    }
}

} // namespace keel::ui
