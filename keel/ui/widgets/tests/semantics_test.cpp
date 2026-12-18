// What an assistive technology can read and do (docs/UI_DESIGN.md §9). The load-bearing claim is
// the first test: a value edit arriving through the semantic channel must produce the same gesture
// bracket a pointer drag produces, because that bracket is what a plug-in host records as one
// automation move. Everything else here is about not lying to a screen reader: a verb a node did
// not advertise is refused, and a control behind something modal is refused too.

#include <keel/ui/core/scene.hpp>
#include <keel/ui/core/semantic_surface.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/list_view.hpp>
#include <keel/ui/widgets/menu.hpp>
#include <keel/ui/widgets/popup.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

/// Everything the host would see, in the order it happened.
struct Log {
    std::vector<std::string> entries;
    void add(std::string what) { entries.push_back(std::move(what)); }
    [[nodiscard]] std::string joined() const {
        std::string out;
        for (const std::string& e : entries) {
            if (!out.empty()) {
                out += ' ';
            }
            out += e;
        }
        return out;
    }
};

/// A knob wired the way a bound control is: the gesture callbacks are what ParameterBinder turns
/// into the host's begin and end, and onChange is the value between them.
void watch(Knob& knob, Log& log) {
    knob.setOnGestureBegin([&log] { log.add("begin"); });
    knob.setOnGestureEnd([&log] { log.add("end"); });
    knob.setOnChange([&log](float v) { log.add("value=" + std::to_string(static_cast<int>(v * 100.0f + 0.5f))); });
}

PointerEvent pointer(PointerKind kind, Point scene) {
    PointerEvent e;
    e.kind = kind;
    e.scenePosition = scene;
    e.button = PointerButton::Primary;
    return e;
}

} // namespace

KEEL_TEST(ui_semantic_value_edit_brackets_exactly_as_a_pointer_drag_does) {
    Scene scene;
    scene.setSize({200.0f, 200.0f});
    Knob& knob = scene.root().emplace<Knob>("Cutoff");
    knob.setValue(0.5f);
    scene.layoutIfNeeded();

    // What a person with a mouse produces.
    Log dragged;
    watch(knob, dragged);
    const Point centre = knob.sceneBounds().center();
    scene.pointer(pointer(PointerKind::Down, centre));
    scene.pointer(pointer(PointerKind::Move, {centre.x, centre.y - 20.0f}));
    scene.pointer(pointer(PointerKind::Up, {centre.x, centre.y - 20.0f}));
    const float afterDrag = knob.value();
    KEEL_REQUIRE(afterDrag != 0.5f);
    KEEL_REQUIRE_EQ(dragged.entries.size(), std::size_t{3});
    KEEL_CHECK(dragged.entries.front() == "begin");
    KEEL_CHECK(dragged.entries.back() == "end");

    // What a screen reader produces for the same move. The host must not be able to tell them
    // apart: begin, one value, end.
    knob.setValue(0.5f);
    Log spoken;
    watch(knob, spoken);
    SemanticRequest request;
    request.action = SemanticAction::SetValue;
    request.value = afterDrag;
    KEEL_REQUIRE(scene.semanticSurface()->perform(knob.semanticId(), request).ok());
    KEEL_CHECK_NEAR(knob.value(), afterDrag, 1e-6f);
    KEEL_REQUIRE_EQ(spoken.entries.size(), std::size_t{3});
    KEEL_CHECK(spoken.joined() == dragged.joined());

    // A value that is already there writes nothing at all: an empty touch and release in the host's
    // automation lane would be a spurious edit in an undo history and in a recorded automation pass.
    Log unchanged;
    watch(knob, unchanged);
    request.value = knob.value();
    KEEL_REQUIRE(scene.semanticSurface()->perform(knob.semanticId(), request).ok());
    KEEL_CHECK(unchanged.entries.empty());
}

KEEL_TEST(ui_semantic_steps_move_a_stepped_control_by_one_position) {
    Scene scene;
    scene.setSize({200.0f, 200.0f});
    Knob& knob = scene.root().emplace<Knob>("Shape");
    knob.setSteps(5); // 0, 0.25, 0.5, 0.75, 1
    knob.setValue(0.5f);
    scene.layoutIfNeeded();

    SemanticNode node;
    KEEL_REQUIRE(scene.semanticSurface()->describe(knob.semanticId(), node));
    KEEL_CHECK_NEAR(node.step, 0.25f, 1e-6f); // a bridge is told the step, never left to guess it
    KEEL_CHECK(node.actions.has(SemanticAction::Increment));
    KEEL_CHECK(node.actions.has(SemanticAction::Decrement));
    KEEL_CHECK(node.hasRange);

    SemanticRequest up;
    up.action = SemanticAction::Increment;
    KEEL_REQUIRE(scene.semanticSurface()->perform(knob.semanticId(), up).ok());
    KEEL_CHECK_NEAR(knob.value(), 0.75f, 1e-6f);
    SemanticRequest down;
    down.action = SemanticAction::Decrement;
    KEEL_REQUIRE(scene.semanticSurface()->perform(knob.semanticId(), down).ok());
    KEEL_REQUIRE(scene.semanticSurface()->perform(knob.semanticId(), down).ok());
    KEEL_CHECK_NEAR(knob.value(), 0.25f, 1e-6f);

    // A step never walks past the end.
    for (int i = 0; i < 10; ++i) {
        KEEL_REQUIRE(scene.semanticSurface()->perform(knob.semanticId(), down).ok());
    }
    KEEL_CHECK_NEAR(knob.value(), 0.0f, 1e-6f);
}

KEEL_TEST(ui_semantic_buttons_and_toggles_do_what_a_press_does) {
    Scene scene;
    scene.setSize({200.0f, 200.0f});
    int clicks = 0;
    Button& button = scene.root().emplace<Button>("Run");
    button.setOnClick([&clicks] { ++clicks; });
    Toggle& toggle = scene.root().emplace<Toggle>("Loop", false);
    int toggled = 0;
    toggle.setOnChange([&toggled](bool) { ++toggled; });
    scene.layoutIfNeeded();
    const std::shared_ptr<SemanticSurface>& reader = scene.semanticSurface();

    SemanticNode node;
    KEEL_REQUIRE(reader->describe(button.semanticId(), node));
    KEEL_CHECK(node.role == SemanticRole::Button);
    KEEL_CHECK(node.name == "Run");
    KEEL_CHECK(node.actions.has(SemanticAction::Invoke));

    SemanticRequest invoke;
    invoke.action = SemanticAction::Invoke;
    KEEL_REQUIRE(reader->perform(button.semanticId(), invoke).ok());
    KEEL_CHECK_EQ(clicks, 1);

    SemanticRequest flip;
    flip.action = SemanticAction::Toggle;
    KEEL_REQUIRE(reader->perform(toggle.semanticId(), flip).ok());
    KEEL_CHECK(toggle.checked());
    KEEL_CHECK_EQ(toggled, 1);
    KEEL_REQUIRE(reader->describe(toggle.semanticId(), node));
    KEEL_CHECK(node.checked);

    // A verb the node never advertised is refused rather than silently ignored, so a bridge that
    // asked for the wrong thing finds out.
    SemanticRequest wrong;
    wrong.action = SemanticAction::SetText;
    wrong.text = "nonsense";
    const base::Status refused = reader->perform(button.semanticId(), wrong);
    KEEL_CHECK_FALSE(refused.ok());
    KEEL_CHECK_EQ(refused.error().code, static_cast<std::uint32_t>(SemanticError::Unsupported));

    // A disabled control is described - a screen reader must be able to say why nothing happens -
    // but does not act.
    button.setEnabled(false);
    KEEL_REQUIRE(reader->describe(button.semanticId(), node));
    KEEL_CHECK_FALSE(node.enabled);
    KEEL_CHECK_FALSE(node.actions.has(SemanticAction::Invoke));
    const base::Status blocked = reader->perform(button.semanticId(), invoke);
    KEEL_CHECK_FALSE(blocked.ok());
    KEEL_CHECK_EQ(blocked.error().code, static_cast<std::uint32_t>(SemanticError::Refused));
    KEEL_CHECK_EQ(clicks, 1);
}

KEEL_TEST(ui_semantic_focus_and_reveal_are_answered_by_the_scene) {
    Scene scene;
    scene.setSize({200.0f, 200.0f});
    Button& button = scene.root().emplace<Button>("Focus me");
    Label& label = scene.root().emplace<Label>("Just text");
    scene.layoutIfNeeded();
    const std::shared_ptr<SemanticSurface>& reader = scene.semanticSurface();

    SemanticNode node;
    KEEL_REQUIRE(reader->describe(button.semanticId(), node));
    // No widget declares these two: every element can be revealed, and anything focusable can take
    // the focus, so the scene adds them and no widget can get them wrong.
    KEEL_CHECK(node.actions.has(SemanticAction::Focus));
    KEEL_CHECK(node.actions.has(SemanticAction::Reveal));

    SemanticRequest focus;
    focus.action = SemanticAction::Focus;
    KEEL_REQUIRE(reader->perform(button.semanticId(), focus).ok());
    KEEL_CHECK(button.focused());
    KEEL_CHECK(reader->focus() == button.semanticId());

    // A label takes no focus, and says so rather than pretending.
    KEEL_REQUIRE(reader->describe(label.semanticId(), node));
    KEEL_CHECK_FALSE(node.actions.has(SemanticAction::Focus));
    const base::Status refused = reader->perform(label.semanticId(), focus);
    KEEL_CHECK_FALSE(refused.ok());
    KEEL_CHECK_EQ(refused.error().code, static_cast<std::uint32_t>(SemanticError::Unsupported));

    SemanticRequest reveal;
    reveal.action = SemanticAction::Reveal;
    KEEL_CHECK(reader->perform(label.semanticId(), reveal).ok());
}

KEEL_TEST(ui_semantic_a_modal_scope_contains_the_keyboard_and_the_verbs) {
    Scene scene;
    scene.setSize({400.0f, 300.0f});
    Button& behind = scene.root().emplace<Button>("Behind");
    int pressedBehind = 0;
    behind.setOnClick([&pressedBehind] { ++pressedBehind; });
    Popup& popup = scene.root().emplace<Popup>();
    Button& inside = popup.content().emplace<Button>("Inside");
    scene.layoutIfNeeded();
    const std::shared_ptr<SemanticSurface>& reader = scene.semanticSurface();

    // Closed, the popup confines nothing and Tab reaches everything.
    scene.setFocus(&behind);
    KEEL_REQUIRE(behind.focused());
    KEEL_CHECK(scene.modalScope() == nullptr);

    popup.open();
    scene.layoutIfNeeded();
    KEEL_REQUIRE(scene.modalScope() == &popup);

    // The bug this fixes: Tab used to walk out of the popup into the content behind the scrim,
    // which the pointer has never been able to reach.
    scene.setFocus(&inside);
    KEEL_REQUIRE(inside.focused());
    // Tab must go on working and stay inside: the tab ring is the scope's own. Collecting from the
    // scene root instead would offer the button behind, have setFocus refuse it, and leave the
    // keyboard stuck on whatever it was on - which is the same bug wearing a different hat.
    bool moved = false;
    for (int i = 0; i < 6; ++i) {
        static_cast<void>(scene.focusNext(false));
        KEEL_CHECK_FALSE(scene.focused() == &behind);
        KEEL_CHECK(scene.focused() == &popup || scene.focused() == &inside);
        moved = moved || scene.focused() != &inside;
    }
    KEEL_CHECK(moved);

    // The programmatic route is shut too, so a bridge cannot do what Tab cannot.
    scene.setFocus(&behind);
    KEEL_CHECK_FALSE(behind.focused());

    // And a verb aimed behind the popup is refused, whether or not the caller read the marks: the
    // gate is in the scene, not in the flags a bridge may ignore.
    SemanticRequest invoke;
    invoke.action = SemanticAction::Invoke;
    const base::Status blocked = reader->perform(behind.semanticId(), invoke);
    KEEL_CHECK_FALSE(blocked.ok());
    KEEL_CHECK_EQ(blocked.error().code, static_cast<std::uint32_t>(SemanticError::Refused));
    KEEL_CHECK_EQ(pressedBehind, 0);
    KEEL_CHECK(reader->perform(inside.semanticId(), invoke).ok());

    // The tree says the same thing: the scope is modal, what is behind it is inert, and the path
    // down to it is neither - a reader walks root to dialog and must not be told that is unusable.
    SemanticTree tree;
    scene.semantics(tree);
    bool sawModal = false;
    bool sawInert = false;
    for (const SemanticNode& node : tree.nodes) {
        if (node.id == popup.semanticId()) {
            sawModal = node.modal;
            KEEL_CHECK_FALSE(node.inert);
        }
        if (node.id == behind.semanticId()) {
            sawInert = node.inert;
        }
        if (node.id == inside.semanticId()) {
            KEEL_CHECK_FALSE(node.inert);
        }
    }
    KEEL_CHECK(sawModal);
    KEEL_CHECK(sawInert);

    // Closing gives everything back, and hiding a scope without closing it must do the same: a
    // scope that is not visible confines nothing, so nothing can be trapped inside a hidden subtree.
    popup.close();
    scene.layoutIfNeeded();
    KEEL_CHECK(scene.modalScope() == nullptr);
    scene.setFocus(&behind);
    KEEL_CHECK(behind.focused());
    KEEL_CHECK(reader->perform(behind.semanticId(), invoke).ok());
    KEEL_CHECK_EQ(pressedBehind, 1);
}

KEEL_TEST(ui_semantic_a_long_list_is_one_node_with_items_a_reader_can_walk) {
    Scene scene;
    scene.setSize({300.0f, 400.0f});
    ListView& list = scene.root().emplace<ListView>();
    list.setId("Presets");
    std::vector<ListRow> rows;
    rows.push_back(ListRow{"Basses", "", true}); // a heading, not a choice
    for (int i = 0; i < 1000; ++i) {
        rows.push_back(ListRow{"Preset " + std::to_string(i), "Keel", false});
    }
    list.setRows(rows);
    scene.layoutIfNeeded();
    const std::shared_ptr<SemanticSurface>& reader = scene.semanticSurface();

    // A thousand presets do not become a thousand elements: the list is still one node, and the
    // tree a bridge walks is the size it always was.
    SemanticTree tree;
    scene.semantics(tree);
    KEEL_REQUIRE_EQ(tree.nodes.size(), std::size_t{1});
    KEEL_CHECK(tree.nodes[0].role == SemanticRole::List);
    KEEL_CHECK_EQ(tree.nodes[0].itemCount, std::uint32_t{1001});
    KEEL_CHECK_EQ(reader->itemCount(list.semanticId()), std::uint32_t{1001});

    // A reader fetches only the rows it visits, and gets them in scene coordinates so it can put a
    // highlight rectangle on the screen.
    SemanticItem item;
    KEEL_REQUIRE(reader->item(list.semanticId(), 413, item));
    KEEL_CHECK(item.name == "Preset 412");
    KEEL_CHECK(item.value == "Keel");
    KEEL_CHECK(item.role == SemanticRole::ListItem);
    KEEL_CHECK(item.actions.has(SemanticAction::Select));
    KEEL_CHECK_EQ(item.index, std::uint32_t{413});
    KEEL_CHECK(item.bounds.x >= list.sceneBounds().x);
    KEEL_CHECK_FALSE(reader->item(list.semanticId(), 1001, item));

    // A heading is a label with nothing to choose, so Enter on it cannot silently clear what the
    // person had selected.
    KEEL_REQUIRE(reader->item(list.semanticId(), 0, item));
    KEEL_CHECK(item.role == SemanticRole::Label);
    KEEL_CHECK_FALSE(item.actions.has(SemanticAction::Select));

    // Selecting an item goes through the same call a click makes.
    SemanticRequest select;
    select.action = SemanticAction::Select;
    select.item = 413;
    KEEL_REQUIRE(reader->perform(list.semanticId(), select).ok());
    KEEL_REQUIRE(list.selected().has_value());
    KEEL_CHECK_EQ(*list.selected(), std::size_t{413});
    select.item = 0;
    KEEL_CHECK_FALSE(reader->perform(list.semanticId(), select).ok()); // the heading

    // The epoch moves when the rows are replaced, which is how a reader parked on row 413 learns
    // that row 413 is now a different preset. A browser refills on every keystroke of its search.
    SemanticNode node;
    KEEL_REQUIRE(reader->describe(list.semanticId(), node));
    const std::uint32_t before = node.itemEpoch;
    list.setRows({ListRow{"Only one", "", false}});
    KEEL_REQUIRE(reader->describe(list.semanticId(), node));
    KEEL_CHECK(node.itemEpoch != before);
    KEEL_CHECK_EQ(node.itemCount, std::uint32_t{1});
}

KEEL_TEST(ui_semantic_hit_test_agrees_with_the_tree_and_reports_disabled_controls) {
    Scene scene;
    scene.setSize({300.0f, 200.0f});
    Button& button = scene.root().emplace<Button>("Press");
    ListView& list = scene.root().emplace<ListView>();
    list.setId("Rows");
    list.setRows({ListRow{"One", "", false}, ListRow{"Two", "", false}});
    scene.layoutIfNeeded();
    const std::shared_ptr<SemanticSurface>& reader = scene.semanticSurface();

    const Point onButton = button.sceneBounds().center();
    KEEL_CHECK(reader->hitTest(onButton).id == button.semanticId());
    KEEL_CHECK_EQ(reader->hitTest(onButton).item, kNoSemanticItem);

    // A point over a row reports the list and which row, which is what a reader following the
    // pointer needs to say the row's name.
    const Rect second = list.rowRect(1);
    const Point onRow{list.sceneBounds().x + second.x + 4.0f, list.sceneBounds().y + second.y + 2.0f};
    const SemanticSurface::Hit rowHit = reader->hitTest(onRow);
    KEEL_CHECK(rowHit.id == list.semanticId());
    KEEL_CHECK_EQ(rowHit.item, std::uint32_t{1});

    // The one place this must NOT agree with the pointer: a disabled control is still reported, so
    // a screen reader can tell someone why pressing it does nothing. The pointer walks past it.
    button.setEnabled(false);
    KEEL_CHECK(reader->hitTest(onButton).id == button.semanticId());
    KEEL_CHECK(scene.hitTest(onButton) != &button); // the pointer walks past it, as it always has

    // Nothing is under a point outside everything.
    KEEL_CHECK_FALSE(reader->hitTest({-50.0f, -50.0f}).id.valid());
}

KEEL_TEST(ui_semantic_changes_are_typed_coalesced_and_delivered_once_a_frame) {
    Scene scene;
    scene.setSize({200.0f, 200.0f});
    Knob& knob = scene.root().emplace<Knob>("Cutoff");
    Toggle& toggle = scene.root().emplace<Toggle>("Loop", false);
    scene.layoutIfNeeded();
    const std::shared_ptr<SemanticSurface>& reader = scene.semanticSurface();

    int notified = 0;
    const SemanticSurface::Observer token = reader->addObserver([&notified] { ++notified; });
    KEEL_REQUIRE(token != 0);

    // A drag is one value change, not sixty: what the platform wants is the value it ended on.
    for (int i = 1; i <= 20; ++i) {
        knob.setValue(static_cast<float>(i) / 20.0f);
    }
    toggle.setChecked(true);
    KEEL_CHECK_EQ(notified, 0); // nothing is delivered in the middle of a mutation

    static_cast<void>(scene.frame(1.0)); // the defined delivery point
    KEEL_CHECK_EQ(notified, 1);

    std::vector<SemanticEvent> events;
    reader->drain(events);
    int values = 0;
    int states = 0;
    for (const SemanticEvent& event : events) {
        if (event.change == SemanticChange::ValueChanged && event.id == knob.semanticId()) {
            ++values;
        }
        if (event.change == SemanticChange::StateChanged && event.id == toggle.semanticId()) {
            ++states;
        }
    }
    KEEL_CHECK_EQ(values, 1);
    KEEL_CHECK_EQ(states, 1);
    KEEL_CHECK_EQ(reader->queued(), std::size_t{0});

    // Focus is its own event, and an element leaving names itself so a bridge can drop the
    // provider it was holding.
    scene.setFocus(&knob);
    static_cast<void>(scene.root().remove(toggle));
    reader->drain(events);
    bool sawFocus = false;
    bool sawRemoved = false;
    for (const SemanticEvent& event : events) {
        sawFocus = sawFocus || (event.change == SemanticChange::FocusMoved && event.id == knob.semanticId());
        sawRemoved = sawRemoved || event.change == SemanticChange::Removed;
    }
    KEEL_CHECK(sawFocus);
    KEEL_CHECK(sawRemoved);

    // The version moves whether or not anyone listens, so a bridge may poll instead.
    reader->removeObserver(token);
    const std::uint64_t version = reader->version();
    knob.setValue(0.125f);
    KEEL_CHECK(reader->version() > version);
    KEEL_CHECK_EQ(reader->queued(), std::size_t{0}); // nothing queued with nobody listening
}

// A focus that rests on an item moves when the item does. A menu's highlighted row is its keyboard
// focus, so moving the highlight must post a focus move naming the row - and only while the menu
// holds the focus: a menu under the pointer alone has not taken the keyboard from anything.
KEEL_TEST(ui_semantic_a_focused_menu_moving_its_highlight_moves_the_focus_to_the_row) {
    Scene scene;
    scene.setSize({200.0f, 200.0f});
    Menu& menu = scene.root().emplace<Menu>();
    const auto entry = [](const char* text) {
        MenuItem item;
        item.text = text;
        return item;
    };
    menu.setItems({entry("Cut"), entry("Copy"), entry("Paste")});
    scene.layoutIfNeeded();
    const std::shared_ptr<SemanticSurface>& reader = scene.semanticSurface();
    const SemanticSurface::Observer token = reader->addObserver([] {});
    KEEL_REQUIRE(token != 0);
    std::vector<SemanticEvent> events;
    const auto focusMovesToRows = [&](std::vector<std::uint32_t>& rows) {
        static_cast<void>(scene.frame(1.0));
        reader->drain(events);
        rows.clear();
        for (const SemanticEvent& event : events) {
            if (event.change == SemanticChange::FocusMoved && event.id == menu.semanticId()) {
                rows.push_back(event.item);
            }
        }
    };
    std::vector<std::uint32_t> rows;

    menu.setHighlighted(1); // not focused: the pointer is over it, the keyboard is elsewhere
    focusMovesToRows(rows);
    KEEL_CHECK(rows.empty());

    scene.setFocus(&menu);
    focusMovesToRows(rows); // the scene's own move, onto the menu as a whole
    menu.setHighlighted(2);
    menu.setHighlighted(0);
    focusMovesToRows(rows);
    KEEL_REQUIRE_EQ(rows.size(), std::size_t{2});
    KEEL_CHECK_EQ(rows[0], 2u);
    KEEL_CHECK_EQ(rows[1], 0u); // in order, so the last one a reader hears is where the focus is

    SemanticNode node;
    KEEL_REQUIRE(reader->describe(menu.semanticId(), node));
    KEEL_CHECK_EQ(node.focusedItem, 0u); // and the tree agrees with the event
    reader->removeObserver(token);
}

KEEL_TEST(ui_semantic_a_product_can_say_what_something_is_called) {
    Scene scene;
    scene.setSize({200.0f, 200.0f});
    Button& button = scene.root().emplace<Button>("Run");
    Panel& panel = scene.root().emplace<Panel>();
    scene.layoutIfNeeded();
    const std::shared_ptr<SemanticSurface>& reader = scene.semanticSurface();

    // A panel with nothing to be called is a box the layout cares about and nobody else. Its id is
    // a developer's lookup key and is never read aloud.
    panel.setId("filter-column");
    SemanticNode node;
    KEEL_CHECK_FALSE(reader->describe(panel.semanticId(), node));

    // Named, it becomes the group its heading names.
    panel.setAccessibleName("Filter");
    KEEL_REQUIRE(reader->describe(panel.semanticId(), node));
    KEEL_CHECK(node.role == SemanticRole::Panel);
    KEEL_CHECK(node.name == "Filter");

    // The product's word beats what the control would have said about itself, and the tooltip.
    KEEL_REQUIRE(reader->describe(button.semanticId(), node));
    KEEL_CHECK(node.name == "Run");
    button.setTooltip("Start the engine");
    KEEL_REQUIRE(reader->describe(button.semanticId(), node));
    KEEL_CHECK(node.name == "Run"); // its own text still wins over a tooltip
    button.setAccessibleName("Start playback");
    KEEL_REQUIRE(reader->describe(button.semanticId(), node));
    KEEL_CHECK(node.name == "Start playback");

    // An icon button with no text of its own falls back to what a sighted user is told on hover.
    Button& icon = scene.root().emplace<Button>("");
    icon.setTooltip("Rewind");
    scene.layoutIfNeeded();
    KEEL_REQUIRE(reader->describe(icon.semanticId(), node));
    KEEL_CHECK(node.name == "Rewind");
}

KEEL_TEST(ui_semantic_a_range_reads_in_the_units_the_person_is_shown) {
    Scene scene;
    scene.setSize({200.0f, 200.0f});
    Knob& knob = scene.root().emplace<Knob>("Cutoff");
    // An exponential parameter, the case a linear guess gets wrong: half way along is not half way
    // between twenty and twenty thousand.
    knob.setPlainRange(RangeControl::PlainRange{
        20.0f, 20000.0f, [](float n) { return 20.0f * std::pow(1000.0f, n); },
        [](float p) { return std::log(std::clamp(p, 20.0f, 20000.0f) / 20.0f) / std::log(1000.0f); }});
    knob.setFormatter([](float n) {
        char text[32];
        std::snprintf(text, sizeof(text), "%.0f Hz", static_cast<double>(20.0f * std::pow(1000.0f, n)));
        return std::string(text);
    });
    knob.setValue(0.5f);
    scene.layoutIfNeeded();
    const std::shared_ptr<SemanticSurface>& reader = scene.semanticSurface();

    SemanticNode node;
    KEEL_REQUIRE(reader->describe(knob.semanticId(), node));
    KEEL_CHECK_NEAR(node.minimum, 20.0f, 1e-3f);
    KEEL_CHECK_NEAR(node.maximum, 20000.0f, 1e-1f);
    KEEL_CHECK_NEAR(node.current, 632.456f, 0.1f); // 20 * 1000^0.5, not 10010
    KEEL_CHECK(node.value == "632 Hz");
    KEEL_CHECK(node.step > 0.0f); // measured where the control stands, because the curve is not flat

    // And a value set in those units lands where the person asked, through the curve rather than
    // across it.
    SemanticRequest request;
    request.action = SemanticAction::SetValue;
    request.value = 2000.0f;
    KEEL_REQUIRE(scene.semanticSurface()->perform(knob.semanticId(), request).ok());
    KEEL_REQUIRE(reader->describe(knob.semanticId(), node));
    KEEL_CHECK_NEAR(node.current, 2000.0f, 1.0f);
    KEEL_CHECK(node.value == "2000 Hz");

    // A control nobody told about units still says what it always said, so nothing that predates
    // this reads differently.
    Knob& plainKnob = scene.root().emplace<Knob>("Mix");
    plainKnob.setValue(0.25f);
    scene.layoutIfNeeded();
    KEEL_REQUIRE(reader->describe(plainKnob.semanticId(), node));
    KEEL_CHECK_NEAR(node.minimum, 0.0f, 1e-6f);
    KEEL_CHECK_NEAR(node.maximum, 1.0f, 1e-6f);
    KEEL_CHECK_NEAR(node.current, 0.25f, 1e-6f);
}
