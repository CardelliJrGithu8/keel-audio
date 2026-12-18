#pragma once

#include <keel/base/result.hpp>
#include <keel/ui/core/semantics.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

// What a platform accessibility bridge holds instead of a Scene (docs/UI_DESIGN.md §9). It is
// created by a Scene, shared by std::shared_ptr, and it deliberately OUTLIVES its scene: a screen
// reader keeps references for minutes and a host destroys and rebuilds an editor's window between
// them, so a bridge that survives its scene must fail rather than crash. Every call on a closed
// surface answers false, nothing, or a Closed error. Threads: Control (the UI thread) only; a
// bridge whose platform calls in on another thread marshals, because the alternative is a mutex on
// Element::setEnabled.

namespace keel::ui {

class Element;
class Scene;

namespace detail {
/// Fills a node from an element the way the tree's own collection does: the element's own
/// description, the tooltip standing in for a missing name, then the state only the element can be
/// trusted for. Shared by Scene::semantics and SemanticSurface::describe so the two can never
/// disagree about what a node says. Leaves parent, depth and the tree-shaped marks alone.
void fillSemanticNode(const Element& element, SemanticNode& node);
} // namespace detail

class SemanticSurface final {
public:
    /// The token idiom of processor::History: zero is never a live token.
    using Observer = std::uint32_t;

    /// The node at a scene point, and which of its items if any.
    struct Hit {
        SemanticId id;
        std::uint32_t item = kNoSemanticItem;
    };

    ~SemanticSurface();
    SemanticSurface(const SemanticSurface&) = delete;
    SemanticSurface& operator=(const SemanticSurface&) = delete;

    // ---- liveness ------------------------------------------------------------------------------
    /// True once the scene has gone. Closing happens before the tree is taken apart, so no
    /// identity resolves while elements are being destroyed.
    [[nodiscard]] bool closed() const noexcept { return scene_ == nullptr; }
    /// Bumped by every change, whether or not anyone is listening: a bridge or a test may poll it
    /// instead of registering.
    [[nodiscard]] std::uint64_t version() const noexcept { return version_; }
    /// Live identities, for tests and diagnostics; a retired slot does not count.
    [[nodiscard]] std::size_t liveCount() const noexcept;

    // ---- reading -------------------------------------------------------------------------------
    /// The scene's root element. It has no role of its own, so describe() refuses it; it is the
    /// anchor children() walks from.
    [[nodiscard]] SemanticId root() const noexcept;
    /// Which element holds the keyboard focus, if any.
    [[nodiscard]] SemanticId focus() const noexcept;
    [[nodiscard]] bool alive(SemanticId id) const noexcept;
    /// One node, refreshed from the live element: what a bridge answers a property query with, and
    /// the escape hatch if a full rebuild ever proves too slow. `parent` and `depth` are left at
    /// kNoParent and 0 - a single node has no place in a tree - so navigate by parentId and
    /// children(). False when the identity names nothing live, or the element has no role.
    [[nodiscard]] bool describe(SemanticId id, SemanticNode& out) const;
    /// The whole tree, exactly as Scene::semantics() builds it.
    void tree(SemanticTree& out) const;
    /// The semantic children of one node in tree order, so a bridge need not hold a snapshot. The
    /// walk descends through role-less elements, the way the tree's own collection re-parents
    /// their children. Pass the root identity for the top level.
    std::size_t children(SemanticId id, std::vector<SemanticId>& out) const;
    /// The semantic parent: the nearest ancestor with a role, or the root. Invalid for the root.
    [[nodiscard]] SemanticId parent(SemanticId id) const noexcept;

    // ---- items ---------------------------------------------------------------------------------
    [[nodiscard]] std::uint32_t itemCount(SemanticId id) const noexcept;
    /// One item of a container, with its bounds mapped from the container's local coordinates into
    /// the scene's. False past the end, or when the identity names nothing live.
    [[nodiscard]] bool item(SemanticId id, std::uint32_t index, SemanticItem& out) const;
    /// Checks a queued item's container generation, collection epoch and index. Check again before
    /// delivery if an earlier callback may have changed the collection. Itemless events return true:
    /// this does not establish node liveness, and Removed must still name a retired identity.
    [[nodiscard]] bool itemCurrent(const SemanticEvent& event) const noexcept;

    // ---- acting --------------------------------------------------------------------------------
    /// Asks the element behind `id` to do something, having first checked that it is alive,
    /// effectively visible and enabled, and inside the innermost open modal scope. The one exception
    /// is itemless ComboBox Collapse from the active modal's explicitly bound opener, routed to the
    /// modal's Dismiss. Focus and Reveal on the element itself are answered here. The
    /// element may destroy itself inside the call - a Dismiss closes a popup - so nothing here
    /// touches it afterwards.
    base::Status perform(SemanticId id, const SemanticRequest& request);

    // ---- pointing ------------------------------------------------------------------------------
    /// The node the tree reports at a scene point: visible, unclipped, inside the innermost modal
    /// scope, with a role, and with the item index when the node owns items. Unlike the pointer's
    /// own hit test it reports DISABLED elements, because a screen reader must be able to name what
    /// is under the pointer even when it cannot be used.
    [[nodiscard]] Hit hitTest(Point scene) const;

    // ---- change --------------------------------------------------------------------------------
    /// Takes the events queued since the last drain, oldest first, and empties the queue. Events
    /// coalesce on (change, id, item, itemEpoch), so a knob dragged for a second leaves one
    /// ValueChanged. Stale item events are dropped, never rebound to their index's new occupant.
    /// Values remain current-at-delivery rather than historical payload snapshots. A
    /// queue that would exceed kMaxQueued collapses to one TreeChanged with an invalid identity,
    /// meaning "re-read everything": on that event a bridge re-reads the tree AND sweeps its own
    /// map, dropping every identity that no longer answers alive(). Nothing is unrecoverable after
    /// a collapse, which is what makes any cap correct. Draining is destructive, not a broadcast.
    /// During a flush, drains take only its current batch; callback publications wait until it ends.
    std::size_t drain(std::vector<SemanticEvent>& out);
    /// Includes the separately bounded next batch while observers are running (at most 2*kMaxQueued).
    [[nodiscard]] std::size_t queued() const noexcept { return queue_.size() + deferred_.size(); }
    /// Registers a listener. It is called with no argument, from Scene::frame or
    /// Scene::flushSemanticEvents and never from inside a mutation, and means only "there is
    /// something to drain". Removed observers are skipped before their turn; newly added observers
    /// wait for a later flush. Reentrant flushes do nothing. Registering on a closed surface returns 0.
    [[nodiscard]] Observer addObserver(std::function<void()> callback);
    void removeObserver(Observer observer) noexcept;
    [[nodiscard]] bool listening() const noexcept { return !watchers_.empty(); }

    static constexpr std::size_t kMaxQueued = 256;

private:
    friend class Scene;

    explicit SemanticSurface(Scene& scene) noexcept;
    [[nodiscard]] SemanticId mint(Element& element);
    void retire(SemanticId id) noexcept;
    void post(SemanticChange change, SemanticId id, std::uint32_t item);
    void enqueue(std::vector<SemanticEvent>& queue, const SemanticEvent& event);
    void flush();
    void finishFlush();
    /// Called by ~Scene BEFORE the tree comes apart: nulls every slot's element pointer without
    /// touching the generations, and nulls the scene.
    void close() noexcept;
    /// Private on purpose: the bridge's whole vocabulary is SemanticId, so there is no public
    /// route from an identity to a pointer it could outlive.
    [[nodiscard]] Element* resolve(SemanticId id) const noexcept;

    struct Slot {
        Element* element = nullptr;
        std::uint32_t generation = 0;
        SemanticId collapseOpener;
    };
    struct Watcher {
        Observer id = 0;
        std::function<void()> callback;
    };

    Scene* scene_ = nullptr;
    std::vector<Slot> slots_;
    std::vector<std::uint32_t> free_;
    std::vector<SemanticEvent> queue_;
    std::vector<SemanticEvent> deferred_; ///< next batch; merged with the same cap after a flush
    std::vector<Watcher> watchers_;
    Observer nextObserver_ = 1;
    std::uint64_t version_ = 0;
    bool inFlush_ = false;
};

} // namespace keel::ui
