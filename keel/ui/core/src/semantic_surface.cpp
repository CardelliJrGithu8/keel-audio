#include <keel/ui/core/semantic_surface.hpp>

#include <keel/ui/core/scene.hpp>

#include <algorithm>
#include <cstddef>
#include <span>
#include <utility>

namespace keel::ui {

namespace detail {

void fillSemanticNode(const Element& element, SemanticNode& node) {
    element.describe(node);
    // The naming chain, most specific first: what the product said this is called, then what the
    // element says about itself, then whatever a sighted user is told on hover - which is the only
    // text many icon buttons have. A product's own word wins, because it is the only one of the
    // three that knows the context.
    if (!element.accessibleName().empty()) {
        node.name = std::string(element.accessibleName());
    } else if (node.name.empty() && !element.tooltip().empty()) {
        node.name = element.tooltip();
    }
    // The element is the authority on these, not its description: a widget that guessed would be a
    // second source of truth that drifts.
    node.focusable = element.focusable();
    node.focused = element.focused();
    node.enabled = element.enabled();
    node.sceneBounds = element.sceneBounds();
    node.id = element.semanticId();
    node.presentational = element.presentational();
    node.itemCount = element.itemCount();
    node.itemEpoch = element.itemEpoch();
    // The two verbs the scene answers itself, so no widget has to declare them and none can get
    // them wrong: anything focusable takes the keyboard, and anything at all can be scrolled to.
    if (element.focusable() && element.enabled()) {
        node.actions.add(SemanticAction::Focus);
    }
    node.actions.add(SemanticAction::Reveal);
}

} // namespace detail

namespace {

/// The role an element reports, without keeping the rest of the description. The collection and
/// the surface both need to know whether an element is a stop in the tree, and asking describe()
/// is what keeps them agreeing with each other rather than with a separate hand-maintained answer.
[[nodiscard]] SemanticRole roleOf(const Element& element) {
    SemanticNode probe;
    element.describe(probe);
    return probe.role;
}

/// Appends the semantic children of `element`, descending through elements that report no role of
/// their own exactly as the tree's collection re-parents their children onto the nearest ancestor
/// that has one. An invisible element takes its whole subtree with it.
void collectChildIds(const Element& element, std::vector<SemanticId>& out) {
    for (const std::unique_ptr<Element>& child : element.children()) {
        if (!child->visible()) {
            continue;
        }
        if (roleOf(*child) != SemanticRole::None) {
            out.push_back(child->semanticId());
        } else {
            collectChildIds(*child, out);
        }
    }
}

/// The deepest element under a local point, mirroring the pointer's own walk with one deliberate
/// difference: a DISABLED element is still a hit. A screen reader must be able to name a greyed
/// control - that is how a user finds out why nothing is happening - while the pointer must not
/// reach it. Clipping is honoured exactly as the pointer honours it, so this agrees with the
/// `offscreen` mark the tree carries.
[[nodiscard]] Element* semanticHitChildren(Element& element, Point local) noexcept {
    if (!element.visible()) {
        return nullptr;
    }
    const bool clips = element.clipsChildren();
    if (clips && !element.localBounds().contains(local)) {
        return nullptr;
    }
    if (!clips || element.childClip().contains(local)) {
        const std::span<const std::unique_ptr<Element>> children = element.children();
        for (std::size_t i = children.size(); i > 0; --i) {
            Element& child = *children[i - 1];
            if (Element* hit = semanticHitChildren(child, local - child.bounds().origin())) {
                return hit;
            }
        }
    }
    return element.hitTest(local) ? &element : nullptr;
}

} // namespace

SemanticSurface::SemanticSurface(Scene& scene) noexcept : scene_(&scene) {}

SemanticSurface::~SemanticSurface() = default;

SemanticId SemanticSurface::mint(Element& element) {
    std::uint32_t slot = 0;
    if (!free_.empty()) {
        slot = free_.back();
        free_.pop_back();
    } else {
        slot = static_cast<std::uint32_t>(slots_.size());
        slots_.push_back(Slot{});
        // A fresh slot starts at generation 1, because 0 is reserved for "no element" and a
        // default-constructed identity must never name anything.
        slots_[slot].generation = 1;
    }
    slots_[slot].element = &element;
    ++version_;
    return SemanticId{slot, slots_[slot].generation};
}

void SemanticSurface::retire(SemanticId id) noexcept {
    if (id.slot >= slots_.size() || slots_[id.slot].generation != id.generation || !id.valid()) {
        return;
    }
    Slot& slot = slots_[id.slot];
    slot.element = nullptr;
    slot.collapseOpener = {};
    // The generation never returns to a value it has held, so an identity a bridge kept resolves to
    // nothing for the rest of the session instead of to whatever later took the slot. Skipping 0 on
    // wrap keeps a wrapped identity from ever looking freshly minted.
    ++slot.generation;
    if (slot.generation == 0) {
        slot.generation = 1;
    }
    free_.push_back(id.slot);
    ++version_;
}

void SemanticSurface::post(SemanticChange change, SemanticId id, std::uint32_t item) {
    // The version moves whether or not anyone is listening, so a bridge or a test may poll it
    // instead of registering. With no listener that is the whole cost of a state change.
    ++version_;
    if (scene_ == nullptr || watchers_.empty()) {
        return;
    }
    SemanticEvent event{change, id, item};
    if (item != kNoSemanticItem) {
        if (const Element* element = resolve(id); element != nullptr) {
            event.itemEpoch = element->itemEpoch();
        }
    }
    auto& queue = inFlush_ ? deferred_ : queue_;
    const bool wasEmpty = queue.empty();
    enqueue(queue, event);
    if (!inFlush_ && wasEmpty && scene_ != nullptr) {
        scene_->requestSemanticFlush();
    }
}

void SemanticSurface::enqueue(std::vector<SemanticEvent>& queue, const SemanticEvent& event) {
    for (SemanticEvent& queued : queue) {
        // A knob dragged for a second is one ValueChanged, not sixty: the platform only wants the
        // value it ended on.
        if (queued.change == event.change && queued.id == event.id && queued.item == event.item &&
            queued.itemEpoch == event.itemEpoch) {
            queued = event;
            return;
        }
    }
    if (queue.size() >= kMaxQueued) {
        // Removed events name distinct identities and so cannot coalesce, which is how a page swap
        // fills the queue. Collapsing to "re-read everything" loses nothing: the tree, the focus
        // and liveness are all still there to be asked for.
        queue.clear();
        queue.push_back(SemanticEvent{SemanticChange::TreeChanged, SemanticId{}, kNoSemanticItem});
    } else {
        queue.push_back(event);
    }
}

void SemanticSurface::flush() {
    if (inFlush_ || queue_.empty() || watchers_.empty()) {
        return;
    }
    std::vector<Observer> watching;
    watching.reserve(watchers_.size());
    for (const Watcher& watcher : watchers_) {
        watching.push_back(watcher.id);
    }
    inFlush_ = true;
    struct FlushGuard {
        SemanticSurface& surface;
        ~FlushGuard() { surface.finishFlush(); }
    } finish{*this};
    for (const Observer token : watching) {
        if (scene_ == nullptr) {
            break;
        }
        const auto found = std::find_if(watchers_.begin(), watchers_.end(),
                                        [token](const Watcher& watcher) { return watcher.id == token; });
        if (found != watchers_.end()) {
            // The registration may remove itself or reallocate the observer array inside here.
            const auto callback = found->callback;
            callback();
        }
    }
}

void SemanticSurface::finishFlush() {
    inFlush_ = false;
    if (scene_ == nullptr) {
        deferred_.clear();
        return;
    }
    const bool posted = !deferred_.empty();
    for (const SemanticEvent& event : deferred_) {
        enqueue(queue_, event);
    }
    deferred_.clear();
    if (posted && !queue_.empty()) {
        // A host may already be finishing this frame; the deferred batch needs a later wakeup.
        scene_->requestSemanticFlush();
    }
}

std::size_t SemanticSurface::drain(std::vector<SemanticEvent>& out) {
    out.clear();
    out.swap(queue_);
    out.erase(std::remove_if(out.begin(), out.end(), [this](const SemanticEvent& event) {
                  return !itemCurrent(event);
              }), out.end());
    return out.size();
}

bool SemanticSurface::itemCurrent(const SemanticEvent& event) const noexcept {
    if (event.item == kNoSemanticItem) {
        return true;
    }
    const Element* element = resolve(event.id);
    return element != nullptr && element->itemEpoch() == event.itemEpoch && event.item < element->itemCount();
}

SemanticSurface::Observer SemanticSurface::addObserver(std::function<void()> callback) {
    if (scene_ == nullptr || !callback) {
        return 0;
    }
    const Observer id = nextObserver_++;
    watchers_.push_back(Watcher{id, std::move(callback)});
    return id;
}

void SemanticSurface::removeObserver(Observer observer) noexcept {
    for (std::size_t i = 0; i < watchers_.size(); ++i) {
        if (watchers_[i].id == observer) {
            watchers_.erase(watchers_.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
    }
}

std::uint32_t SemanticSurface::itemCount(SemanticId id) const noexcept {
    const Element* element = resolve(id);
    return element != nullptr ? element->itemCount() : 0u;
}

bool SemanticSurface::item(SemanticId id, std::uint32_t index, SemanticItem& out) const {
    const Element* element = resolve(id);
    if (element == nullptr) {
        return false;
    }
    // Cleared first: a bridge reads a list with one buffer, and a row that inherited the previous
    // row's verbs would offer Select on a heading.
    out = SemanticItem{};
    if (!element->describeItem(index, out)) {
        return false;
    }
    // The container answers in its own coordinates, because that is what it paints in; a bridge
    // wants the scene's, and only the scene knows where the container ended up.
    const Rect origin = element->sceneBounds();
    out.bounds = Rect{out.bounds.x + origin.x, out.bounds.y + origin.y, out.bounds.width, out.bounds.height};
    out.index = index;
    return true;
}

base::Status SemanticSurface::perform(SemanticId id, const SemanticRequest& request) {
    Element* element = resolve(id);
    if (element == nullptr) {
        return semanticError(SemanticError::NotFound,
                             scene_ == nullptr ? "the scene this identity belonged to has gone"
                                               : "this identity names no element in the scene");
    }
    if (!scene_->isOperable(*element)) {
        return semanticError(SemanticError::Refused, "the element is hidden or disabled");
    }
    // The gate, not the flags, is what makes a modal boundary real: a bridge that ignores `inert`
    // still cannot press the button behind a sheet.
    Element* scope = scene_->modalScope();
    if (scope != nullptr && element != scope && !scope->isAncestorOf(*element)) {
        const SemanticId scopeId = scope->semanticId();
        // Do not grant general access to the opener behind a root-sibling popup. Only its
        // current itemless Collapse is translated into Dismiss on the exact active modal.
        if (request.action == SemanticAction::Collapse && request.item == kNoSemanticItem &&
            resolve(scopeId) == scope && slots_[scopeId.slot].collapseOpener == id) {
            SemanticNode opener;
            SemanticNode modal;
            element->describe(opener);
            scope->describe(modal);
            if (opener.role == SemanticRole::ComboBox && opener.expanded &&
                opener.actions.has(SemanticAction::Collapse) && modal.actions.has(SemanticAction::Dismiss)) {
                SemanticRequest dismiss;
                dismiss.action = SemanticAction::Dismiss;
                // The normal popup close callback restores focus and may destroy this popup.
                return scope->perform(dismiss);
            }
        }
        return semanticError(SemanticError::Refused, "something modal is open in front of it");
    }
    if (request.item == kNoSemanticItem) {
        // The scene owns these two: every element can be focused if it is focusable and revealed
        // whatever it is, so no widget has to write them and none can get them wrong.
        if (request.action == SemanticAction::Focus) {
            if (!element->focusable()) {
                return semanticError(SemanticError::Unsupported, "this element does not take the keyboard");
            }
            scene_->setFocus(element);
            return element->focused() ? base::Status::success()
                                      : semanticError(SemanticError::Refused, "the focus was not taken");
        }
        if (request.action == SemanticAction::Reveal) {
            scene_->reveal(*element);
            return base::Status::success();
        }
    }
    // The element may destroy itself in here - a Dismiss closes a popup, whose owner may detach it
    // - so nothing below touches it again.
    return element->perform(request);
}

SemanticSurface::Hit SemanticSurface::hitTest(Point scene) const {
    Hit hit;
    if (scene_ == nullptr) {
        return hit;
    }
    // A point over inert content reports the thing in front of it, not the button behind: that is
    // what a sighted user sees, and a screen reader following the mouse must agree with them.
    Element* scope = scene_->modalScope();
    Element* start = scope != nullptr ? scope : &scene_->root();
    const Rect origin = start->sceneBounds();
    Element* found = semanticHitChildren(*start, Point{scene.x - origin.x, scene.y - origin.y});
    if (found == nullptr) {
        return hit;
    }
    if (const std::uint32_t index = found->itemAtPoint(scene - found->sceneBounds().origin());
        index != kNoSemanticItem) {
        hit.item = index;
    }
    // Climb to the nearest ancestor-or-self the tree would have emitted, which is exactly how the
    // collection re-parents a role-less element's children. Hit and tree therefore agree by
    // construction rather than by assertion.
    for (Element* e = found; e != nullptr; e = e->parent()) {
        if (roleOf(*e) != SemanticRole::None) {
            hit.id = e->semanticId();
            return hit;
        }
        if (e != found) {
            hit.item = kNoSemanticItem; // the item belonged to the element that was hit, not to this
        }
    }
    hit.item = kNoSemanticItem;
    return hit;
}

void SemanticSurface::close() noexcept {
    // Called before the tree comes apart, so nothing resolves while elements are being destroyed.
    // The generations are left alone: an identity must stay dead, not become mintable again.
    for (Slot& slot : slots_) {
        slot.element = nullptr;
    }
    free_.clear();
    queue_.clear();
    deferred_.clear();
    watchers_.clear();
    scene_ = nullptr;
    ++version_;
}

Element* SemanticSurface::resolve(SemanticId id) const noexcept {
    if (scene_ == nullptr || !id.valid() || id.slot >= slots_.size()) {
        return nullptr;
    }
    const Slot& slot = slots_[id.slot];
    return slot.generation == id.generation ? slot.element : nullptr;
}

std::size_t SemanticSurface::liveCount() const noexcept {
    std::size_t live = 0;
    for (const Slot& slot : slots_) {
        if (slot.element != nullptr) {
            ++live;
        }
    }
    return live;
}

SemanticId SemanticSurface::root() const noexcept {
    return scene_ != nullptr ? scene_->rootId() : SemanticId{};
}

SemanticId SemanticSurface::focus() const noexcept {
    if (scene_ == nullptr) {
        return {};
    }
    const Element* focused = scene_->focused();
    return focused != nullptr ? focused->semanticId() : SemanticId{};
}

bool SemanticSurface::alive(SemanticId id) const noexcept { return resolve(id) != nullptr; }

bool SemanticSurface::describe(SemanticId id, SemanticNode& out) const {
    const Element* element = resolve(id);
    if (element == nullptr) {
        return false;
    }
    out = SemanticNode{};
    detail::fillSemanticNode(*element, out);
    if (out.role == SemanticRole::None) {
        return false;
    }
    out.parentId = parent(id);
    return true;
}

void SemanticSurface::tree(SemanticTree& out) const {
    if (scene_ == nullptr) {
        out.clear();
        return;
    }
    scene_->semantics(out);
}

std::size_t SemanticSurface::children(SemanticId id, std::vector<SemanticId>& out) const {
    out.clear();
    const Element* element = resolve(id);
    if (element == nullptr) {
        return 0;
    }
    collectChildIds(*element, out);
    return out.size();
}

SemanticId SemanticSurface::parent(SemanticId id) const noexcept {
    const Element* element = resolve(id);
    if (element == nullptr) {
        return {};
    }
    for (const Element* up = element->parent(); up != nullptr; up = up->parent()) {
        // The root reports no role, so a top-level control's semantic parent is the root itself,
        // which is what a bridge anchors its fragment tree on.
        if (up->parent() == nullptr || roleOf(*up) != SemanticRole::None) {
            return up->semanticId();
        }
    }
    return {};
}

} // namespace keel::ui
