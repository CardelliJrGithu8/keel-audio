// Undo in an editor: the bar's buttons follow what can be taken back and say what that is, the
// keyboard reaches the history wherever the focus is, a text field editing its own text keeps its
// own Ctrl+Z, and a knob dragged with the pointer is one step.

#include <keel/processor/testing/gain_model.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/bind/binding.hpp>
#include <keel/ui/bind/history_bar.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/widgets/text_area.hpp>

#include <cmath>
#include <cstdint>
#include <memory>
#include <string>

using namespace keel;
using namespace keel::ui;

namespace {

struct Rig {
    base::NonRealtime nrt;
    processor::HostLink link;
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

class BarEditor final : public Editor {
public:
    using Editor::Editor;
    void build() override {
        Element& row = scene().root().emplace<Element>();
        row.layoutStyle().gap = 8.0f;
        bar = &row.emplace<HistoryBar>(history());
        knob = &row.emplace<Knob>();
        area = &row.emplace<TextArea>("text");
        gain = instance().parameters().indexOf(processor::testing::GainModel::kGainId).value_or(0);
        bound = parameters().bind(*knob, processor::testing::GainModel::kGainId);
        scene().setSize({480.0f, 220.0f}); // nothing has bounds to point at without one
        scene().layoutIfNeeded();
    }
    HistoryBar* bar = nullptr;
    Knob* knob = nullptr;
    TextArea* area = nullptr;
    std::uint32_t gain = 0;
    bool bound = false;
};

/// Records, from inside the scene's own teardown, whether the editor's history was still there.
/// ui::HistoryBar drops its observer in its destructor, and the tree is destroyed with the scene,
/// so an editor that destroys its history first would run that against an object that has gone.
struct HistoryWitness final : Element {
    HistoryWitness(processor::History& history, bool& aliveOut) : history_(&history), alive_(&aliveOut) {}
    ~HistoryWitness() override {
        // A destroyed History leaves an empty step list behind on every standard library this
        // builds on, so "can still undo" is a faithful answer to "is it still there".
        *alive_ = history_->canUndo();
    }
    [[nodiscard]] std::string_view typeName() const noexcept override { return "HistoryWitness"; }

private:
    processor::History* history_;
    bool* alive_;
};

class WitnessEditor final : public Editor {
public:
    WitnessEditor(const base::NonRealtime& nrt, processor::Instance& instance, text::FontLibrary& fonts, bool& aliveOut)
        : Editor(nrt, instance, fonts), alive_(&aliveOut) {}
    void build() override {
        scene().root().emplace<HistoryBar>(history());
        scene().root().emplace<HistoryWitness>(history(), *alive_);
        scene().setSize({320.0f, 120.0f});
    }

private:
    bool* alive_;
};

KeyEvent shortcut(Key key, bool shift = false) {
    KeyEvent e;
    e.kind = KeyKind::Down;
    e.key = key;
    e.modifiers.control = true;
    e.modifiers.command = true;
    e.modifiers.shift = shift;
    return e;
}

PointerEvent at(PointerKind kind, Point scene, PointerButton button = PointerButton::Primary) {
    PointerEvent e;
    e.kind = kind;
    e.scenePosition = scene;
    e.button = button;
    return e;
}

} // namespace

KEEL_TEST(ui_history_bar_follows_what_can_be_taken_back) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    std::unique_ptr<Editor> owned = makeEditor<BarEditor>(rig.nrt, *rig.instance, *rig.fonts);
    auto& editor = static_cast<BarEditor&>(*owned);
    KEEL_REQUIRE(editor.bar != nullptr);
    KEEL_REQUIRE(editor.bound);

    // Nothing done yet: both buttons are dead and say so.
    KEEL_CHECK_FALSE(editor.bar->undoButton().enabled());
    KEEL_CHECK_FALSE(editor.bar->redoButton().enabled());
    KEEL_CHECK(editor.bar->undoButton().tooltip() == "Nothing to undo");

    // A knob dragged with the pointer: one step, and the bar wakes up on its own because the
    // history told it, not because anything asked the bar.
    const Rect knobBounds = editor.knob->sceneBounds();
    const Point centre = knobBounds.center();
    editor.scene().pointer(at(PointerKind::Down, centre));
    editor.scene().pointer(at(PointerKind::Move, {centre.x, centre.y - 20.0f}, PointerButton::None));
    editor.scene().pointer(at(PointerKind::Move, {centre.x, centre.y - 40.0f}, PointerButton::None));
    editor.scene().pointer(at(PointerKind::Up, {centre.x, centre.y - 40.0f}));
    KEEL_REQUIRE(editor.history().canUndo());
    KEEL_CHECK_EQ(editor.history().undoDepth(), std::size_t{1}); // the whole drag, not each step
    KEEL_CHECK(editor.bar->undoButton().enabled());
    KEEL_CHECK(editor.bar->undoButton().tooltip() == "Undo " + std::string(editor.history().undoLabel()));

    const float moved = editor.instance().values().get(editor.gain);
    // The button takes it back, and the knob follows because the binder hears the value change.
    editor.bar->undoButton().activate();
    KEEL_CHECK_FALSE(editor.history().canUndo());
    KEEL_CHECK(editor.bar->redoButton().enabled());
    KEEL_CHECK_FALSE(editor.bar->undoButton().enabled());
    KEEL_CHECK(editor.instance().values().get(editor.gain) != moved);

    editor.bar->redoButton().activate();
    KEEL_CHECK(std::fabs(editor.instance().values().get(editor.gain) - moved) < 1e-6f);
    KEEL_CHECK(editor.bar->undoButton().enabled());
}

KEEL_TEST(ui_history_answers_the_keyboard_wherever_the_focus_is) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    std::unique_ptr<Editor> owned = makeEditor<BarEditor>(rig.nrt, *rig.instance, *rig.fonts);
    auto& editor = static_cast<BarEditor&>(*owned);

    editor.instance().bridge().set(editor.gain, 0.25f);
    editor.instance().bridge().set(editor.gain, 0.75f);
    KEEL_CHECK_EQ(editor.history().undoDepth(), std::size_t{2});

    // With nothing focused, the shortcut still reaches the history: it belongs to the editor.
    editor.scene().setFocus(nullptr);
    editor.scene().key(shortcut(Key::Z));
    KEEL_CHECK(std::fabs(editor.instance().values().get(editor.gain) - 0.25f) < 1e-6f);
    editor.scene().key(shortcut(Key::Z));
    KEEL_CHECK_FALSE(editor.history().canUndo());

    // Ctrl+Y and Ctrl+Shift+Z both put it back.
    editor.scene().key(shortcut(Key::Y));
    KEEL_CHECK(std::fabs(editor.instance().values().get(editor.gain) - 0.25f) < 1e-6f);
    editor.scene().key(shortcut(Key::Z, true));
    KEEL_CHECK(std::fabs(editor.instance().values().get(editor.gain) - 0.75f) < 1e-6f);
    KEEL_CHECK_FALSE(editor.history().canRedo());

    // A knob with the focus does not swallow it either.
    editor.scene().setFocus(editor.knob);
    editor.scene().key(shortcut(Key::Z));
    KEEL_CHECK(std::fabs(editor.instance().values().get(editor.gain) - 0.25f) < 1e-6f);

    // A text area editing its own text keeps its own Ctrl+Z (M37): it consumes the key before the
    // scene's handler ever sees it, so typing is taken back by the editor's own history and not by
    // the product's.
    editor.scene().setFocus(editor.area);
    KeyEvent typed;
    typed.kind = KeyKind::Text;
    typed.text[0] = '!';
    editor.scene().key(typed);
    KEEL_CHECK(editor.area->text() == "!text"); // its caret starts at the beginning
    const std::size_t depth = editor.history().undoDepth();
    editor.scene().key(shortcut(Key::Z));
    KEEL_CHECK(editor.area->text() == "text"); // the area undid its own typing
    KEEL_CHECK_EQ(editor.history().undoDepth(), depth); // and the product's history did not move
}

KEEL_TEST(ui_editor_destroys_its_scene_before_its_history) {
    Rig rig;
    KEEL_REQUIRE(rig.instance != nullptr);
    KEEL_REQUIRE(rig.fonts != nullptr);
    bool historyWasAlive = false;
    {
        std::unique_ptr<Editor> owned = makeEditor<WitnessEditor>(rig.nrt, *rig.instance, *rig.fonts, historyWasAlive);
        // One step, so "can undo" distinguishes a live history from a destroyed one.
        {
            processor::History::Edit edit = owned->history().edit("A change");
            owned->instance().bridge().set(0, 0.5f);
            edit.commit();
        }
        KEEL_REQUIRE(owned->history().canUndo());
    }
    // The element tree goes away with the scene, and an element that watches the history must find
    // it still there when it does.
    KEEL_CHECK(historyWasAlive);
}
