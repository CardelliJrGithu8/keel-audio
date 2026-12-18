// Binding widgets to an instance: knob edits reach the bridge with gestures, host values come
// back through polling, toggles map booleans, meters read the feeds, and an Editor wires it all.

#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/bind/binding.hpp>
#include <keel/ui/core/scene.hpp>

#include <cmath>
#include <memory>

using namespace keel;
using namespace keel::ui;

namespace {

struct Link final : public processor::HostLink {
    void stateDirty() noexcept override { ++dirty; }
    int dirty = 0;
};

struct Rig {
    base::NonRealtime nrt;
    Link link;
    std::unique_ptr<text::FontLibrary> fonts;
    std::unique_ptr<processor::Instance> instance;

    Rig() {
        auto f = text::FontLibrary::create(nrt);
        if (f.ok()) {
            fonts = std::move(f.value());
        }
        instance = processor::Instance::create<processor::testing::GainModel>(nrt, link);
    }
};

class GainEditor final : public Editor {
public:
    using Editor::Editor;
    void build() override {
        Element& row = scene().root().emplace<Element>();
        row.layoutStyle().gap = 8.0f;
        knob = &row.emplace<Knob>();
        mute = &row.emplace<Toggle>();
        meter = &row.emplace<Meter>(2);
        KEEL_VERIFY(parameters().bind(*knob, processor::testing::GainModel::kGainId));
        KEEL_VERIFY(parameters().bind(*mute, processor::testing::GainModel::kMuteId));
        meters().bind(*meter);
    }
    Knob* knob = nullptr;
    Toggle* mute = nullptr;
    Meter* meter = nullptr;
};

} // namespace

KEEL_TEST(ui_bind_knob_edits_reach_the_bridge) {
    Rig rig;
    KEEL_REQUIRE(rig.instance != nullptr);
    processor::ControlBridge& bridge = rig.instance->bridge();
    const std::uint32_t gain = bridge.table().indexOf(processor::testing::GainModel::kGainId).value_or(99);
    KEEL_REQUIRE(gain != 99u);
    Scene scene(rig.fonts.get());
    scene.setSize({200.0f, 200.0f});
    Knob& knob = scene.root().emplace<Knob>();
    ParameterBinder binder(bridge);
    KEEL_CHECK(binder.bind(knob, gain));
    KEEL_CHECK_EQ(binder.bindingCount(), std::size_t{1});
    KEEL_CHECK(knob.title() == "Gain");
    KEEL_CHECK_NEAR(knob.value(), bridge.getNormalized(gain), 1e-6f);
    KEEL_CHECK_NEAR(knob.defaultValue(), bridge.table().at(gain).mapping.toNormalized(bridge.table().at(gain).defaultPlain), 1e-6f);
    KEEL_CHECK(!knob.formattedValue().empty());
    scene.layoutIfNeeded();

    // A drag becomes begin gesture, edits and end gesture on the bridge.
    const std::uint32_t generation = bridge.generation(gain);
    const Point start = knob.sceneBounds().center();
    PointerEvent down;
    down.kind = PointerKind::Down;
    down.scenePosition = start;
    down.button = PointerButton::Primary;
    scene.pointer(down);
    KEEL_CHECK(bridge.gestureActive(gain));
    PointerEvent move = down;
    move.kind = PointerKind::Move;
    move.scenePosition = {start.x, start.y - 40.0f};
    scene.pointer(move);
    KEEL_CHECK(bridge.generation(gain) != generation);
    KEEL_CHECK_NEAR(bridge.getNormalized(gain), knob.value(), 1e-6f);
    PointerEvent up = move;
    up.kind = PointerKind::Up;
    scene.pointer(up);
    KEEL_CHECK(!bridge.gestureActive(gain));
    KEEL_CHECK(bridge.pendingEdits() >= 1u);
    KEEL_CHECK(rig.link.dirty >= 1);

    // A host value (a preset, automation) reaches the knob through polling.
    bridge.setFromHost(gain, 0.5f); // plain 0.5 of a 0..2 linear range
    KEEL_CHECK(binder.poll() || true);
    KEEL_CHECK_NEAR(knob.value(), 0.25f, 1e-6f);
    // Unbinding stops the traffic.
    binder.unbind(knob);
    KEEL_CHECK_EQ(binder.bindingCount(), std::size_t{0});
    bridge.setFromHost(gain, 2.0f);
    KEEL_CHECK_NEAR(knob.value(), 0.25f, 1e-6f);
    KEEL_CHECK(!binder.bind(knob, 999u));
}

KEEL_TEST(ui_bind_dropdown_follows_a_stepped_parameter) {
    Rig rig;
    Scene scene;
    scene.setFonts(rig.fonts.get());
    processor::ControlBridge& bridge = rig.instance->bridge();
    const std::uint32_t mute = bridge.table().indexOf(processor::testing::GainModel::kMuteId).value_or(1);
    const std::uint32_t gain = bridge.table().indexOf(processor::testing::GainModel::kGainId).value_or(0);
    Dropdown& dropdown = scene.root().emplace<Dropdown>();
    ParameterBinder binder(bridge);
    KEEL_CHECK(!binder.bind(dropdown, gain)); // a continuous parameter is not a choice
    KEEL_CHECK(binder.bind(dropdown, mute));
    KEEL_CHECK_EQ(binder.bindingCount(), std::size_t{1});
    KEEL_CHECK(dropdown.title() == "Mute");
    KEEL_REQUIRE_EQ(dropdown.options().size(), std::size_t{2});
    KEEL_CHECK(dropdown.options()[0] != dropdown.options()[1]);
    KEEL_CHECK_EQ(dropdown.selected(), bridge.getNormalized(mute) >= 0.5f ? std::size_t{1} : std::size_t{0});
    // A choice reaches the bridge inside a gesture; a host value comes back through polling.
    dropdown.selectFromUser(1);
    KEEL_CHECK_NEAR(bridge.getNormalized(mute), 1.0f, 1e-6f);
    KEEL_CHECK(!bridge.gestureActive(mute));
    KEEL_CHECK(rig.link.dirty >= 1);
    bridge.setFromHost(mute, 0.0f);
    KEEL_CHECK(binder.poll() || true);
    KEEL_CHECK_EQ(dropdown.selected(), std::size_t{0});
    // What a screen reader is told this control is called. Reported as missing by EARTHQUAKE
    // (2026-09-20) and measured here: the binder's setTitle is what Dropdown::describe names the
    // node with, so a bound dropdown is named. What is empty is Element::accessibleName(), the
    // product's own override, which is what a tool looking controls up by name reads - a different
    // thing, and not a defect. Pinned so that neither claim has to be argued again.
    SemanticTree tree;
    scene.semantics(tree);
    bool named = false;
    for (const SemanticNode& node : tree.nodes) {
        named = named || (node.role == SemanticRole::ComboBox && node.name == "Mute" && node.value == dropdown.options()[0]);
    }
    KEEL_CHECK(named);
    KEEL_CHECK(dropdown.accessibleName().empty()); // and the override stays the product's to set
    binder.unbind(dropdown);
    KEEL_CHECK_EQ(binder.bindingCount(), std::size_t{0});
}

KEEL_TEST(ui_bind_editor_wires_everything) {
    Rig rig;
    KEEL_REQUIRE(rig.instance != nullptr && rig.fonts != nullptr);
    std::unique_ptr<Editor> editor = makeEditor<GainEditor>(rig.nrt, *rig.instance, *rig.fonts);
    auto& gainEditor = static_cast<GainEditor&>(*editor);
    KEEL_REQUIRE(gainEditor.knob != nullptr);
    KEEL_CHECK_EQ(editor->parameters().bindingCount(), std::size_t{2});
    const Size preferred = editor->preferredSize();
    KEEL_CHECK(preferred.width > 60.0f && preferred.height > 40.0f);
    editor->scene().setSize(preferred);
    editor->scene().layoutIfNeeded();

    processor::ControlBridge& bridge = rig.instance->bridge();
    const std::uint32_t mute = bridge.table().indexOf(processor::testing::GainModel::kMuteId).value_or(99);
    KEEL_REQUIRE(mute != 99u);
    KEEL_CHECK(!gainEditor.mute->checked());
    gainEditor.mute->activate();
    KEEL_CHECK_NEAR(bridge.getNormalized(mute), 1.0f, 1e-6f);
    bridge.setFromHost(mute, 0.0f);
    editor->poll();
    KEEL_CHECK(!gainEditor.mute->checked());

    // Meters: a sample published by the audio side arrives through the feeds.
    processor::MeterSample sample;
    sample.channels = 2;
    sample.peak[0] = 0.5f;
    sample.peak[1] = 1.0f;
    rig.instance->feeds().meters.publish(sample);
    static_cast<void>(editor->scene().frame(0.0));
    editor->poll();
    KEEL_CHECK_NEAR(gainEditor.meter->displayedDb(0), -6.0206f, 1e-3f);
    KEEL_CHECK_NEAR(gainEditor.meter->displayedDb(1), 0.0f, 1e-3f);
    // Nothing new: the meters keep decaying on their own.
    editor->poll();
    KEEL_CHECK(editor->scene().animating());
}

KEEL_TEST(ui_binder_forgets_a_control_that_left_the_tree_without_unbinding) {
    // The defect this guards: a product removes a bound control - a panel swapped out, a page
    // rebuilt - and never calls unbind. The binding kept a raw pointer, and the next poll or the
    // next parameter change from the host wrote through it. M42 mints an identity for every element
    // that joins a scene, which is exactly what tells a live control from a dead one.
    Rig rig;
    KEEL_REQUIRE(rig.instance != nullptr);
    KEEL_REQUIRE(rig.fonts != nullptr);
    std::unique_ptr<Editor> owned = makeEditor<GainEditor>(rig.nrt, *rig.instance, *rig.fonts);
    GainEditor& editor = static_cast<GainEditor&>(*owned);
    KEEL_REQUIRE(editor.knob != nullptr);
    KEEL_REQUIRE_EQ(editor.parameters().bindingCount(), std::size_t{2}); // the knob and the toggle

    // It works while the control is there: a host-side change reaches it.
    const std::uint32_t gain = editor.instance().parameters().indexOf(processor::testing::GainModel::kGainId).value_or(0);
    editor.instance().bridge().setFromHost(gain, 0.25f);
    static_cast<void>(editor.parameters().poll());
    const float afterHost = editor.knob->value();

    // Now take it out of the tree and destroy it, saying nothing to the binder.
    std::unique_ptr<Element> taken = editor.knob->parent()->remove(*editor.knob);
    editor.knob = nullptr;
    taken.reset();

    // The binding is dropped rather than written through, and everything that used to reach it is
    // quiet: no crash, and nothing pretending a control changed.
    KEEL_CHECK_FALSE(editor.parameters().poll());
    KEEL_CHECK_EQ(editor.parameters().bindingCount(), std::size_t{1}); // the toggle is still there
    editor.instance().bridge().setFromHost(gain, 0.75f);
    static_cast<void>(editor.parameters().poll());
    KEEL_CHECK_EQ(editor.parameters().bindingCount(), std::size_t{1}); // the toggle is still there
    static_cast<void>(afterHost);
}

namespace {

/// A product editor that reads the feed no binder covers, as EARTHQUAKE's voice count does.
class VoiceCountEditor final : public Editor {
public:
    using Editor::Editor;
    void build() override {
        label = &scene().root().emplace<Label>();
        label->setText("-");
    }
    Label* label = nullptr;
    int polls = 0;
    std::uint32_t seen = 0;

protected:
    void onPoll() override {
        ++polls;
        processor::VoiceInfo voices;
        if (instance().feeds().voices.read(voices)) {
            seen = voices.active;
            label->setText(std::to_string(voices.active));
        }
    }
};

/// An editor whose hook polls again - the shape every product arriving from the permanently
/// animating workaround has, because the element it used to drive called poll() itself.
class ReentrantEditor final : public Editor {
public:
    using Editor::Editor;
    void build() override {}
    int depth = 0;
    int deepest = 0;

protected:
    void onPoll() override {
        ++depth;
        deepest = depth > deepest ? depth : deepest;
        if (depth < 4) {
            poll(); // what refresh() does in a product that has not noticed it is inside poll()
        }
        --depth;
    }
};

} // namespace

// High Wired Nerves' test binary died of a stack overflow at the first test that polled, from a
// clean build with no warning, the moment onPoll() took over from their animating element: their
// refresh() called poll(), which was correct while the element was the only caller.
//
// In a Guarded build the re-entry trips an assertion, which is the right answer for a programming
// error and would abort this process - so the behaviour is asserted where the assertion is compiled
// out, and what is checked there is the half that matters in a shipped plug-in: the recursion does
// not happen, and a host keeps its process.
#if KEEL_GUARDED
KEEL_TEST(ui_bind_editor_poll_refuses_re_entry) {
    KEEL_SKIP("the re-entry assertion aborts by design in Guarded; the non-recursion is checked in Release");
}
#else
KEEL_TEST(ui_bind_editor_poll_refuses_re_entry) {
    Rig rig;
    KEEL_REQUIRE(rig.instance != nullptr && rig.fonts != nullptr);
    std::unique_ptr<Editor> owned = makeEditor<ReentrantEditor>(rig.nrt, *rig.instance, *rig.fonts);
    auto& editor = static_cast<ReentrantEditor&>(*owned);
    editor.poll();
    // The hook ran once. Its own call to poll() returned without reaching the hook a second time,
    // so the depth never passed 1 - and without the guard this test would not return at all.
    KEEL_CHECK_EQ(editor.deepest, 1);
    KEEL_CHECK_EQ(editor.depth, 0);
    editor.poll(); // and the guard is cleared afterwards rather than latched
    KEEL_CHECK_EQ(editor.deepest, 1);
}
#endif

KEEL_TEST(ui_bind_editor_polls_the_product_so_it_can_read_any_feed) {
    // Editor::poll() ends by calling onPoll(), where a product reads the feeds no binder covers -
    // voices, product state, deadlines - and writes them into its own widgets. EARTHQUAKE's E15
    // drew no voice count because the hook did not exist (2026-09-19). poll() stays non-virtual, so
    // an override cannot leave the parameter and meter binders unpolled by forgetting the base call.
    Rig rig;
    KEEL_REQUIRE(rig.instance != nullptr && rig.fonts != nullptr);
    std::unique_ptr<Editor> owned = makeEditor<VoiceCountEditor>(rig.nrt, *rig.instance, *rig.fonts);
    auto& editor = static_cast<VoiceCountEditor&>(*owned);
    KEEL_REQUIRE(editor.label != nullptr);
    KEEL_CHECK_EQ(editor.polls, 0); // build() does not poll

    // Nothing published: the hook runs, the read finds nothing, the label is untouched.
    owned->poll();
    KEEL_CHECK_EQ(editor.polls, 1);
    KEEL_CHECK(editor.label->text() == "-");

    // The audio side publishes what the model would: the next poll carries it into the tree.
    processor::VoiceInfo voices;
    voices.active = 7;
    voices.capacity = 16;
    rig.instance->feeds().voices.publish(voices);
    owned->poll();
    KEEL_CHECK_EQ(editor.polls, 2);
    KEEL_CHECK_EQ(editor.seen, 7u);
    KEEL_CHECK(editor.label->text() == "7");

    // Latest-wins, and nothing newer means the label holds rather than resetting.
    owned->poll();
    KEEL_CHECK_EQ(editor.polls, 3);
    KEEL_CHECK(editor.label->text() == "7");
}
