// The identity an accessibility bridge addresses elements by (docs/UI_DESIGN.md §9). A screen
// reader keeps references for minutes and a plug-in host destroys and rebuilds an editor's window
// between them, so the whole point of these tests is that nothing a bridge kept can dangle: an
// identity outlives its element, outlives its scene, and answers "gone" rather than crashing.

#include <keel/testing/test.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/core/semantic_surface.hpp>

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

/// An element with a role, so it is a stop in the semantic tree.
class Named : public Element {
public:
    explicit Named(std::string name) : name_(std::move(name)) {}
    void describe(SemanticNode& node) const override {
        node.role = role;
        node.name = name_;
        node.expanded = expanded;
        if (allowCollapse)
            node.actions.add(SemanticAction::Collapse);
        if (allowDismiss)
            node.actions.add(SemanticAction::Dismiss);
    }
    base::Status perform(const SemanticRequest& request) override {
        ++performed;
        if (request.action == SemanticAction::Dismiss && allowDismiss) {
            setVisible(false);
            if (afterDismiss)
                afterDismiss();
            return base::Status::success();
        }
        return Element::perform(request);
    }
    [[nodiscard]] std::string_view typeName() const noexcept override { return "Named"; }
    SemanticRole role = SemanticRole::Button;
    bool expanded = false;
    bool allowCollapse = false;
    bool allowDismiss = false;
    int performed = 0;
    std::function<void()> afterDismiss;

private:
    std::string name_;
};

/// A layout box: no role, so the tree re-parents its children onto its own parent.
class Box : public Element {
public:
    [[nodiscard]] std::string_view typeName() const noexcept override { return "Box"; }
};

void expandedCombo(Named& element) {
    element.role = SemanticRole::ComboBox;
    element.expanded = true;
    element.allowCollapse = true;
}

void modal(Named& element) {
    element.role = SemanticRole::Group;
    element.allowDismiss = true;
    element.setFocusScope(FocusScope::Modal);
}

SemanticRequest requestFor(SemanticAction action, std::uint32_t item = kNoSemanticItem) {
    SemanticRequest request;
    request.action = action;
    request.item = item;
    return request;
}

bool refused(const base::Status& status) {
    return !status.ok() && status.error().code == static_cast<std::uint32_t>(SemanticError::Refused);
}

class ItemEmitter final : public Element {
public:
    void replace(std::vector<std::string> items) {
        items_ = std::move(items);
        semanticChanged(SemanticChange::ItemsChanged);
    }
    void emit(SemanticChange change, std::uint32_t item = kNoSemanticItem) { semanticChanged(change, item); }
    void setValue(float value) {
        value_ = value;
        emit(SemanticChange::ValueChanged);
    }
    void describe(SemanticNode& node) const override {
        node.role = SemanticRole::List;
        node.name = "Emitter";
        node.current = value_;
    }
    [[nodiscard]] std::uint32_t itemCount() const noexcept override {
        return static_cast<std::uint32_t>(items_.size());
    }
    bool describeItem(std::uint32_t index, SemanticItem& item) const override {
        if (index >= items_.size()) {
            return false;
        }
        item.name = items_[index];
        return true;
    }

private:
    std::vector<std::string> items_{"Original", "Other"};
    float value_ = 0.0f;
};

class WakeHost final : public SceneHost {
public:
    void requestFrame() override { ++requests; }
    void cursorChanged(Cursor) override {}
    unsigned requests = 0;
};

} // namespace

KEEL_TEST(semantic_identity_is_stable_across_rebuilds_and_layout) {
    Scene scene;
    scene.setSize({400.0f, 300.0f});
    Named& first = scene.root().emplace<Named>("First");
    Named& second = scene.root().emplace<Named>("Second");
    const SemanticSurface& surface = *scene.semanticSurface();

    const SemanticId firstId = first.semanticId();
    const SemanticId secondId = second.semanticId();
    KEEL_REQUIRE(firstId.valid());
    KEEL_REQUIRE(secondId.valid());
    KEEL_CHECK(!(firstId == secondId));
    KEEL_CHECK(surface.alive(firstId));

    // The tree carries the identities, and a full rebuild does not renumber them.
    SemanticTree tree;
    scene.semantics(tree);
    KEEL_REQUIRE_EQ(tree.nodes.size(), std::size_t{2});
    KEEL_CHECK(tree.nodes[0].id == firstId);
    KEEL_CHECK(tree.nodes[1].id == secondId);
    static_cast<void>(scene.frame(0.0)); // a layout moves bounds, never identities
    scene.semantics(tree);
    KEEL_REQUIRE_EQ(tree.nodes.size(), std::size_t{2});
    KEEL_CHECK(tree.nodes[0].id == firstId);
    KEEL_CHECK(tree.nodes[1].id == secondId);
    KEEL_CHECK(first.semanticId() == firstId);

    // A node fetched on its own says what the tree says, and knows its parent without the tree's
    // indices - which is how a bridge answers a property query for one element.
    SemanticNode alone;
    KEEL_REQUIRE(surface.describe(firstId, alone));
    KEEL_CHECK(alone.name == "First");
    KEEL_CHECK(alone.role == SemanticRole::Button);
    KEEL_CHECK(alone.id == firstId);
    KEEL_CHECK(alone.parentId == scene.rootId());
    KEEL_CHECK_EQ(alone.parent, SemanticNode::kNoParent); // no place in a tree it was not fetched from
}

KEEL_TEST(semantic_identity_dies_with_its_element_and_is_never_reissued) {
    Scene scene;
    Named& doomed = scene.root().emplace<Named>("Doomed");
    const SemanticSurface& surface = *scene.semanticSurface();
    const SemanticId id = doomed.semanticId();
    KEEL_REQUIRE(surface.alive(id));

    std::unique_ptr<Element> taken = scene.root().remove(doomed);
    KEEL_CHECK_FALSE(surface.alive(id));
    SemanticNode node;
    KEEL_CHECK_FALSE(surface.describe(id, node));
    taken.reset();
    // Still safe to ask about after the object is gone: the identity is a number, not a pointer.
    KEEL_CHECK_FALSE(surface.alive(id));

    // The slot is reused; the identity is not. A bridge holding the old one is told "gone" rather
    // than handed whatever moved in.
    Named& replacement = scene.root().emplace<Named>("Replacement");
    const SemanticId reused = replacement.semanticId();
    KEEL_CHECK_EQ(reused.slot, id.slot);
    KEEL_CHECK(!(reused == id));
    KEEL_CHECK(reused.generation > id.generation);
    KEEL_CHECK(surface.alive(reused));
    KEEL_CHECK_FALSE(surface.alive(id));
}

KEEL_TEST(semantic_identity_round_trips_through_one_word) {
    Scene scene;
    Named& element = scene.root().emplace<Named>("Round trip");
    const SemanticId id = element.semanticId();
    // A bridge stores this in a platform's own handle - a UI Automation runtime id, an
    // NSAccessibility key - and hands it back later.
    KEEL_CHECK(SemanticId::fromBits(id.bits()) == id);
    KEEL_CHECK_FALSE(SemanticId{}.valid());
    KEEL_CHECK_EQ(SemanticId{}.bits(), std::uint64_t{0});
}

KEEL_TEST(semantic_surface_outlives_its_scene_and_answers_nothing) {
    std::shared_ptr<SemanticSurface> surface;
    SemanticId id;
    {
        Scene scene;
        Named& element = scene.root().emplace<Named>("Fleeting");
        surface = scene.semanticSurface();
        id = element.semanticId();
        KEEL_REQUIRE(surface->alive(id));
        KEEL_CHECK_FALSE(surface->closed());
    }
    // The scene is gone and the bridge is still holding on, which is the ordinary case when a host
    // tears an editor down while a screen reader is reading it.
    KEEL_REQUIRE(surface != nullptr);
    KEEL_CHECK(surface->closed());
    KEEL_CHECK_FALSE(surface->alive(id));
    SemanticNode node;
    KEEL_CHECK_FALSE(surface->describe(id, node));
    KEEL_CHECK_FALSE(surface->root().valid());
    KEEL_CHECK_FALSE(surface->focus().valid());
    SemanticTree tree;
    tree.nodes.resize(3);
    surface->tree(tree);
    KEEL_CHECK(tree.nodes.empty());
    std::vector<SemanticId> kids;
    KEEL_CHECK_EQ(surface->children(id, kids), std::size_t{0});
}

KEEL_TEST(semantic_surface_navigates_by_identity_the_way_the_tree_is_shaped) {
    Scene scene;
    scene.setSize({400.0f, 300.0f});
    Box& box = scene.root().emplace<Box>(); // no role: the tree re-parents through it
    Named& inside = box.emplace<Named>("Inside");
    Named& top = scene.root().emplace<Named>("Top");
    const SemanticSurface& surface = *scene.semanticSurface();

    // Walking from the root gives what the tree gives, with the role-less box walked through.
    std::vector<SemanticId> kids;
    KEEL_REQUIRE_EQ(surface.children(scene.rootId(), kids), std::size_t{2});
    KEEL_CHECK(kids[0] == inside.semanticId());
    KEEL_CHECK(kids[1] == top.semanticId());
    KEEL_CHECK(surface.parent(inside.semanticId()) == scene.rootId());

    SemanticTree tree;
    scene.semantics(tree);
    KEEL_REQUIRE_EQ(tree.nodes.size(), std::size_t{2});
    KEEL_CHECK(tree.nodes[0].id == kids[0]);
    KEEL_CHECK(tree.nodes[1].id == kids[1]);
    KEEL_CHECK(tree.nodes[0].parentId == scene.rootId());

    // An invisible element takes its subtree out of both answers at once.
    box.setVisible(false);
    KEEL_REQUIRE_EQ(surface.children(scene.rootId(), kids), std::size_t{1});
    KEEL_CHECK(kids[0] == top.semanticId());
    scene.semantics(tree);
    KEEL_REQUIRE_EQ(tree.nodes.size(), std::size_t{1});
    KEEL_CHECK(tree.nodes[0].id == top.semanticId());
    // ...but the identity is still alive: it was hidden, not removed.
    KEEL_CHECK(surface.alive(inside.semanticId()));
}

KEEL_TEST(semantic_surface_reports_the_focus_and_forgets_it_with_the_element) {
    Scene scene;
    scene.setSize({400.0f, 300.0f});
    Named& one = scene.root().emplace<Named>("One");
    one.setFocusable(true);
    const SemanticSurface& surface = *scene.semanticSurface();
    KEEL_CHECK_FALSE(surface.focus().valid());

    scene.setFocus(&one);
    KEEL_CHECK(surface.focus() == one.semanticId());
    SemanticNode node;
    KEEL_REQUIRE(surface.describe(one.semanticId(), node));
    KEEL_CHECK(node.focused);
    KEEL_CHECK(node.focusable);

    static_cast<void>(scene.root().remove(one));
    KEEL_CHECK_FALSE(surface.focus().valid());
}

KEEL_TEST(semantic_modal_collapse_delegates_only_the_advertised_itemless_combo_action) {
    Scene scene;
    Box& parent = scene.root().emplace<Box>();
    Named& opener = parent.emplace<Named>("Opener");
    expandedCombo(opener);
    Named& other = scene.root().emplace<Named>("Unrelated combo");
    expandedCombo(other);
    Named& popup = scene.root().emplace<Named>("Modal");
    modal(popup);
    auto surface = scene.semanticSurface();
    const auto collapse = requestFor(SemanticAction::Collapse);
    KEEL_CHECK(refused(surface->perform(opener.semanticId(), collapse)));
    static_cast<void>(scene.setModalCollapseOpener(popup, &opener));
    for (const auto action :
         {SemanticAction::Invoke, SemanticAction::Expand, SemanticAction::Dismiss, SemanticAction::Focus}) {
        KEEL_CHECK(refused(surface->perform(opener.semanticId(), requestFor(action))));
    }
    KEEL_CHECK(refused(surface->perform(opener.semanticId(), requestFor(SemanticAction::Collapse, 0))));
    KEEL_CHECK(refused(surface->perform(other.semanticId(), collapse)));
    opener.role = SemanticRole::Button;
    KEEL_CHECK(refused(surface->perform(opener.semanticId(), collapse)));
    opener.role = SemanticRole::ComboBox;
    opener.expanded = false;
    KEEL_CHECK(refused(surface->perform(opener.semanticId(), collapse)));
    opener.expanded = true;
    opener.allowCollapse = false;
    KEEL_CHECK(refused(surface->perform(opener.semanticId(), collapse)));
    opener.allowCollapse = true;
    popup.allowDismiss = false;
    KEEL_CHECK(refused(surface->perform(opener.semanticId(), collapse)));
    popup.allowDismiss = true;
    parent.setVisible(false);
    KEEL_CHECK(refused(surface->perform(opener.semanticId(), collapse)));
    parent.setVisible(true);
    parent.setEnabled(false);
    KEEL_CHECK(refused(surface->perform(opener.semanticId(), collapse)));
    parent.setEnabled(true);
    static_cast<void>(scene.setModalCollapseOpener(popup, nullptr));
    KEEL_CHECK(refused(surface->perform(opener.semanticId(), collapse)));
    static_cast<void>(scene.setModalCollapseOpener(popup, &opener));
    KEEL_CHECK_EQ(popup.performed, 0);
    KEEL_REQUIRE(surface->perform(opener.semanticId(), collapse).ok());
    KEEL_CHECK_EQ(popup.performed, 1);
    KEEL_CHECK_EQ(opener.performed, 0);
    KEEL_CHECK_EQ(other.performed, 0);
    KEEL_CHECK_FALSE(popup.visible());
    KEEL_CHECK(scene.modalScope() == nullptr);
}

KEEL_TEST(semantic_modal_collapse_rejects_foreign_opener_and_unrelated_or_nested_active_scope) {
    Scene scene;
    Scene foreign;
    Named& opener = scene.root().emplace<Named>("Opener");
    Named& foreignOpener = foreign.root().emplace<Named>("Foreign opener");
    expandedCombo(opener);
    expandedCombo(foreignOpener);
    KEEL_REQUIRE(opener.semanticId() == foreignOpener.semanticId());
    Named& popup = scene.root().emplace<Named>("Owned modal");
    modal(popup);
    auto surface = scene.semanticSurface();
    const auto collapse = requestFor(SemanticAction::Collapse);
    static_cast<void>(scene.setModalCollapseOpener(popup, &foreignOpener));
    KEEL_CHECK(refused(surface->perform(opener.semanticId(), collapse)));
    static_cast<void>(scene.setModalCollapseOpener(popup, &opener));
    Named& unrelated = scene.root().emplace<Named>("Unrelated newer modal");
    modal(unrelated);
    KEEL_REQUIRE(scene.modalScope() == &unrelated);
    KEEL_CHECK(refused(surface->perform(opener.semanticId(), collapse)));
    KEEL_CHECK_EQ(popup.performed, 0);
    KEEL_CHECK_EQ(unrelated.performed, 0);
    KEEL_REQUIRE(surface->perform(unrelated.semanticId(), requestFor(SemanticAction::Dismiss)).ok());
    Named& nested = popup.emplace<Named>("Nested modal");
    modal(nested);
    static_cast<void>(scene.setModalCollapseOpener(nested, &opener));
    KEEL_REQUIRE(scene.modalScope() == &nested);
    KEEL_CHECK(refused(surface->perform(opener.semanticId(), collapse)));
    KEEL_CHECK_EQ(nested.performed, 0);
    KEEL_REQUIRE(surface->perform(nested.semanticId(), requestFor(SemanticAction::Dismiss)).ok());
    static_cast<void>(scene.setModalCollapseOpener(popup, &opener));
    KEEL_REQUIRE(surface->perform(opener.semanticId(), collapse).ok());
    KEEL_CHECK_EQ(popup.performed, 1);
    KEEL_CHECK_EQ(opener.performed, 0);
}

KEEL_TEST(semantic_modal_collapse_binding_does_not_survive_opener_reuse_or_plain_reopen) {
    Scene scene;
    Named& opener = scene.root().emplace<Named>("Original opener");
    expandedCombo(opener);
    const auto original = opener.semanticId();
    Named& popup = scene.root().emplace<Named>("Reused modal");
    modal(popup);
    auto surface = scene.semanticSurface();
    const auto collapse = requestFor(SemanticAction::Collapse);
    static_cast<void>(scene.setModalCollapseOpener(popup, &opener));
    auto detached = scene.root().remove(opener);
    KEEL_REQUIRE(detached != nullptr);
    Named& replacement = scene.root().emplace<Named>("Replacement opener");
    expandedCombo(replacement);
    KEEL_REQUIRE_EQ(replacement.semanticId().slot, original.slot);
    KEEL_REQUIRE(!(replacement.semanticId() == original));
    KEEL_CHECK_FALSE(surface->perform(original, collapse).ok());
    KEEL_CHECK(refused(surface->perform(replacement.semanticId(), collapse)));
    KEEL_CHECK_EQ(popup.performed, 0);
    static_cast<void>(scene.setModalCollapseOpener(popup, &replacement));
    KEEL_REQUIRE(surface->perform(replacement.semanticId(), collapse).ok());
    KEEL_CHECK_EQ(popup.performed, 1);
    popup.setVisible(true);
    KEEL_REQUIRE(scene.modalScope() == &popup);
    KEEL_CHECK(refused(surface->perform(replacement.semanticId(), collapse)));
    KEEL_CHECK_EQ(popup.performed, 1);
    static_cast<void>(scene.setModalCollapseOpener(popup, &replacement));
    KEEL_REQUIRE(surface->perform(replacement.semanticId(), collapse).ok());
    KEEL_CHECK_EQ(popup.performed, 2);
    KEEL_CHECK_EQ(replacement.performed, 0);
}

KEEL_TEST(semantic_modal_collapse_reentrant_replacement_keeps_the_new_binding) {
    Scene scene;
    Named& opener = scene.root().emplace<Named>("Shared opener");
    expandedCombo(opener);
    Named& first = scene.root().emplace<Named>("First modal");
    modal(first);
    const auto firstId = first.semanticId();
    Named& replacement = scene.root().emplace<Named>("Replacement modal");
    replacement.setVisible(false);
    modal(replacement);
    std::unique_ptr<Element> detached;
    first.afterDismiss = [&] {
        detached = scene.root().remove(first);
        replacement.setVisible(true);
        static_cast<void>(scene.setModalCollapseOpener(replacement, &opener));
    };
    static_cast<void>(scene.setModalCollapseOpener(first, &opener));
    auto surface = scene.semanticSurface();
    const auto collapse = requestFor(SemanticAction::Collapse);
    KEEL_REQUIRE(surface->perform(opener.semanticId(), collapse).ok());
    KEEL_REQUIRE(detached != nullptr);
    KEEL_CHECK_FALSE(surface->alive(firstId));
    KEEL_CHECK_EQ(first.performed, 1);
    KEEL_CHECK_EQ(replacement.performed, 0);
    KEEL_CHECK(replacement.visible());
    KEEL_CHECK(scene.modalScope() == &replacement);
    detached.reset();
    KEEL_REQUIRE(surface->perform(opener.semanticId(), collapse).ok());
    KEEL_CHECK_EQ(replacement.performed, 1);
    KEEL_CHECK_FALSE(replacement.visible());
    KEEL_CHECK_EQ(opener.performed, 0);
}

KEEL_TEST(semantic_item_events_keep_publication_epoch_and_never_announce_replacement_rows) {
    Scene scene;
    auto& rows = scene.root().emplace<ItemEmitter>();
    auto surface = scene.semanticSurface();
    const auto observer = surface->addObserver([] {});
    KEEL_REQUIRE(observer != 0);
    // Existing three-field aggregate initialization keeps the valid initial epoch of zero.
    const SemanticEvent initial{SemanticChange::SelectionChanged, rows.semanticId(), 0};
    KEEL_CHECK_EQ(initial.itemEpoch, 0u);
    KEEL_CHECK(surface->itemCurrent(initial));
    rows.emit(SemanticChange::FocusMoved, 0);
    rows.emit(SemanticChange::SelectionChanged, 0);
    rows.emit(SemanticChange::SelectionChanged, 99);
    rows.replace({"Replacement", "Other"});
    rows.emit(SemanticChange::SelectionChanged, 0);
    rows.emit(SemanticChange::SelectionChanged, 0);
    // Same index in different collections cannot coalesce; repeated current selection can.
    KEEL_CHECK_EQ(surface->queued(), std::size_t{5});
    KEEL_CHECK_FALSE(surface->itemCurrent(initial));
    std::vector<SemanticEvent> events;
    KEEL_REQUIRE_EQ(surface->drain(events), std::size_t{2});
    unsigned selections = 0;
    bool replaced = false;
    for (const auto& event : events) {
        KEEL_CHECK(surface->itemCurrent(event));
        replaced = replaced || event.change == SemanticChange::ItemsChanged;
        if (event.change == SemanticChange::SelectionChanged) {
            ++selections;
            KEEL_CHECK_EQ(event.item, 0u);
            KEEL_CHECK_EQ(event.itemEpoch, rows.itemEpoch());
            SemanticItem item;
            KEEL_REQUIRE(surface->item(event.id, event.item, item));
            KEEL_CHECK(item.name == "Replacement");
        }
        KEEL_CHECK(event.change != SemanticChange::FocusMoved);
    }
    KEEL_CHECK(replaced);
    KEEL_CHECK_EQ(selections, 1u);
    surface->removeObserver(observer);
}

KEEL_TEST(semantic_drained_item_events_expire_on_replacement_retirement_and_recycled_slots) {
    Scene scene;
    auto& rows = scene.root().emplace<ItemEmitter>();
    auto surface = scene.semanticSurface();
    const auto observer = surface->addObserver([] {});
    rows.emit(SemanticChange::SelectionChanged, 1);
    std::vector<SemanticEvent> events;
    KEEL_REQUIRE_EQ(surface->drain(events), std::size_t{1});
    const auto held = events.front();
    KEEL_REQUIRE(surface->itemCurrent(held));
    rows.replace({"New first", "New second"});
    KEEL_CHECK_FALSE(surface->itemCurrent(held));
    const auto oldId = rows.semanticId();
    auto removed = scene.root().remove(rows);
    KEEL_REQUIRE(removed != nullptr);
    auto& replacement = scene.root().emplace<ItemEmitter>();
    KEEL_REQUIRE_EQ(replacement.semanticId().slot, oldId.slot);
    KEEL_REQUIRE(!(replacement.semanticId() == oldId));
    KEEL_CHECK_FALSE(surface->itemCurrent(held));
    replacement.emit(SemanticChange::SelectionChanged, 1);
    static_cast<void>(surface->drain(events));
    bool sawRemoval = false, sawFresh = false;
    for (const auto& event : events) {
        if (event.change == SemanticChange::Removed && event.id == oldId) {
            sawRemoval = true;
            KEEL_CHECK(surface->itemCurrent(event)); // itemless validity is not liveness approval
            KEEL_CHECK_FALSE(surface->alive(event.id));
        }
        if (event.change == SemanticChange::SelectionChanged) {
            sawFresh = true;
            KEEL_CHECK(event.id == replacement.semanticId());
            KEEL_CHECK(surface->itemCurrent(event));
        }
    }
    KEEL_CHECK(sawRemoval && sawFresh);
    surface->removeObserver(observer);
}

KEEL_TEST(semantic_event_coalescing_keeps_current_values_and_counts_only_real_publications) {
    Scene scene;
    auto& emitter = scene.root().emplace<ItemEmitter>();
    auto surface = scene.semanticSurface();
    const auto observer = surface->addObserver([] {});
    const auto before = surface->version();
    for (unsigned value = 1; value <= 20; ++value) {
        emitter.setValue(static_cast<float>(value));
        emitter.emit(SemanticChange::StateChanged);
    }
    KEEL_CHECK_EQ(surface->version() - before, std::uint64_t{40});
    KEEL_CHECK_EQ(surface->queued(), std::size_t{2});
    std::vector<SemanticEvent> events;
    KEEL_REQUIRE_EQ(surface->drain(events), std::size_t{2});
    KEEL_CHECK(events[0].change == SemanticChange::ValueChanged);
    KEEL_CHECK(events[1].change == SemanticChange::StateChanged);
    SemanticNode current;
    KEEL_REQUIRE(surface->describe(events[0].id, current));
    KEEL_CHECK_EQ(current.current, 20.0f);
    KEEL_CHECK_EQ(surface->version() - before, std::uint64_t{40});
    surface->removeObserver(observer);
    emitter.setValue(21.0f);
    KEEL_CHECK_EQ(surface->version() - before, std::uint64_t{41});
    KEEL_CHECK_EQ(surface->queued(), std::size_t{0});
}

KEEL_TEST(semantic_event_overflow_preserves_the_itemless_tree_resynchronization_marker) {
    Scene scene;
    auto& rows = scene.root().emplace<ItemEmitter>();
    constexpr auto count = static_cast<std::uint32_t>(SemanticSurface::kMaxQueued + 1);
    rows.replace(std::vector<std::string>(count, "Row"));
    auto surface = scene.semanticSurface();
    const auto observer = surface->addObserver([] {});
    const auto before = surface->version();
    for (std::uint32_t index = 0; index < count; ++index) {
        rows.emit(SemanticChange::SelectionChanged, index);
        KEEL_CHECK(surface->queued() <= SemanticSurface::kMaxQueued);
    }
    std::vector<SemanticEvent> events;
    KEEL_REQUIRE_EQ(surface->drain(events), std::size_t{1});
    KEEL_CHECK(events[0].change == SemanticChange::TreeChanged);
    KEEL_CHECK_FALSE(events[0].id.valid());
    KEEL_CHECK_EQ(events[0].item, kNoSemanticItem);
    KEEL_CHECK(surface->itemCurrent(events[0]));
    KEEL_CHECK_EQ(surface->version() - before, static_cast<std::uint64_t>(count));
    surface->removeObserver(observer);
}

KEEL_TEST(semantic_flush_defers_observer_publications_until_the_next_batch_and_wakes_again) {
    WakeHost host;
    Scene scene(nullptr, &host);
    auto& emitter = scene.root().emplace<ItemEmitter>();
    auto surface = scene.semanticSurface();
    unsigned firstCalls = 0, secondCalls = 0;
    std::vector<SemanticEvent> firstEvents, secondEvents;
    const auto first = surface->addObserver([&] {
        ++firstCalls;
        static_cast<void>(surface->drain(firstEvents));
        if (firstCalls == 1) {
            emitter.setValue(2.0f);
            emitter.setValue(3.0f);
            KEEL_CHECK_EQ(surface->queued(), std::size_t{1});
            scene.flushSemanticEvents();
        }
    });
    const auto second = surface->addObserver([&] {
        ++secondCalls;
        static_cast<void>(surface->drain(secondEvents));
    });
    emitter.setValue(1.0f);
    host.requests = 0;
    const auto beforeFlush = surface->version();
    scene.flushSemanticEvents();
    KEEL_CHECK_EQ(firstCalls, 1u);
    KEEL_CHECK_EQ(secondCalls, 1u);
    KEEL_CHECK_EQ(firstEvents.size(), std::size_t{1});
    KEEL_CHECK(secondEvents.empty());
    KEEL_CHECK_EQ(surface->queued(), std::size_t{1});
    KEEL_CHECK_EQ(host.requests, 1u);
    KEEL_CHECK_EQ(surface->version() - beforeFlush, std::uint64_t{2});
    scene.flushSemanticEvents();
    KEEL_CHECK_EQ(firstCalls, 2u);
    KEEL_CHECK_EQ(secondCalls, 2u);
    KEEL_CHECK_EQ(firstEvents.size(), std::size_t{1});
    KEEL_CHECK(secondEvents.empty());
    KEEL_CHECK_EQ(surface->queued(), std::size_t{0});
    SemanticNode node;
    KEEL_REQUIRE(surface->describe(firstEvents.front().id, node));
    KEEL_CHECK_EQ(node.current, 3.0f);
    KEEL_CHECK_EQ(surface->version() - beforeFlush, std::uint64_t{2});
    surface->removeObserver(first);
    surface->removeObserver(second);
}

KEEL_TEST(semantic_flush_skips_removed_observers_and_defers_new_observers_without_reentering) {
    Scene scene;
    auto& emitter = scene.root().emplace<ItemEmitter>();
    auto surface = scene.semanticSurface();
    SemanticSurface::Observer first = 0, second = 0, added = 0;
    unsigned firstCalls = 0, secondCalls = 0, addedCalls = 0;
    std::vector<SemanticEvent> events;
    first = surface->addObserver([&] {
        ++firstCalls;
        surface->removeObserver(first);
        surface->removeObserver(second);
        added = surface->addObserver([&] {
            ++addedCalls;
            static_cast<void>(surface->drain(events));
        });
        static_cast<void>(surface->drain(events));
        scene.flushSemanticEvents();
    });
    second = surface->addObserver([&] { ++secondCalls; });
    emitter.setValue(1.0f);
    scene.flushSemanticEvents();
    KEEL_CHECK_EQ(firstCalls, 1u);
    KEEL_CHECK_EQ(secondCalls, 0u);
    KEEL_CHECK_EQ(addedCalls, 0u);
    KEEL_CHECK(added != 0);
    emitter.setValue(2.0f);
    scene.flushSemanticEvents();
    KEEL_CHECK_EQ(firstCalls, 1u);
    KEEL_CHECK_EQ(secondCalls, 0u);
    KEEL_CHECK_EQ(addedCalls, 1u);
    KEEL_CHECK_EQ(surface->queued(), std::size_t{0});
    surface->removeObserver(added);
}

KEEL_TEST(semantic_flush_stops_after_an_observer_closes_the_scene_and_discards_deferred_items) {
    auto scene = std::make_unique<Scene>();
    auto& rows = scene->root().emplace<ItemEmitter>();
    auto surface = scene->semanticSurface();
    unsigned secondCalls = 0;
    static_cast<void>(surface->addObserver([&] {
        rows.emit(SemanticChange::SelectionChanged, 0);
        scene.reset();
    }));
    static_cast<void>(surface->addObserver([&] { ++secondCalls; }));
    const SemanticEvent item{SemanticChange::SelectionChanged, rows.semanticId(), 0};
    rows.setValue(1.0f);
    scene->flushSemanticEvents();
    KEEL_CHECK(scene == nullptr);
    KEEL_CHECK(surface->closed());
    KEEL_CHECK_EQ(secondCalls, 0u);
    KEEL_CHECK_EQ(surface->queued(), std::size_t{0});
    KEEL_CHECK_FALSE(surface->itemCurrent(item));
    std::vector<SemanticEvent> events;
    KEEL_CHECK_EQ(surface->drain(events), std::size_t{0});
    KEEL_CHECK_EQ(surface->addObserver([] {}), SemanticSurface::Observer{0});
}

KEEL_TEST(semantic_direct_flush_keeps_itself_alive_when_its_only_scene_owner_is_deleted) {
    auto scene = std::make_unique<Scene>();
    auto& emitter = scene->root().emplace<ItemEmitter>();
    bool called = false;
    unsigned laterCalls = 0;
    auto* surface = scene->semanticSurface().get();
    static_cast<void>(surface->addObserver([&] {
        called = true;
        scene.reset();
    }));
    static_cast<void>(surface->addObserver([&] { ++laterCalls; }));
    emitter.setValue(1.0f);
    scene->flushSemanticEvents();
    KEEL_CHECK(called);
    KEEL_CHECK(scene == nullptr);
    KEEL_CHECK_EQ(laterCalls, 0u);
}

KEEL_TEST(semantic_frame_flush_survives_scene_deletion_and_returns_without_reading_dead_scene_state) {
    auto scene = std::make_unique<Scene>();
    auto& emitter = scene->root().emplace<ItemEmitter>();
    bool called = false;
    unsigned laterCalls = 0;
    auto* surface = scene->semanticSurface().get();
    static_cast<void>(surface->addObserver([&] {
        called = true;
        scene.reset();
    }));
    static_cast<void>(surface->addObserver([&] { ++laterCalls; }));
    emitter.setValue(1.0f);
    const bool paint = scene->frame(1.0);
    KEEL_CHECK(called);
    KEEL_CHECK(scene == nullptr);
    KEEL_CHECK_FALSE(paint);
    KEEL_CHECK_EQ(laterCalls, 0u);
}

KEEL_TEST(semantic_flush_merging_two_bounded_batches_resynchronizes_without_double_counting_versions) {
    Scene scene;
    auto& rows = scene.root().emplace<ItemEmitter>();
    rows.replace(std::vector<std::string>(300, "Row"));
    auto surface = scene.semanticSurface();
    const auto observer = surface->addObserver([&] {
        for (std::uint32_t index = 200; index < 300; ++index) {
            rows.emit(SemanticChange::SelectionChanged, index);
        }
        KEEL_CHECK_EQ(surface->queued(), std::size_t{300});
    });
    for (std::uint32_t index = 0; index < 200; ++index) {
        rows.emit(SemanticChange::SelectionChanged, index);
    }
    const auto beforeFlush = surface->version();
    scene.flushSemanticEvents();
    KEEL_CHECK(surface->queued() <= SemanticSurface::kMaxQueued);
    KEEL_CHECK_EQ(surface->version() - beforeFlush, std::uint64_t{100});
    std::vector<SemanticEvent> events;
    static_cast<void>(surface->drain(events));
    bool invalidated = false;
    for (const auto& event : events) {
        invalidated = invalidated || (event.change == SemanticChange::TreeChanged && !event.id.valid());
        KEEL_CHECK(surface->itemCurrent(event));
    }
    KEEL_CHECK(invalidated);
    surface->removeObserver(observer);
}
