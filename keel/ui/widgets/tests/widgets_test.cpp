// Widgets: labels measure text, buttons and toggles activate from pointer and keys, range
// controls drag, wheel, step and reset with gesture brackets, meters have ballistics, text
// fields edit and select, lists select, scroll and activate, text areas wrap, scroll and edit
// paragraphs, path fields browse and take dropped files, and a gallery renders to reference
// screenshots on the software backend.

#include <keel/image/image.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/core/visual_design.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/list_view.hpp>
#include <keel/ui/widgets/meter.hpp>
#include <keel/ui/widgets/dropdown.hpp>
#include <keel/ui/widgets/menu.hpp>
#include <keel/ui/widgets/path_field.hpp>
#include <keel/ui/widgets/popup.hpp>
#include <keel/ui/widgets/scroll_view.hpp>
#include <keel/ui/widgets/sheet.hpp>
#include <keel/ui/widgets/tabs.hpp>
#include <keel/ui/widgets/text_area.hpp>
#include <keel/ui/widgets/table_view.hpp>
#include <keel/ui/widgets/text_field.hpp>
#include <keel/ui/widgets/tree_view.hpp>
#include <keel/ui/widgets/visual_systems.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

struct Rig {
    base::NonRealtime nrt;
    std::unique_ptr<text::FontLibrary> fonts;
    Scene scene;

    Rig() {
        auto created = text::FontLibrary::create(nrt);
        if (created.ok()) {
            fonts = std::move(created.value());
            scene.setFonts(fonts.get());
        }
        scene.setSize({400.0f, 300.0f});
    }
};

/// A host that has file dialogs and answers them when the test says so, as a window would from a
/// later turn of its message loop.
class DialogHost final : public SceneHost {
public:
    void requestFrame() override {}
    void cursorChanged(Cursor) override {}
    bool supportsFileDialogs() const override { return dialogs; }
    bool requestFileDialog(const FileDialogRequest& request, FileDialogCallback done) override {
        if (!dialogs) {
            return false;
        }
        requests.push_back(request);
        pending.push_back(std::move(done));
        return true;
    }
    void answer(std::vector<std::string> paths) {
        FileDialogResult result;
        result.paths = std::move(paths);
        FileDialogCallback done = std::move(pending.front());
        pending.erase(pending.begin());
        done(result);
    }
    bool dialogs = true;
    std::vector<FileDialogRequest> requests;
    std::vector<FileDialogCallback> pending;
};

DropEvent dragging(DropKind kind, Point scene, std::span<const std::string> paths) {
    DropEvent e;
    e.kind = kind;
    e.scenePosition = scene;
    e.paths = paths;
    return e;
}

PointerEvent at(PointerKind kind, Point scene, PointerButton button = PointerButton::Primary) {
    PointerEvent e;
    e.kind = kind;
    e.scenePosition = scene;
    e.button = button;
    return e;
}

KeyEvent key(Key k, bool shift = false) {
    KeyEvent e;
    e.kind = KeyKind::Down;
    e.key = k;
    e.modifiers.shift = shift;
    return e;
}

KeyEvent shortcut(Key k) {
    KeyEvent e = key(k);
    e.modifiers.control = true;
    e.modifiers.command = true;
    return e;
}

KeyEvent typed(const char* utf8) {
    KeyEvent e;
    e.kind = KeyKind::Text;
    std::strncpy(e.text, utf8, sizeof(e.text) - 1);
    return e;
}

} // namespace

// A disabled button or toggle says so in its text, as a dropdown does: a dimmed fill under
// full-strength text reads as pressable on the dark theme and then does nothing (Bad Memory,
// 2026-09-23, who had kept their Dream button enabled rather than let it look like that).
KEEL_TEST(ui_widgets_disabled_buttons_and_toggles_dim_their_text) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    Button& button = rig.scene.root().emplace<Button>("Dream");
    Toggle& toggle = rig.scene.root().emplace<Toggle>("Keep memory", false);
    rig.scene.layoutIfNeeded();
    const Color text = rig.scene.theme().color(theme::kColorText);
    const Color muted = rig.scene.theme().color(theme::kColorTextMuted);
    KEEL_REQUIRE(text != muted);
    const auto textColors = [&rig] {
        DisplayList list;
        static_cast<void>(rig.scene.paint(list));
        std::vector<Color> colors;
        for (const Command& c : list.commands()) {
            if (c.kind == CommandKind::DrawGlyphs) {
                colors.push_back(list.paints()[c.paint].color);
            }
        }
        return colors;
    };
    const std::vector<Color> enabled = textColors();
    KEEL_REQUIRE_EQ(enabled.size(), std::size_t{2});
    KEEL_CHECK(enabled[0] == text && enabled[1] == text);

    button.setEnabled(false);
    toggle.setEnabled(false);
    const std::vector<Color> disabled = textColors();
    KEEL_REQUIRE_EQ(disabled.size(), std::size_t{2});
    KEEL_CHECK(disabled[0] == muted);
    KEEL_CHECK(disabled[1] == muted);

    button.setEnabled(true);
    toggle.setEnabled(true);
    const std::vector<Color> again = textColors();
    KEEL_REQUIRE_EQ(again.size(), std::size_t{2});
    KEEL_CHECK(again[0] == text && again[1] == text);
}

// A theme whose tracks sink into their panel - a high-contrast one holds both deep, under words -
// outlines a knob's and a slider's track in its border colour, under the track, so the track keeps
// its width. By default nothing is drawn for it.
KEEL_TEST(ui_widgets_a_theme_can_outline_a_knob_s_and_a_slider_s_track) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    rig.scene.root().emplace<Knob>("Cutoff");
    rig.scene.root().emplace<Slider>();
    rig.scene.layoutIfNeeded();
    struct Drawn {
        CommandKind kind;
        Color color;
        float width;
    };
    const auto drawn = [&rig] {
        DisplayList list;
        static_cast<void>(rig.scene.paint(list));
        std::vector<Drawn> out;
        for (const Command& c : list.commands()) {
            const bool stroke = c.kind == CommandKind::StrokePath || c.kind == CommandKind::StrokeRoundedRect;
            out.push_back({c.kind, list.paints()[c.paint].color, stroke ? list.strokes()[c.stroke].width : 0.0f});
        }
        return out;
    };
    const Color border = rig.scene.theme().color(theme::kColorBorder);
    const Color track = rig.scene.theme().color(theme::kColorTrack);
    const auto edges = [&](const std::vector<Drawn>& d, CommandKind kind) {
        return std::count_if(d.begin(), d.end(), [&](const Drawn& x) { return x.kind == kind && x.color == border; });
    };
    const std::vector<Drawn> plain = drawn();

    Theme outlined = rig.scene.theme();
    outlined.setMetric(theme::kMetricTrackOutline, 2.0f);
    rig.scene.setTheme(outlined);
    const std::vector<Drawn> seen = drawn();
    // One more border-coloured stroke for each: the knob's arc and the slider's track.
    KEEL_CHECK_EQ(edges(seen, CommandKind::StrokePath), edges(plain, CommandKind::StrokePath) + 1);
    KEEL_CHECK_EQ(edges(seen, CommandKind::StrokeRoundedRect), edges(plain, CommandKind::StrokeRoundedRect) + 1);
    bool knobEdge = false;
    bool sliderEdge = false;
    for (std::size_t i = 0; i + 1 < seen.size(); ++i) {
        // The arc's outline is its width and the outline on each side, with the track drawn over it.
        knobEdge = knobEdge || (seen[i].kind == CommandKind::StrokePath && seen[i].color == border &&
                                std::abs(seen[i].width - 7.0f) < 1e-4f && seen[i + 1].kind == CommandKind::StrokePath &&
                                seen[i + 1].color == track && std::abs(seen[i + 1].width - 3.0f) < 1e-4f);
        // The slider's is drawn round its track, just after it.
        sliderEdge = sliderEdge || (seen[i].kind == CommandKind::FillRoundedRect && seen[i].color == track &&
                                    seen[i + 1].kind == CommandKind::StrokeRoundedRect && seen[i + 1].color == border &&
                                    std::abs(seen[i + 1].width - 2.0f) < 1e-4f);
    }
    KEEL_CHECK(knobEdge);
    KEEL_CHECK(sliderEdge);
}

KEEL_TEST(ui_widgets_label_measures_and_paints_text) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    Label& label = rig.scene.root().emplace<Label>("Cutoff");
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(label.textWidth() > 25.0f && label.textWidth() < 60.0f);
    KEEL_CHECK(label.bounds().width > 25.0f);
    KEEL_CHECK(label.bounds().height > 12.0f && label.bounds().height < 20.0f);
    label.setText("A much longer label text");
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(label.bounds().width > 100.0f);
    label.setFont(theme::kFontTitle);
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(label.bounds().height > 15.0f);
    DisplayList list;
    static_cast<void>(rig.scene.paint(list));
    bool glyphs = false;
    for (const Command& c : list.commands()) {
        glyphs = glyphs || c.kind == CommandKind::DrawGlyphs;
    }
    KEEL_CHECK(glyphs);
    SemanticTree tree;
    rig.scene.semantics(tree);
    KEEL_REQUIRE_EQ(tree.nodes.size(), std::size_t{1});
    KEEL_CHECK(tree.nodes[0].role == SemanticRole::Label);
    // Without a font library a label still measures (to nothing) and paints nothing.
    Scene bare;
    bare.setSize({100.0f, 100.0f});
    Label& orphan = bare.root().emplace<Label>("x");
    bare.layoutIfNeeded();
    KEEL_CHECK_NEAR(orphan.bounds().width, 0.0f, 1e-6f);
}

KEEL_TEST(ui_widgets_button_and_toggle_activate) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    int clicks = 0;
    Button& button = rig.scene.root().emplace<Button>("Run");
    button.setOnClick([&] { ++clicks; });
    std::vector<bool> toggles;
    Toggle& toggle = rig.scene.root().emplace<Toggle>("Bypass");
    toggle.setOnChange([&](bool on) { toggles.push_back(on); });
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(button.bounds().height >= 24.0f);
    KEEL_CHECK(button.bounds().width > 40.0f);

    const Point inside = button.sceneBounds().center();
    rig.scene.pointer(at(PointerKind::Down, inside));
    KEEL_CHECK(button.pressed());
    KEEL_CHECK_EQ(clicks, 0);
    rig.scene.pointer(at(PointerKind::Up, inside));
    KEEL_CHECK_EQ(clicks, 1);
    // Press inside, release outside: no click.
    rig.scene.pointer(at(PointerKind::Down, inside));
    rig.scene.pointer(at(PointerKind::Up, {390.0f, 290.0f}));
    KEEL_CHECK_EQ(clicks, 1);
    // Keyboard activation when focused; disabled buttons do nothing.
    rig.scene.setFocus(&button);
    rig.scene.key(key(Key::Space));
    KEEL_CHECK_EQ(clicks, 2);
    button.setEnabled(false);
    rig.scene.key(key(Key::Enter));
    button.activate();
    KEEL_CHECK_EQ(clicks, 2);

    const Point onToggle = toggle.sceneBounds().center();
    rig.scene.pointer(at(PointerKind::Down, onToggle));
    rig.scene.pointer(at(PointerKind::Up, onToggle));
    KEEL_CHECK(toggle.checked());
    KEEL_REQUIRE_EQ(toggles.size(), std::size_t{1});
    KEEL_CHECK(toggles[0]);
    KEEL_CHECK(rig.scene.animating()); // the thumb slides
    static_cast<void>(rig.scene.frame(1.0));
    static_cast<void>(rig.scene.frame(2.0));
    KEEL_CHECK(!rig.scene.animating());
    toggle.setChecked(false); // programmatic: no callback
    KEEL_CHECK_EQ(toggles.size(), std::size_t{1});
    SemanticTree tree;
    rig.scene.semantics(tree);
    KEEL_REQUIRE_EQ(tree.nodes.size(), std::size_t{4}); // button, its label, toggle, its label
    KEEL_CHECK(tree.nodes[0].role == SemanticRole::Button);
    KEEL_CHECK(tree.nodes[0].name == "Run");
    KEEL_CHECK(tree.nodes[2].role == SemanticRole::Toggle);
    KEEL_CHECK(!tree.nodes[2].checked);
}

KEEL_TEST(ui_widgets_knob_edits_with_gestures) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    Knob& knob = rig.scene.root().emplace<Knob>("Drive");
    std::vector<std::string> log;
    knob.setOnGestureBegin([&] { log.push_back("begin"); });
    knob.setOnGestureEnd([&] { log.push_back("end"); });
    knob.setOnChange([&](float v) { log.push_back("v=" + std::to_string(static_cast<int>(std::lround(v * 100.0f)))); });
    knob.setFormatter([](float v) { return std::to_string(static_cast<int>(std::lround(v * 100.0f))) + " %"; });
    knob.setDefaultValue(0.25f);
    knob.setValue(0.25f);
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(knob.bounds().height > 60.0f); // title, face, value
    KEEL_CHECK(knob.formattedValue() == "25 %");

    // Dragging 80 px up moves half the sweep (extent 160 px).
    const Point start = knob.sceneBounds().center();
    rig.scene.pointer(at(PointerKind::Down, start));
    rig.scene.pointer(at(PointerKind::Move, {start.x, start.y - 80.0f}, PointerButton::None));
    KEEL_CHECK_NEAR(knob.value(), 0.75f, 1e-4f);
    rig.scene.pointer(at(PointerKind::Up, {start.x, start.y - 80.0f}));
    KEEL_REQUIRE_EQ(log.size(), std::size_t{3});
    KEEL_CHECK(log[0] == "begin");
    KEEL_CHECK(log[1] == "v=75");
    KEEL_CHECK(log[2] == "end");
    KEEL_CHECK(!knob.gestureActive());

    // Wheel and keys step; shift is fine; Home/End jump; double click resets.
    log.clear();
    PointerEvent wheel = at(PointerKind::Wheel, start, PointerButton::None);
    wheel.wheelY = 1.0f;
    rig.scene.pointer(wheel);
    KEEL_CHECK_NEAR(knob.value(), 0.76f, 1e-4f);
    rig.scene.setFocus(&knob);
    rig.scene.key(key(Key::Left));
    KEEL_CHECK_NEAR(knob.value(), 0.75f, 1e-4f);
    rig.scene.key(key(Key::Up, true));
    KEEL_CHECK_NEAR(knob.value(), 0.751f, 1e-4f);
    rig.scene.key(key(Key::End));
    KEEL_CHECK_NEAR(knob.value(), 1.0f, 1e-6f);
    rig.scene.key(key(Key::Home));
    KEEL_CHECK_NEAR(knob.value(), 0.0f, 1e-6f);
    PointerEvent dbl = at(PointerKind::Down, start);
    dbl.clickCount = 2;
    rig.scene.pointer(dbl);
    rig.scene.pointer(at(PointerKind::Up, start));
    KEEL_CHECK_NEAR(knob.value(), 0.25f, 1e-6f);
    KEEL_CHECK_EQ(log.size(), std::size_t{18}); // six edits, each bracketed
    // Programmatic values fire nothing; stepped controls snap.
    log.clear();
    knob.setValue(0.5f);
    KEEL_CHECK(log.empty());
    knob.setSteps(4);
    knob.setValue(0.4f);
    KEEL_CHECK_NEAR(knob.value(), 1.0f / 3.0f, 1e-6f);
    rig.scene.key(key(Key::Right));
    KEEL_CHECK_NEAR(knob.value(), 2.0f / 3.0f, 1e-6f);
    SemanticTree tree;
    rig.scene.semantics(tree);
    KEEL_REQUIRE(!tree.nodes.empty());
    KEEL_CHECK(tree.nodes[0].role == SemanticRole::Knob);
    KEEL_CHECK(tree.nodes[0].name == "Drive");
    KEEL_CHECK(tree.nodes[0].hasRange);
    KEEL_CHECK(tree.nodes[0].value == "67 %");
}

// Shift is fine control, and pressing or letting go of it in the middle of a drag must not move the
// value. Before 2026-09-24 the factor applied to the whole travel since the press, so a knob dragged
// 80 px up to 75 % fell back to 30 % on a 1 px move with Shift down, and jumped on past the pointer
// when Shift came up. Now the travel before the change keeps the factor it was made with.
KEEL_TEST(ui_widgets_changing_shift_mid_drag_re_anchors_instead_of_jumping) {
    Rig rig;
    Knob& knob = rig.scene.root().emplace<Knob>("Drive");
    rig.scene.layoutIfNeeded();
    const Point start = knob.sceneBounds().center();
    const auto move = [&](float up, bool shift) {
        PointerEvent e = at(PointerKind::Move, {start.x, start.y - up}, PointerButton::None);
        e.modifiers.shift = shift;
        rig.scene.pointer(e);
        return knob.value();
    };
    // 80 px coarse (half the 160 px extent), 1 px fine, then 10 px coarse again.
    knob.setValue(0.25f);
    rig.scene.pointer(at(PointerKind::Down, start));
    const float coarse = move(80.0f, false);
    const float fine = move(81.0f, true);
    const float coarseAgain = move(91.0f, false);
    rig.scene.pointer(at(PointerKind::Up, {start.x, start.y - 91.0f}));
    std::printf("shift mid-drag: %.6f, %.6f, %.6f\n", static_cast<double>(coarse), static_cast<double>(fine), static_cast<double>(coarseAgain));
    KEEL_CHECK_NEAR(coarse, 0.75f, 1e-4f);
    KEEL_CHECK_NEAR(fine, 0.750625f, 1e-4f);        // 0.75 + 1/160 * 0.1
    KEEL_CHECK_NEAR(coarseAgain, 0.813125f, 1e-4f); // 0.750625 + 10/160
    KEEL_CHECK(!knob.gestureActive());

    // Past the end: 200 px up pins the knob at 100 %, and the fine travel back starts from there
    // rather than from a stored-up overshoot the pointer would have to undo first.
    knob.setValue(0.25f);
    rig.scene.pointer(at(PointerKind::Down, start));
    const float pinned = move(200.0f, false);
    const float back = move(184.0f, true);
    rig.scene.pointer(at(PointerKind::Up, {start.x, start.y - 184.0f}));
    std::printf("shift after overshoot: %.6f, %.6f\n", static_cast<double>(pinned), static_cast<double>(back));
    KEEL_CHECK_NEAR(pinned, 1.0f, 1e-6f);
    KEEL_CHECK_NEAR(back, 0.99f, 1e-4f); // 1 - 16/160 * 0.1

    // A slider's press jumps to the pointer and opens the drag there; from then on Shift re-anchors
    // the same way: half the track coarse, 1 px fine, 10 px coarse again.
    Slider& slider = rig.scene.root().emplace<Slider>(false);
    rig.scene.layoutIfNeeded();
    const Rect b = slider.sceneBounds();
    const float left = b.x + Slider::kThumbRadius;
    const float width = b.width - 2.0f * Slider::kThumbRadius;
    const float y = b.center().y;
    const auto slide = [&](float x, bool shift) {
        PointerEvent e = at(PointerKind::Move, {x, y}, PointerButton::None);
        e.modifiers.shift = shift;
        rig.scene.pointer(e);
        return slider.value();
    };
    rig.scene.pointer(at(PointerKind::Down, {left + width * 0.25f, y}));
    const float pressed = slider.value();
    const float slid = slide(left + width * 0.75f, false);
    const float slidFine = slide(left + width * 0.75f + 1.0f, true);
    const float slidAgain = slide(left + width * 0.75f + 11.0f, false);
    rig.scene.pointer(at(PointerKind::Up, {left + width * 0.75f + 11.0f, y}));
    std::printf("slider shift mid-drag (track %.1f px): %.6f, %.6f, %.6f, %.6f\n", static_cast<double>(width), static_cast<double>(pressed),
                static_cast<double>(slid), static_cast<double>(slidFine), static_cast<double>(slidAgain));
    KEEL_CHECK_NEAR(slid, pressed + 0.5f, 1e-4f);
    KEEL_CHECK_NEAR(slidFine, slid + 0.1f / width, 1e-5f);
    KEEL_CHECK_NEAR(slidAgain, slidFine + 10.0f / width, 1e-4f);
    KEEL_CHECK(!slider.gestureActive());
}

// A pointer drag owns the control's edits for as long as it lasts, which perform() already said for
// an assistive technology. A value key or a wheel notch in the middle of a drag used to open and
// close a bracket of its own, and since a bracket cannot nest, its close ended the drag's: every edit
// the drag made after it reached the host outside any gesture, and the release ended nothing.
KEEL_TEST(ui_widgets_a_control_that_leaves_the_scene_while_it_is_held_ends_its_gesture) {
    // Press a knob and hold; while it is held, something rebuilds the page it is on (a program change,
    // a host-automated mode whose listener rebuilds). The Up never comes to a control that is gone, and
    // the scene sends a detached element no Cancel, so the gesture's end never ran and a bound control
    // left its host's touch open until the plug-in was unloaded (found by reading, by two readers,
    // 2026-11-12). The gesture ends when the control leaves the scene, kept or destroyed.
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    Element& page = rig.scene.root().emplace<Element>();
    int begins = 0;
    int ends = 0;
    // Destroyed while held.
    Knob* knob = &page.emplace<Knob>("Drive");
    knob->setOnGestureBegin([&] { ++begins; });
    knob->setOnGestureEnd([&] { ++ends; });
    rig.scene.layoutIfNeeded();
    Point start = knob->sceneBounds().center();
    rig.scene.pointer(at(PointerKind::Down, start));
    rig.scene.pointer(at(PointerKind::Move, {start.x, start.y - 20.0f}, PointerButton::None));
    KEEL_CHECK_EQ(begins, 1);
    KEEL_CHECK_EQ(ends, 0);
    page.clearChildren();
    KEEL_CHECK_EQ(ends, 1);
    rig.scene.pointer(at(PointerKind::Up, {start.x, start.y - 20.0f})); // the release, to nobody
    KEEL_CHECK_EQ(ends, 1);
    // Taken out while held, and kept: it is no longer held, and takes a value again.
    Slider* slider = &page.emplace<Slider>("Level");
    slider->setOnGestureBegin([&] { ++begins; });
    slider->setOnGestureEnd([&] { ++ends; });
    rig.scene.layoutIfNeeded();
    start = slider->sceneBounds().center();
    rig.scene.pointer(at(PointerKind::Down, start));
    KEEL_CHECK_EQ(begins, 2);
    KEEL_CHECK(slider->gestureActive());
    std::unique_ptr<Element> kept = page.remove(*slider);
    KEEL_REQUIRE(kept != nullptr);
    KEEL_CHECK_EQ(ends, 2);
    KEEL_CHECK(!slider->gestureActive());
    rig.scene.pointer(at(PointerKind::Up, start));
    KEEL_CHECK_EQ(ends, 2);
    // A control that is not held ends nothing when it leaves.
    Knob& idle = page.emplace<Knob>("Idle");
    idle.setOnGestureEnd([&] { ++ends; });
    page.clearChildren();
    KEEL_CHECK_EQ(ends, 2);
}

KEEL_TEST(ui_widgets_keys_and_wheel_leave_a_pointer_drag_s_gesture_alone) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    std::vector<std::string> log;
    const auto watch = [&log](RangeControl& control) {
        control.setOnGestureBegin([&log] { log.push_back("begin"); });
        control.setOnGestureEnd([&log] { log.push_back("end"); });
        control.setOnChange([&log](float v) { log.push_back("v=" + std::to_string(static_cast<int>(std::lround(v * 100.0f)))); });
    };
    const auto joined = [&log] {
        std::string s;
        for (const std::string& entry : log) {
            s += (s.empty() ? "" : " ") + entry;
        }
        return s;
    };
    // One bracket, opened first and closed last, with nothing after it.
    const auto oneBracket = [&log] {
        const auto begins = std::count(log.begin(), log.end(), std::string("begin"));
        const auto ends = std::count(log.begin(), log.end(), std::string("end"));
        return begins == 1 && ends == 1 && log.front() == "begin" && log.back() == "end";
    };
    enum class Interruption { Up, Delete, Wheel };
    const auto interrupt = [&rig](Interruption what, Point where) {
        if (what == Interruption::Wheel) {
            PointerEvent wheel = at(PointerKind::Wheel, where, PointerButton::None);
            wheel.wheelY = 1.0f;
            rig.scene.pointer(wheel);
        } else {
            rig.scene.key(key(what == Interruption::Up ? Key::Up : Key::Delete));
        }
    };

    Knob& knob = rig.scene.root().emplace<Knob>("Drive");
    watch(knob);
    knob.setDefaultValue(0.25f);
    rig.scene.layoutIfNeeded();
    const Point start = knob.sceneBounds().center();
    for (Interruption what : {Interruption::Up, Interruption::Delete, Interruption::Wheel}) {
        knob.setValue(0.25f);
        log.clear();
        rig.scene.pointer(at(PointerKind::Down, start)); // focuses the knob, so keys reach it
        KEEL_REQUIRE(rig.scene.focused() == &knob);
        rig.scene.pointer(at(PointerKind::Move, {start.x, start.y - 40.0f}, PointerButton::None));
        interrupt(what, {start.x, start.y - 40.0f});
        KEEL_CHECK(knob.gestureActive()); // the drag's bracket is still open
        KEEL_CHECK_NEAR(knob.value(), 0.5f, 1e-4f);
        // Tab is not a value key: it still bubbles to the scene mid-drag.
        KEEL_CHECK(!knob.onKey(key(Key::Tab)));
        KEEL_CHECK(knob.gestureActive());
        rig.scene.pointer(at(PointerKind::Move, {start.x, start.y - 80.0f}, PointerButton::None));
        rig.scene.pointer(at(PointerKind::Up, {start.x, start.y - 80.0f}));
        KEEL_CHECK(!knob.gestureActive());
        std::printf("knob, interrupted by %d: %s\n", static_cast<int>(what), joined().c_str());
        KEEL_CHECK(joined() == "begin v=50 v=75 end");
    }
    // With no drag, the same key and wheel still edit, each in a bracket of its own.
    knob.setValue(0.25f);
    log.clear();
    rig.scene.key(key(Key::Up));
    interrupt(Interruption::Wheel, start);
    KEEL_CHECK(joined() == "begin v=26 end begin v=27 end");

    // A slider presses differently (it jumps to the pointer and opens the bracket there), so it is
    // checked on its own.
    Slider& slider = rig.scene.root().emplace<Slider>(false);
    watch(slider);
    rig.scene.layoutIfNeeded();
    const Rect b = slider.sceneBounds();
    const float left = b.x + Slider::kThumbRadius;
    const float width = b.width - 2.0f * Slider::kThumbRadius;
    for (Interruption what : {Interruption::Up, Interruption::Delete, Interruption::Wheel}) {
        slider.setValue(0.0f);
        log.clear();
        const Point press{left + width * 0.25f, b.center().y};
        rig.scene.pointer(at(PointerKind::Down, press));
        KEEL_REQUIRE(rig.scene.focused() == &slider);
        rig.scene.pointer(at(PointerKind::Move, {press.x + width * 0.25f, press.y}, PointerButton::None));
        interrupt(what, press);
        KEEL_CHECK(slider.gestureActive());
        rig.scene.pointer(at(PointerKind::Move, {press.x + width * 0.5f, press.y}, PointerButton::None));
        rig.scene.pointer(at(PointerKind::Up, {press.x + width * 0.5f, press.y}));
        KEEL_CHECK(!slider.gestureActive());
        std::printf("slider, interrupted by %d: %s\n", static_cast<int>(what), joined().c_str());
        KEEL_CHECK(oneBracket());
        KEEL_CHECK_NEAR(slider.value(), 0.75f, 0.01f);
    }
}

// A stepped control (every Discrete, Enum and Bool parameter the binder attaches) moves at least one
// position per wheel notch and per Page key. Before 2026-09-24 the wheel added the default step of
// 1/100 and snapping rounded it straight back, so a notch moved nothing on anything with up to 50
// positions, and Page (ten steps) moved nothing on 2 to 6 positions.
KEEL_TEST(ui_widgets_stepped_controls_move_a_position_per_notch_and_page) {
    Rig rig;
    Knob& knob = rig.scene.root().emplace<Knob>("Mode");
    int begins = 0;
    int ends = 0;
    knob.setOnGestureBegin([&begins] { ++begins; });
    knob.setOnGestureEnd([&ends] { ++ends; });
    rig.scene.layoutIfNeeded();
    rig.scene.setFocus(&knob);
    const Point centre = knob.sceneBounds().center();
    const auto notch = [&](float y, bool shift = false) {
        PointerEvent e = at(PointerKind::Wheel, centre, PointerButton::None);
        e.wheelY = y;
        e.modifiers.shift = shift;
        rig.scene.pointer(e);
    };
    const auto position = [&knob] { return static_cast<int>(std::lround(knob.value() * static_cast<float>(knob.steps() - 1))); };
    const auto place = [&knob](int p) { knob.setValue(static_cast<float>(p) / static_cast<float>(knob.steps() - 1)); };

    struct Case {
        std::uint32_t steps;
        int page; ///< positions one Page key moves
    };
    for (const Case c : {Case{2, 1}, Case{3, 1}, Case{5, 1}, Case{6, 1}, Case{11, 1}, Case{50, 5}}) {
        knob.setSteps(c.steps);
        place(0);
        rig.scene.key(key(Key::PageUp));
        const int paged = position();
        rig.scene.key(key(Key::PageDown));
        const int pagedBack = position();
        notch(1.0f);
        const int notched = position();
        notch(-1.0f);
        const int notchedBack = position();
        const int bracketsBefore = begins;
        notch(0.5f);
        const int half = position();
        const bool halfBracketed = begins != bracketsBefore || ends != bracketsBefore;
        notch(0.5f);
        const int twoHalves = position();
        notch(1.0f, true); // Shift has no effect: one position still
        const int shifted = position();
        std::printf("%u positions: page %d back %d, notch %d back %d, half %d, two halves %d, shift %d\n", c.steps, paged, pagedBack,
                    notched, notchedBack, half, twoHalves, shifted);
        KEEL_CHECK_EQ(paged, c.page);
        KEEL_CHECK_EQ(pagedBack, 0);
        KEEL_CHECK_EQ(notched, 1);
        KEEL_CHECK_EQ(notchedBack, 0);
        KEEL_CHECK_EQ(half, 0);
        KEEL_CHECK(!halfBracketed); // nothing moved, so no empty touch and release for the host
        KEEL_CHECK_EQ(twoHalves, 1);
        KEEL_CHECK_EQ(shifted, std::min(2, static_cast<int>(c.steps) - 1));
        KEEL_CHECK_EQ(begins, ends);
    }
    // Six positions from every starting point: 0.1 * 5 sits on the rounding edge, and before the
    // change float error decided per position whether Page moved at all.
    knob.setSteps(6);
    for (int from = 0; from < 5; ++from) {
        place(from);
        rig.scene.key(key(Key::PageUp));
        KEEL_CHECK_EQ(position(), from + 1);
        rig.scene.key(key(Key::PageDown));
        KEEL_CHECK_EQ(position(), from);
    }
    // At the end nothing moves and nothing is bracketed.
    place(5);
    const int before = begins;
    notch(1.0f);
    rig.scene.key(key(Key::PageUp));
    KEEL_CHECK_EQ(position(), 5);
    KEEL_CHECK_EQ(begins, before);

    // The fraction of a notch is dropped when the wheel turns the other way ...
    knob.setSteps(11);
    place(5);
    notch(0.5f);
    notch(-0.5f);
    KEEL_CHECK_EQ(position(), 5);
    notch(-0.5f);
    KEEL_CHECK_EQ(position(), 4);
    // ... and when anything else moves the value.
    place(5);
    notch(0.5f);
    rig.scene.key(key(Key::Up));
    KEEL_CHECK_EQ(position(), 6);
    notch(0.5f);
    KEEL_CHECK_EQ(position(), 6);
    notch(0.5f);
    KEEL_CHECK_EQ(position(), 7);
    // ... and when the value is set to another position or the step count is set again. A value set
    // to where it already stands (a host echoing the edit back) keeps the fraction.
    place(5);
    notch(0.5f);
    place(3);
    notch(0.5f);
    const int afterSetValue = position();
    knob.setSteps(11);
    notch(0.5f);
    const int afterSetSteps = position();
    place(3);
    notch(0.5f);
    const int afterEcho = position();
    std::printf("half notches after setValue %d, after setSteps %d, after an echo %d\n", afterSetValue, afterSetSteps, afterEcho);
    KEEL_CHECK_EQ(afterSetValue, 3);
    KEEL_CHECK_EQ(afterSetSteps, 3);
    KEEL_CHECK_EQ(afterEcho, 4);

    // A notch is worth as many whole positions as the step says: at the default step (1/100), 1024
    // positions move round(0.01 * 1023) = 10 per notch, and Shift changes nothing (a notch scaled by
    // Shift's 0.1 would move one).
    knob.setSteps(1024);
    place(100);
    notch(1.0f);
    const int many = position();
    notch(1.0f, true);
    const int manyShifted = position();
    notch(-1.0f);
    const int manyBack = position();
    std::printf("1024 positions at the default step, from 100: notch %d, with Shift %d, back %d\n", many, manyShifted, manyBack);
    KEEL_CHECK_EQ(many, 110);
    KEEL_CHECK_EQ(manyShifted, 120);
    KEEL_CHECK_EQ(manyBack, 110);

    // A continuous control at its end moves nothing and brackets nothing either.
    knob.setSteps(0);
    knob.setValue(1.0f);
    const int atEnd = begins;
    notch(1.0f);
    rig.scene.key(key(Key::Up));
    rig.scene.key(key(Key::PageUp));
    rig.scene.key(key(Key::End));
    std::printf("continuous at 1: value %.6f, brackets opened %d\n", static_cast<double>(knob.value()), begins - atEnd);
    KEEL_CHECK_NEAR(knob.value(), 1.0f, 1e-6f);
    KEEL_CHECK_EQ(begins, atEnd);
    KEEL_CHECK_EQ(ends, begins);

    // Shaped like High Wired Nerves' seed knob: 1024 positions with a step of one position, whose
    // tooltip promises "Page keys for ten". Ten steps are ten positions, from position 2 to 12, and a
    // notch is one.
    knob.setSteps(1024);
    knob.setStep(1.0f / 1023.0f);
    place(2);
    rig.scene.key(key(Key::PageUp));
    const int seedPaged = position();
    place(2);
    notch(1.0f);
    const int seedNotched = position();
    std::printf("seed-shaped, from 2: page %d, notch %d\n", seedPaged, seedNotched);
    KEEL_CHECK_EQ(seedPaged, 12);
    KEEL_CHECK_EQ(seedNotched, 3);
}

KEEL_TEST(ui_widgets_slider_jumps_and_drags) {
    Rig rig;
    Slider& slider = rig.scene.root().emplace<Slider>(false);
    rig.scene.layoutIfNeeded();
    const Rect b = slider.sceneBounds();
    // A press at three quarters of the track jumps there.
    const float trackLeft = b.x + Slider::kThumbRadius;
    const float trackWidth = b.width - 2.0f * Slider::kThumbRadius;
    const Point press{trackLeft + trackWidth * 0.75f, b.center().y};
    rig.scene.pointer(at(PointerKind::Down, press));
    KEEL_CHECK_NEAR(slider.value(), 0.75f, 0.01f);
    rig.scene.pointer(at(PointerKind::Move, {press.x - trackWidth * 0.5f, press.y}, PointerButton::None));
    KEEL_CHECK_NEAR(slider.value(), 0.25f, 0.01f);
    rig.scene.pointer(at(PointerKind::Up, {press.x - trackWidth * 0.5f, press.y}));
    KEEL_CHECK(!slider.gestureActive());
    Slider& vertical = rig.scene.root().emplace<Slider>(true);
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(vertical.bounds().height > vertical.bounds().width);
    const Rect v = vertical.sceneBounds();
    rig.scene.pointer(at(PointerKind::Down, {v.center().x, v.y + Slider::kThumbRadius}));
    KEEL_CHECK_NEAR(vertical.value(), 1.0f, 0.01f);
    rig.scene.pointer(at(PointerKind::Up, {v.center().x, v.y + Slider::kThumbRadius}));
}

KEEL_TEST(ui_widgets_meter_ballistics) {
    Rig rig;
    Meter& meter = rig.scene.root().emplace<Meter>(2);
    meter.setBallistics(40.0f, 1.0f);
    rig.scene.layoutIfNeeded();
    static_cast<void>(rig.scene.frame(0.0));
    // Frames of 50 ms, as a window running at 20 Hz or better delivers them. This test used to step
    // half a second at a time, which measured the same 40 dB/s and hid the defect beside it: a frame
    // step that large only happens when the scene has NOT been painted for half a second, which is
    // the case Scene::kMaxFrameStep now refuses to treat as animation time
    // (ui_widgets_meter_survives_a_gap_with_no_frames). Same assertions, same times, same decay rate.
    double clock = 0.0;
    const auto advanceTo = [&](double target) {
        while (clock + 1e-9 < target) {
            clock = std::min(clock + 0.05, target);
            static_cast<void>(rig.scene.frame(clock));
        }
    };
    const float levels[2] = {1.0f, 0.1f};
    meter.setLevels(levels);
    KEEL_CHECK_NEAR(meter.displayedDb(0), 0.0f, 1e-4f);
    KEEL_CHECK_NEAR(meter.displayedDb(1), -20.0f, 1e-3f);
    KEEL_CHECK(rig.scene.animating());
    advanceTo(0.5);
    KEEL_CHECK_NEAR(meter.displayedDb(0), -20.0f, 1e-3f); // 40 dB/s decay
    KEEL_CHECK_NEAR(meter.peakDb(0), 0.0f, 1e-4f);         // held
    advanceTo(1.0);
    KEEL_CHECK_NEAR(meter.displayedDb(0), -40.0f, 1e-3f);
    KEEL_CHECK_NEAR(meter.peakDb(0), 0.0f, 1e-4f); // the hold lasts 1 s from the last peak
    advanceTo(1.5);
    KEEL_CHECK_NEAR(meter.peakDb(0), -20.0f, 1e-3f); // falling now
    advanceTo(6.0);
    KEEL_CHECK_NEAR(meter.displayedDb(0), -60.0f, 1e-3f);
    KEEL_CHECK(!rig.scene.animating());
    SemanticTree tree;
    rig.scene.semantics(tree);
    KEEL_REQUIRE(!tree.nodes.empty());
    KEEL_CHECK(tree.nodes[0].role == SemanticRole::Meter);
}

// A host's window is not repainted on a schedule of its own: a scene with nothing animating gets no
// frames at all, and an embedded editor's paints can be throttled or coalesced by the host around
// its own compositing. The scene's `dt` is the time since the last FRAME, so the first frame after
// such a gap once charged every animating element for the whole of it - and a meter fed after
// silence decayed by 40 dB per second of a gap it had not been animating through, arriving at its
// floor before it was ever drawn. Reported from a real host as an output meter that "goes in and out
// and does not display well", reproduced here, and the reason Scene::frame clamps its step.
KEEL_TEST(ui_widgets_meter_survives_a_gap_with_no_frames) {
    Rig rig;
    Meter& meter = rig.scene.root().emplace<Meter>(1);
    meter.setBallistics(40.0f, 1.0f);
    rig.scene.layoutIfNeeded();
    static_cast<void>(rig.scene.frame(0.0));

    // Play, then stop: the meter decays to its floor and stops animating, so the window stops
    // painting and the scene stops being framed.
    const float loud[1] = {1.0f};
    meter.setLevels(loud);
    for (double t = 0.05; t < 4.0; t += 0.05) {
        static_cast<void>(rig.scene.frame(t));
    }
    KEEL_CHECK(!rig.scene.animating());
    KEEL_CHECK_NEAR(meter.displayedDb(0), -60.0f, 1e-3f);

    // Four seconds of silence with no frames at all, then audio again. The level arrives on the
    // editor's own 33 ms timer, which runs whether or not anything is painting.
    meter.setLevels(loud);
    KEEL_CHECK_NEAR(meter.displayedDb(0), 0.0f, 1e-4f);
    KEEL_CHECK(rig.scene.animating());

    // The first frame after the gap. Before the clamp this decayed 4 s x 40 dB/s = 160 dB and the
    // meter painted its floor: the level that had just arrived was gone before it was seen.
    static_cast<void>(rig.scene.frame(8.0));
    KEEL_CHECK(meter.displayedDb(0) > -10.0f);
    // And it is still falling at the declared rate once frames resume normally.
    static_cast<void>(rig.scene.frame(8.05));
    static_cast<void>(rig.scene.frame(8.10));
    KEEL_CHECK(meter.displayedDb(0) < -1.0f);
}

KEEL_TEST(ui_widgets_text_field_edits_selects_and_submits) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    TextField& field = rig.scene.root().emplace<TextField>("Warm pad");
    field.setPlaceholder("Name");
    std::vector<std::string> changes;
    std::string submitted;
    int cancels = 0;
    field.setOnChange([&](std::string_view t) { changes.emplace_back(t); });
    field.setOnSubmit([&](std::string_view t) { submitted = std::string(t); });
    field.setOnCancel([&] { ++cancels; });
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(field.bounds().width >= 160.0f);
    KEEL_CHECK(field.bounds().height >= 24.0f);
    KEEL_CHECK_EQ(field.caret(), std::size_t{8});

    // Typing appends at the caret; Home, word jumps, Shift selection and Backspace edit.
    rig.scene.setFocus(&field);
    KEEL_CHECK(field.focused());
    KEEL_CHECK(rig.scene.animating()); // the caret blinks while focused
    rig.scene.key(typed("!"));
    KEEL_CHECK(field.text() == "Warm pad!");
    rig.scene.key(key(Key::Home));
    KEEL_CHECK_EQ(field.caret(), std::size_t{0});
    rig.scene.key(shortcut(Key::Right));
    KEEL_CHECK_EQ(field.caret(), std::size_t{5}); // past "Warm "
    rig.scene.key(key(Key::End, true));           // Shift+End selects the rest
    KEEL_CHECK(field.selectedText() == "pad!");
    rig.scene.key(key(Key::Backspace));
    KEEL_CHECK(field.text() == "Warm ");
    KEEL_CHECK_EQ(field.caret(), std::size_t{5});
    rig.scene.key(shortcut(Key::Backspace)); // deletes the word before the caret
    KEEL_CHECK(field.text().empty());
    KEEL_REQUIRE_EQ(changes.size(), std::size_t{3});
    KEEL_CHECK(changes[2].empty());

    // Copy, paste, select all and cut go through the scene's clipboard (no host: the scene's copy).
    field.setText("alpha beta");
    KEEL_CHECK_EQ(changes.size(), std::size_t{3}); // programmatic: no callback
    field.selectWord(7);
    KEEL_CHECK(field.selectedText() == "beta");
    rig.scene.key(shortcut(Key::C));
    KEEL_CHECK(rig.scene.clipboardText() == "beta");
    rig.scene.key(key(Key::Home));
    rig.scene.key(shortcut(Key::V));
    KEEL_CHECK(field.text() == "betaalpha beta");
    rig.scene.key(shortcut(Key::A));
    KEEL_CHECK(field.selectedText() == "betaalpha beta");
    rig.scene.key(shortcut(Key::X));
    KEEL_CHECK(field.text().empty());
    KEEL_CHECK(rig.scene.clipboardText() == "betaalpha beta");

    // Code points stay whole; the length limit counts code points; line breaks never enter.
    field.insertText("caf\xc3\xa9");
    KEEL_CHECK_EQ(field.text().size(), std::size_t{5});
    rig.scene.key(key(Key::Backspace));
    KEEL_CHECK(field.text() == "caf");
    field.setMaxLength(4);
    field.insertText("eteria");
    KEEL_CHECK(field.text() == "cafe");
    field.setMaxLength(0);
    const std::size_t before = changes.size();
    field.insertText("\r\n");
    KEEL_CHECK(field.text() == "cafe");
    KEEL_CHECK_EQ(changes.size(), before);

    // Enter submits; Escape reverts to the text at focus time (or the last submit) and cancels;
    // with nothing to revert it is left to the ancestors.
    rig.scene.key(key(Key::Enter));
    KEEL_CHECK(submitted == "cafe");
    field.insertText("s");
    rig.scene.key(key(Key::Escape));
    KEEL_CHECK(field.text() == "cafe");
    KEEL_CHECK_EQ(cancels, 1);
    KEEL_CHECK_FALSE(field.onKey(key(Key::Escape)));
    KEEL_CHECK(field.onKey(key(Key::Home)));

    // The pointer places the caret, a drag selects, a double click selects the word.
    field.setText("one two");
    rig.scene.layoutIfNeeded();
    const Rect b = field.sceneBounds();
    const float x0 = b.x + 8.0f; // the text origin
    const float y = b.center().y;
    rig.scene.pointer(at(PointerKind::Down, {x0 + field.offsetToX(4) + 1.0f, y}));
    KEEL_CHECK_EQ(field.caret(), std::size_t{4});
    rig.scene.pointer(at(PointerKind::Move, {x0 + field.offsetToX(7) + 5.0f, y}, PointerButton::None));
    KEEL_CHECK(field.selectedText() == "two");
    rig.scene.pointer(at(PointerKind::Up, {x0 + field.offsetToX(7) + 5.0f, y}));
    PointerEvent dbl = at(PointerKind::Down, {x0 + field.offsetToX(1), y});
    dbl.clickCount = 2;
    rig.scene.pointer(dbl);
    rig.scene.pointer(at(PointerKind::Up, dbl.scenePosition));
    KEEL_CHECK(field.selectedText() == "one");
    KEEL_CHECK(rig.scene.cursor() == Cursor::IBeam);

    // Semantics carry the placeholder as the name and the text as the value; an empty field paints
    // its placeholder.
    SemanticTree tree;
    rig.scene.semantics(tree);
    KEEL_REQUIRE(!tree.nodes.empty());
    KEEL_CHECK(tree.nodes[0].role == SemanticRole::TextField);
    KEEL_CHECK(tree.nodes[0].name == "Name");
    KEEL_CHECK(tree.nodes[0].value == "one two");
    field.setText("");
    DisplayList list;
    static_cast<void>(rig.scene.paint(list));
    bool glyphs = false;
    for (const Command& c : list.commands()) {
        glyphs = glyphs || c.kind == CommandKind::DrawGlyphs;
    }
    KEEL_CHECK(glyphs);
}

KEEL_TEST(ui_widgets_text_entry_takes_altgr_characters_and_keeps_its_shortcuts_for_control_alone) {
    // Windows reports AltGr as Control with Alt. The fields refused any text that came with either, and
    // took Control+A, C, X and V whatever else was held: on a German layout @ and the braces could not
    // be typed, and on a Polish one AltGr+A selected everything instead of typing a letter (found by
    // reading, 2026-11-11). Text with both is text; a shortcut is Control without Alt.
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    auto altGr = [](KeyEvent e) {
        e.modifiers.control = true;
        e.modifiers.command = true;
        e.modifiers.alt = true;
        return e;
    };
    auto withControl = [](KeyEvent e) {
        e.modifiers.control = true;
        e.modifiers.command = true;
        return e;
    };
    auto withAlt = [](KeyEvent e) {
        e.modifiers.alt = true;
        return e;
    };

    TextField& field = rig.scene.root().emplace<TextField>("ab");
    rig.scene.layoutIfNeeded();
    rig.scene.setFocus(&field);
    rig.scene.key(altGr(typed("@")));
    KEEL_CHECK(field.text() == "ab@");
    rig.scene.key(altGr(typed("\xc4\x85"))); // a with ogonek, AltGr+A on the Polish layout
    KEEL_CHECK(field.text() == "ab@\xc4\x85");
    // The key-down that precedes that character is not Select All, Copy, Cut or Paste.
    rig.scene.setClipboardText("clip");
    for (const Key k : {Key::A, Key::C, Key::X, Key::V}) {
        rig.scene.key(altGr(key(k)));
    }
    KEEL_CHECK(field.selectedText().empty());
    KEEL_CHECK(field.text() == "ab@\xc4\x85");
    KEEL_CHECK(rig.scene.clipboardText() == "clip");
    // A chord is still a chord: its text is not typed, and Control alone is still the shortcut.
    rig.scene.key(withControl(typed("q")));
    rig.scene.key(withAlt(typed("q")));
    KEEL_CHECK(field.text() == "ab@\xc4\x85");
    rig.scene.key(shortcut(Key::A));
    KEEL_CHECK(field.selectedText() == "ab@\xc4\x85");

    TextArea& area = rig.scene.root().emplace<TextArea>("cd");
    rig.scene.layoutIfNeeded();
    rig.scene.setFocus(&area);
    rig.scene.key(key(Key::End));
    rig.scene.key(altGr(typed("{")));
    KEEL_CHECK(area.text() == "cd{");
    for (const Key k : {Key::A, Key::C, Key::X, Key::V}) {
        rig.scene.key(altGr(key(k)));
    }
    KEEL_CHECK(area.text() == "cd{");
    KEEL_CHECK(rig.scene.clipboardText() == "clip");
    rig.scene.key(withControl(typed("q")));
    rig.scene.key(withAlt(typed("q")));
    KEEL_CHECK(area.text() == "cd{");
    rig.scene.key(shortcut(Key::A));
    rig.scene.key(shortcut(Key::X));
    KEEL_CHECK(area.text().empty());
    KEEL_CHECK(rig.scene.clipboardText() == "cd{");
}

KEEL_TEST(ui_widgets_list_view_selects_scrolls_and_activates) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    ListView& list = rig.scene.root().emplace<ListView>();
    list.setId("presets");
    list.setRowHeight(20.0f);
    list.layoutStyle().height = 100.0f; // five rows visible
    std::vector<ListRow> rows;
    rows.push_back(ListRow{"Factory", std::string(), true});
    for (const char* name : {"Init", "Pluck", "Pad"}) {
        rows.push_back(ListRow{name, "Factory", false});
    }
    rows.push_back(ListRow{"User", std::string(), true});
    for (const char* name : {"Bass", "Bell", "Choir", "Drone", "Ether"}) {
        rows.push_back(ListRow{name, std::string(), false});
    }
    list.setRows(rows); // ten rows: 200 px of content
    std::vector<std::optional<std::size_t>> selections;
    std::vector<std::size_t> activations;
    list.setOnSelect([&](std::optional<std::size_t> s) { selections.push_back(s); });
    list.setOnActivate([&](std::size_t i) { activations.push_back(i); });
    rig.scene.layoutIfNeeded();
    KEEL_CHECK_NEAR(list.bounds().height, 100.0f, 1e-3f);
    KEEL_CHECK(list.scrollable());
    KEEL_CHECK_FALSE(list.selected().has_value());

    // Headers are never selected; arrows skip them; the selection scrolls into view.
    list.setSelected(0);
    KEEL_CHECK_FALSE(list.selected().has_value());
    rig.scene.setFocus(&list);
    rig.scene.key(key(Key::Down));
    KEEL_REQUIRE(list.selected().has_value());
    KEEL_CHECK_EQ(*list.selected(), std::size_t{1});
    rig.scene.key(key(Key::Down));
    rig.scene.key(key(Key::Down));
    rig.scene.key(key(Key::Down)); // over the "User" header
    KEEL_CHECK_EQ(*list.selected(), std::size_t{5});
    KEEL_CHECK_NEAR(list.scrollOffset(), 20.0f, 1e-3f);
    rig.scene.key(key(Key::End));
    KEEL_CHECK_EQ(*list.selected(), std::size_t{9});
    KEEL_CHECK_NEAR(list.scrollOffset(), 100.0f, 1e-3f);
    rig.scene.key(key(Key::Home));
    KEEL_CHECK_EQ(*list.selected(), std::size_t{1});
    KEEL_CHECK_NEAR(list.scrollOffset(), 20.0f, 1e-3f);
    rig.scene.key(key(Key::PageDown)); // four selectable rows down
    KEEL_CHECK_EQ(*list.selected(), std::size_t{6});
    KEEL_CHECK_EQ(selections.size(), std::size_t{7});
    rig.scene.key(key(Key::D)); // type-ahead
    KEEL_CHECK_EQ(*list.selected(), std::size_t{8});
    rig.scene.key(key(Key::Enter));
    KEEL_REQUIRE_EQ(activations.size(), std::size_t{1});
    KEEL_CHECK_EQ(activations[0], std::size_t{8});

    // A click selects the row under it, a double click activates, a header click changes nothing,
    // the wheel scrolls and hover follows the rows.
    list.setScrollOffset(0.0f);
    const Rect b = list.sceneBounds();
    const Point onPluck{b.x + 40.0f, b.y + 50.0f};
    rig.scene.pointer(at(PointerKind::Down, onPluck));
    rig.scene.pointer(at(PointerKind::Up, onPluck));
    KEEL_CHECK_EQ(*list.selected(), std::size_t{2});
    PointerEvent dbl = at(PointerKind::Down, onPluck);
    dbl.clickCount = 2;
    rig.scene.pointer(dbl);
    rig.scene.pointer(at(PointerKind::Up, onPluck));
    KEEL_CHECK_EQ(activations.size(), std::size_t{2});
    const Point onHeader{b.x + 40.0f, b.y + 10.0f};
    rig.scene.pointer(at(PointerKind::Down, onHeader));
    rig.scene.pointer(at(PointerKind::Up, onHeader));
    KEEL_CHECK_EQ(*list.selected(), std::size_t{2});
    PointerEvent wheel = at(PointerKind::Wheel, onPluck, PointerButton::None);
    wheel.wheelY = -1.0f; // towards the user: down the list
    rig.scene.pointer(wheel);
    KEEL_CHECK_NEAR(list.scrollOffset(), 60.0f, 1e-3f);
    KEEL_CHECK(list.rowAt({40.0f, 10.0f}) == std::optional<std::size_t>{3});
    rig.scene.pointer(at(PointerKind::Move, onPluck, PointerButton::None));
    KEEL_CHECK(list.hoveredRow() == std::optional<std::size_t>{5});

    // Dragging the scrollbar thumb: 24 px of the 48 px range is half the scroll.
    list.setScrollOffset(0.0f);
    const Point onThumb{b.right() - 5.0f, b.y + 10.0f};
    rig.scene.pointer(at(PointerKind::Down, onThumb));
    rig.scene.pointer(at(PointerKind::Move, {onThumb.x, onThumb.y + 24.0f}, PointerButton::None));
    KEEL_CHECK_NEAR(list.scrollOffset(), 50.0f, 1e-3f);
    rig.scene.pointer(at(PointerKind::Up, {onThumb.x, onThumb.y + 24.0f}));

    // New rows keep a selection that still names a selectable row; semantics carry the value.
    list.setSelected(5);
    rows.resize(6);
    list.setRows(rows);
    KEEL_CHECK(list.selected() == std::optional<std::size_t>{5});
    rows.resize(4);
    list.setRows(rows);
    KEEL_CHECK_FALSE(list.selected().has_value());
    list.setSelected(3);
    SemanticTree tree;
    rig.scene.semantics(tree);
    KEEL_REQUIRE(!tree.nodes.empty());
    KEEL_CHECK(tree.nodes[0].role == SemanticRole::List);
    // The list's id is a developer's lookup key, not something to read aloud: a list is named by
    // whoever placed it, and is nameless until they do.
    KEEL_CHECK(tree.nodes[0].name.empty());
    list.setAccessibleName("Presets");
    rig.scene.semantics(tree);
    KEEL_REQUIRE(!tree.nodes.empty());
    KEEL_CHECK(tree.nodes[0].name == "Presets");
    KEEL_CHECK(tree.nodes[0].value == "Pad");
    DisplayList painted;
    static_cast<void>(rig.scene.paint(painted));
    bool glyphs = false;
    for (const Command& c : painted.commands()) {
        glyphs = glyphs || c.kind == CommandKind::DrawGlyphs;
    }
    KEEL_CHECK(glyphs);
}

KEEL_TEST(ui_widgets_sheet_covers_and_closes) {
    // A sheet covers its parent's whole box once open, centres its panel, swallows presses beside the
    // panel (closing on one), closes on Escape, reports each close once, and takes the focus when
    // it opens so Escape reaches it.
    Rig rig;
    rig.scene.root().layoutStyle().padding = Edges::uniform(10.0f);
    Button& below = rig.scene.root().emplace<Button>("Below");
    int clicks = 0;
    below.setOnClick([&clicks] { ++clicks; });
    Sheet& sheet = rig.scene.root().emplace<Sheet>();
    int closes = 0;
    sheet.setOnClose([&closes] { ++closes; });
    sheet.setContentSize({200.0f, 100.0f});
    Label& inside = sheet.content().emplace<Label>("Inside");
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(!sheet.isOpen());
    // Hidden: the button below is reachable.
    const Point onButton = below.sceneBounds().center();
    rig.scene.pointer(at(PointerKind::Down, onButton));
    rig.scene.pointer(at(PointerKind::Up, onButton));
    KEEL_CHECK_EQ(clicks, 1);
    // Open: the scrim is the root's whole box, the panel centred with the asked size.
    rig.scene.setFocus(&below);
    sheet.open();
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(sheet.isOpen());
    KEEL_CHECK(rig.scene.focused() == &sheet);
    const Rect scrim = sheet.sceneBounds();
    KEEL_CHECK_NEAR(scrim.x, 0.0f, 1e-3f);
    KEEL_CHECK_NEAR(scrim.y, 0.0f, 1e-3f);
    KEEL_CHECK_NEAR(scrim.width, 400.0f, 1e-3f);
    KEEL_CHECK_NEAR(scrim.height, 300.0f, 1e-3f);
    const Rect panel = sheet.content().sceneBounds();
    KEEL_CHECK_NEAR(panel.width, 200.0f, 1e-3f);
    KEEL_CHECK_NEAR(panel.height, 100.0f, 1e-3f);
    KEEL_CHECK_NEAR(panel.center().x, 200.0f, 1e-3f);
    KEEL_CHECK_NEAR(panel.center().y, 150.0f, 1e-3f);
    KEEL_CHECK(panel.contains(inside.sceneBounds().center()));
    // A press inside the panel keeps it open; one beside it closes; the button below never hears.
    rig.scene.pointer(at(PointerKind::Down, panel.center()));
    rig.scene.pointer(at(PointerKind::Up, panel.center()));
    KEEL_CHECK(sheet.isOpen());
    rig.scene.pointer(at(PointerKind::Down, onButton));
    rig.scene.pointer(at(PointerKind::Up, onButton));
    KEEL_CHECK(!sheet.isOpen());
    KEEL_CHECK_EQ(clicks, 1);
    KEEL_CHECK_EQ(closes, 1);
    // Escape closes an open sheet from the focus inside it; a closed sheet ignores close().
    sheet.open();
    rig.scene.key(key(Key::Escape));
    KEEL_CHECK(!sheet.isOpen());
    KEEL_CHECK_EQ(closes, 2);
    sheet.close();
    KEEL_CHECK_EQ(closes, 2);
    // A sheet that is too large for its parent shrinks to the box minus the margins.
    sheet.setContentSize({900.0f, 900.0f});
    sheet.open();
    rig.scene.layoutIfNeeded();
    KEEL_CHECK_NEAR(sheet.content().bounds().width, 400.0f - 2.0f * Sheet::kMargin, 1e-3f);
    KEEL_CHECK_NEAR(sheet.content().bounds().height, 300.0f - 2.0f * Sheet::kMargin, 1e-3f);
    SemanticTree tree;
    rig.scene.semantics(tree);
    bool named = false;
    for (const SemanticNode& node : tree.nodes) {
        named = named || node.name == "Sheet";
    }
    KEEL_CHECK(named);
}

KEEL_TEST(ui_widgets_popup_drops_from_its_anchor_and_closes) {
    // A popup covers its parent while open, drops its panel below the anchor (above it when there is
    // no room, inside the box at the right edge), takes the presses beside the panel (one closes
    // it and what is under it never hears), closes on Escape, and reports each close once; a sheet
    // is a popup with a scrim, centred.
    Rig rig;
    rig.scene.root().layoutStyle().padding = Edges::uniform(10.0f);
    Button& below = rig.scene.root().emplace<Button>("Below");
    int clicks = 0;
    below.setOnClick([&clicks] { ++clicks; });
    Popup& popup = rig.scene.root().emplace<Popup>();
    int closes = 0;
    popup.setOnClose([&closes] { ++closes; });
    popup.setContentSize({120.0f, 60.0f});
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(!popup.isOpen());
    KEEL_CHECK(!popup.scrim());
    const Rect anchor = below.sceneBounds();
    popup.setAnchor(anchor);
    popup.open();
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(popup.isOpen());
    KEEL_CHECK(rig.scene.focused() == &popup);
    KEEL_CHECK_NEAR(popup.sceneBounds().width, 400.0f, 1e-3f);
    const Rect panel = popup.content().sceneBounds();
    KEEL_CHECK_NEAR(panel.x, anchor.x, 1e-3f);
    KEEL_CHECK_NEAR(panel.y, anchor.bottom() + Popup::kGap, 1e-3f);
    KEEL_CHECK_NEAR(panel.width, 120.0f, 1e-3f);
    KEEL_CHECK_NEAR(panel.height, 60.0f, 1e-3f);
    // A press on the button under the transparent popup closes the popup and clicks nothing.
    rig.scene.pointer(at(PointerKind::Down, anchor.center()));
    rig.scene.pointer(at(PointerKind::Up, anchor.center()));
    KEEL_CHECK(!popup.isOpen());
    KEEL_CHECK_EQ(clicks, 0);
    KEEL_CHECK_EQ(closes, 1);
    // Near the bottom the panel opens above the anchor; at the right edge it stays inside.
    popup.setAnchor({50.0f, 280.0f, 100.0f, 16.0f});
    popup.open();
    rig.scene.layoutIfNeeded();
    const Rect above = popup.content().sceneBounds();
    KEEL_CHECK_NEAR(above.bottom(), 280.0f - Popup::kGap, 1e-3f);
    KEEL_CHECK_NEAR(above.x, 50.0f, 1e-3f);
    popup.setAnchor({380.0f, 100.0f, 30.0f, 16.0f});
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(popup.content().sceneBounds().right() <= 400.0f - Popup::kEdge + 1e-3f);
    // Escape closes; a closed popup ignores close(); without an anchor the panel is centred.
    rig.scene.key(key(Key::Escape));
    KEEL_CHECK(!popup.isOpen());
    KEEL_CHECK_EQ(closes, 2);
    popup.close();
    KEEL_CHECK_EQ(closes, 2);
    popup.clearAnchor();
    popup.open();
    rig.scene.layoutIfNeeded();
    KEEL_CHECK_NEAR(popup.content().sceneBounds().center().x, 200.0f, 1e-3f);
    popup.close();
    Sheet& sheet = rig.scene.root().emplace<Sheet>();
    KEEL_CHECK(sheet.scrim());
    KEEL_CHECK(sheet.typeName() == "Sheet");
}

KEEL_TEST(ui_widgets_menu_highlights_activates_and_dismisses) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    Menu& menu = rig.scene.root().emplace<Menu>();
    std::vector<MenuItem> items(4);
    items[0].text = "Copy";
    items[0].detail = "Ctrl+C";
    items[1].separator = true;
    items[2].text = "Paste";
    items[2].enabled = false;
    items[3].text = "Select all";
    items[3].checked = true;
    menu.setItems(items);
    std::vector<std::size_t> activated;
    int dismissed = 0;
    menu.setOnActivate([&activated](std::size_t index) { activated.push_back(index); });
    menu.setOnDismiss([&dismissed] { ++dismissed; });
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(menu.bounds().width >= Menu::kMinWidth);
    KEEL_CHECK_NEAR(menu.bounds().height, 2.0f * Menu::kPadY + 3.0f * menu.rowHeight() + Menu::kSeparatorHeight, 1e-3f);
    KEEL_CHECK(menu.itemRect(1).height == Menu::kSeparatorHeight);
    // The pointer highlights an item it can activate and none over a separator or a disabled item.
    const Point origin = menu.toScene({0.0f, 0.0f});
    const Point onLast = origin + menu.itemRect(3).center();
    rig.scene.pointer(at(PointerKind::Move, onLast, PointerButton::None));
    KEEL_CHECK(menu.highlighted() == std::optional<std::size_t>{3});
    rig.scene.pointer(at(PointerKind::Move, origin + menu.itemRect(2).center(), PointerButton::None));
    KEEL_CHECK(!menu.highlighted().has_value());
    rig.scene.pointer(at(PointerKind::Move, origin + menu.itemRect(1).center(), PointerButton::None));
    KEEL_CHECK(!menu.highlighted().has_value());
    // A release inside an item activates it; a disabled one is refused.
    rig.scene.pointer(at(PointerKind::Down, onLast));
    rig.scene.pointer(at(PointerKind::Up, onLast));
    KEEL_REQUIRE_EQ(activated.size(), std::size_t{1});
    KEEL_CHECK_EQ(activated[0], std::size_t{3});
    menu.activate(2);
    KEEL_CHECK_EQ(activated.size(), std::size_t{1});
    // AND A DRAG THAT LEAVES THE MENU ACTIVATES NOTHING, which is not the same statement as the one
    // above and is the one nothing was proving. Capture deliberately bypasses the scene's clip: once
    // a Down is taken the element is `captured_`, and Move and Up route straight to it without hit
    // testing at all - that is what lets a drag survive the pointer leaving the element. The
    // consequence is that an element doing its OWN positional lookup is handed points its ancestors
    // would have clipped, and only while a drag is in progress. `Menu::itemAt` clips to its own
    // bounds, which is the discipline; this is what holds it to that.
    //
    // High Wired Nerves' D-076, where the same shape cost a real product: a rack inside a ScrollView
    // whose socket lookup had no clip of its own connected a jack that was scrolled out of sight, and
    // every layer below it behaved correctly on the way to playing a cable nobody drew.
    // BESIDE the menu rather than below it, and that distinction is the whole test. `itemAt` walks
    // rows by y, so a point below the last row falls out of the loop and returns nothing whether or
    // not anything clipped it - a release below the menu passes with the clip REMOVED, which is what
    // the first version of this test did and why it proved nothing. The clip is what refuses a point
    // level with a row and far outside the menu horizontally, where the loop would happily match.
    const float rowY = menu.itemRect(3).center().y;
    // And the row is asserted LIVE at that height before the gesture, so the refusal under test is
    // provably the horizontal clip and not a layout that has drifted: with x inside, this same y
    // resolves to item 3. Without this the test would pass just as happily on a menu whose rows had
    // moved out from under it, having proved nothing. High Wired Nerves' addendum to D-076, which
    // caught the same weakness in their own version of this test.
    KEEL_CHECK(menu.itemAt({menu.bounds().width * 0.5f, rowY}) == std::optional<std::size_t>{3});
    const Point beside = origin + Point{menu.bounds().width + 200.0f, rowY};
    rig.scene.pointer(at(PointerKind::Down, onLast));
    rig.scene.pointer(at(PointerKind::Move, beside));
    rig.scene.pointer(at(PointerKind::Up, beside));
    KEEL_CHECK_EQ(activated.size(), std::size_t{1}); // still only the release that landed on an item
    // Keys: Down and Up skip the separator and the disabled item and wrap; Enter activates; Escape dismisses.
    rig.scene.setFocus(&menu);
    rig.scene.key(key(Key::Down));
    KEEL_CHECK(menu.highlighted() == std::optional<std::size_t>{0}); // wrapped from 3
    rig.scene.key(key(Key::Up));
    KEEL_CHECK(menu.highlighted() == std::optional<std::size_t>{3});
    rig.scene.key(key(Key::Home));
    KEEL_CHECK(menu.highlighted() == std::optional<std::size_t>{0});
    rig.scene.key(key(Key::Enter));
    KEEL_REQUIRE_EQ(activated.size(), std::size_t{2});
    KEEL_CHECK_EQ(activated[1], std::size_t{0});
    rig.scene.key(key(Key::Escape));
    KEEL_CHECK_EQ(dismissed, 1);
    SemanticTree tree;
    rig.scene.semantics(tree);
    KEEL_REQUIRE(!tree.nodes.empty());
    KEEL_CHECK(tree.nodes[0].role == SemanticRole::Menu);
    KEEL_CHECK(tree.nodes[0].value == "Copy");
}

KEEL_TEST(ui_widgets_dropdown_chooses_by_keys_wheel_and_its_menu) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    Dropdown& dropdown = rig.scene.root().emplace<Dropdown>(std::vector<std::string>{"Sine", "Saw", "Pulse", "Triangle"}, 1);
    dropdown.setTitle("Waveform");
    std::vector<std::size_t> changes;
    dropdown.setOnChange([&changes](std::size_t index) { changes.push_back(index); });
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(dropdown.selectedText() == "Saw");
    KEEL_CHECK(dropdown.bounds().width >= Dropdown::kMinWidth);
    KEEL_CHECK(dropdown.boxRect().y > 0.0f); // below the title
    KEEL_CHECK(dropdown.title() == "Waveform");
    // Keys and the wheel change the choice without opening; a programmatic choice is silent.
    rig.scene.setFocus(&dropdown);
    rig.scene.key(key(Key::Down));
    KEEL_CHECK_EQ(dropdown.selected(), std::size_t{2});
    KEEL_CHECK(!dropdown.isOpen());
    PointerEvent wheel = at(PointerKind::Wheel, dropdown.toScene(dropdown.boxRect().center()), PointerButton::None);
    wheel.wheelY = 1.0f;
    rig.scene.pointer(wheel);
    KEEL_CHECK_EQ(dropdown.selected(), std::size_t{1});
    rig.scene.key(key(Key::End));
    KEEL_CHECK_EQ(dropdown.selected(), std::size_t{3});
    KEEL_REQUIRE_EQ(changes.size(), std::size_t{3});
    dropdown.setSelected(0);
    KEEL_CHECK_EQ(changes.size(), std::size_t{3});
    KEEL_CHECK(dropdown.selectedText() == "Sine");
    // Space opens the list under the root with the choice checked and highlighted, the focus on it.
    rig.scene.key(key(Key::Space));
    KEEL_REQUIRE(dropdown.isOpen());
    KEEL_REQUIRE(dropdown.menu() != nullptr);
    KEEL_CHECK(dropdown.popup()->parent() == &rig.scene.root());
    KEEL_CHECK(rig.scene.focused() == dropdown.menu());
    KEEL_REQUIRE_EQ(dropdown.menu()->items().size(), std::size_t{4});
    KEEL_CHECK(dropdown.menu()->items()[0].checked);
    KEEL_CHECK(!dropdown.menu()->items()[1].checked);
    KEEL_CHECK(dropdown.menu()->highlighted() == std::optional<std::size_t>{0});
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(dropdown.popup()->content().sceneBounds().y >= dropdown.sceneBounds().bottom());
    // Choosing from the menu selects, closes and returns the focus.
    rig.scene.key(key(Key::Down));
    rig.scene.key(key(Key::Down));
    rig.scene.key(key(Key::Enter));
    KEEL_CHECK_EQ(dropdown.selected(), std::size_t{2});
    KEEL_CHECK_EQ(changes.size(), std::size_t{4});
    KEEL_CHECK(!dropdown.isOpen());
    KEEL_CHECK(rig.scene.focused() == &dropdown);
    // A press on the control opens it; Escape closes it; the popup is reused.
    Popup* popup = dropdown.popup();
    const Point onBox = dropdown.toScene(dropdown.boxRect().center());
    rig.scene.pointer(at(PointerKind::Down, onBox));
    rig.scene.pointer(at(PointerKind::Up, onBox));
    KEEL_CHECK(dropdown.isOpen());
    KEEL_CHECK(dropdown.popup() == popup);
    rig.scene.key(key(Key::Escape));
    KEEL_CHECK(!dropdown.isOpen());
    KEEL_CHECK_EQ(dropdown.selected(), std::size_t{2});
    SemanticTree tree;
    rig.scene.semantics(tree);
    bool combo = false;
    for (const SemanticNode& node : tree.nodes) {
        combo = combo || (node.role == SemanticRole::ComboBox && node.name == "Waveform" && node.value == "Pulse");
    }
    KEEL_CHECK(combo);
}

KEEL_TEST(ui_widgets_a_dropdown_tells_its_product_last_and_may_be_destroyed_by_what_it_tells) {
    // A dropdown that picks an algorithm or a page is the commonest reason a product rebuilds a
    // panel - the panel the dropdown sits in. Choosing from the list told the product first and
    // closed the list afterwards, so close() ran on a dropdown the product had just destroyed (found
    // by reading, 2026-11-12). Now the list is closed and the focus back before the product hears,
    // and nothing is touched after. The product's callback is the dropdown's own member, so it is a
    // copy that is called: this test's callback goes on using what it captured after it has destroyed
    // the dropdown, and the first version of the fix freed that closure under it. Every leg sees the
    // order; only the sanitizer leg sees a touch of freed memory, and it is the leg that found that.
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    Element& panel = rig.scene.root().emplace<Element>();
    Dropdown* dropdown = &panel.emplace<Dropdown>(std::vector<std::string>{"One", "Two", "Three"}, 0);
    int told = 0;
    std::size_t chosen = 99;
    bool openWhenTold = true;
    bool focusedWhenTold = false;
    dropdown->setOnChange([&](std::size_t index) {
        ++told;
        chosen = index;
        openWhenTold = dropdown->isOpen();
        focusedWhenTold = rig.scene.focused() == dropdown;
        panel.clearChildren(); // the product rebuilds the panel: this dropdown is gone
        dropdown = nullptr;
    });
    rig.scene.layoutIfNeeded();
    rig.scene.setFocus(dropdown);
    rig.scene.key(key(Key::Space));
    KEEL_REQUIRE(dropdown != nullptr && dropdown->isOpen());
    rig.scene.key(key(Key::Down));
    rig.scene.key(key(Key::Enter));
    KEEL_CHECK_EQ(told, 1);
    KEEL_CHECK_EQ(chosen, std::size_t{1});
    KEEL_CHECK(!openWhenTold);
    KEEL_CHECK(focusedWhenTold);
    KEEL_CHECK(dropdown == nullptr);
    KEEL_CHECK(panel.children().empty());
    // The scene goes on: the list it left under the root is closed and inert, and keys reach nothing of it.
    rig.scene.layoutIfNeeded();
    rig.scene.key(key(Key::Down));
    rig.scene.key(key(Key::Enter));
    rig.scene.key(key(Key::Escape));
    KEEL_CHECK_EQ(told, 1);
    // The same through Escape: a product that removes the dropdown when its list is dismissed.
    Dropdown* second = &panel.emplace<Dropdown>(std::vector<std::string>{"One", "Two"}, 0);
    rig.scene.layoutIfNeeded();
    rig.scene.setFocus(second);
    rig.scene.key(key(Key::Space));
    KEEL_REQUIRE(second->isOpen());
    rig.scene.key(key(Key::Escape));
    KEEL_CHECK(!second->isOpen());
    KEEL_CHECK(rig.scene.focused() == second);
}

KEEL_TEST(ui_widgets_a_menu_taller_than_its_popup_scrolls_and_keeps_its_highlight_in_view) {
    // High Wired Nerves' TYPE dropdown (2026-09-27): 27 roles in a window too short for them. A popup
    // clamps its panel to the window, and a menu had no scroll, so its last rows painted outside the panel,
    // where they could be neither seen nor clicked.
    Rig rig; // 400 x 300: the 27 rows need more than twice that
    KEEL_REQUIRE(rig.fonts != nullptr);
    std::vector<std::string> roles;
    for (int i = 1; i <= 27; ++i) {
        roles.push_back("Role " + std::to_string(i));
    }
    Dropdown& dropdown = rig.scene.root().emplace<Dropdown>(roles, 20); // chosen far down the list
    std::vector<std::size_t> changes;
    dropdown.setOnChange([&changes](std::size_t index) { changes.push_back(index); });
    rig.scene.layoutIfNeeded();
    rig.scene.setFocus(&dropdown);
    rig.scene.key(key(Key::Space));
    KEEL_REQUIRE(dropdown.isOpen());
    rig.scene.layoutIfNeeded();
    KEEL_REQUIRE(dropdown.menu() != nullptr);
    Menu& menu = *dropdown.menu();
    const Rect panel = dropdown.popup()->content().sceneBounds();
    const Rect box = menu.sceneBounds();
    auto inView = [&menu](std::size_t i) {
        const Rect r = menu.itemRect(i);
        return r.y >= -0.5f && r.bottom() <= menu.bounds().height + 0.5f;
    };
    std::printf("    panel %.0f to %.0f, menu %.0f to %.0f; the chosen row %s on open\n", static_cast<double>(panel.y),
                static_cast<double>(panel.bottom()), static_cast<double>(box.y), static_cast<double>(box.bottom()),
                inView(20) ? "in view" : "out of view");
    KEEL_CHECK(box.bottom() <= panel.bottom() + 0.5f); // the menu stays inside its panel
    KEEL_CHECK(inView(20));                              // and opens on the chosen row

    // Home and End reach both ends of the list and bring each into view.
    rig.scene.key(key(Key::End));
    KEEL_CHECK(menu.highlighted() == std::optional<std::size_t>{26});
    KEEL_CHECK(inView(26));
    rig.scene.key(key(Key::Home));
    KEEL_CHECK(menu.highlighted() == std::optional<std::size_t>{0});
    KEEL_CHECK(inView(0));

    // The pointer's highlight never scrolls: the row cut by the bottom edge, highlighted under the
    // pointer, stays where it is. Scrolled into view, it would put another row under the pointer, and
    // that one another.
    std::size_t cut = 0;
    for (std::size_t i = 0; i < menu.items().size(); ++i) {
        const Rect r = menu.itemRect(i);
        if (r.y < menu.bounds().height && r.bottom() > menu.bounds().height) {
            cut = i;
        }
    }
    KEEL_REQUIRE(cut > 0);
    const float before = menu.scrollOffset();
    const Rect cutRow = menu.itemRect(cut);
    rig.scene.pointer(at(PointerKind::Move, menu.toScene({cutRow.center().x, (cutRow.y + menu.bounds().height) * 0.5f}),
                         PointerButton::None));
    KEEL_CHECK(menu.highlighted() == std::optional<std::size_t>{cut});
    KEEL_CHECK_EQ(menu.scrollOffset(), before);

    // The wheel scrolls it; the last row can then be seen and chosen with the pointer.
    const float top = menu.itemRect(0).y;
    PointerEvent wheel = at(PointerKind::Wheel, menu.toScene(menu.localBounds().center()), PointerButton::None);
    wheel.wheelY = -1.0f; // a notch towards the end
    rig.scene.pointer(wheel);
    KEEL_CHECK(menu.itemRect(0).y < top);
    for (int i = 0; i < 20; ++i) {
        rig.scene.pointer(wheel);
    }
    KEEL_CHECK(inView(26));
    const Point last = menu.toScene(menu.itemRect(26).center());
    rig.scene.pointer(at(PointerKind::Move, last, PointerButton::None));
    rig.scene.pointer(at(PointerKind::Down, last));
    rig.scene.pointer(at(PointerKind::Up, last));
    KEEL_CHECK_EQ(dropdown.selected(), std::size_t{26});
    KEEL_CHECK(!dropdown.isOpen());

    // An assistive technology still hears every row, those scrolled out of view included.
    rig.scene.key(key(Key::Space));
    KEEL_REQUIRE(dropdown.isOpen());
    rig.scene.layoutIfNeeded();
    KEEL_CHECK_EQ(dropdown.menu()->itemCount(), 27u);
    SemanticItem item;
    KEEL_CHECK(dropdown.menu()->describeItem(0, item));
    KEEL_CHECK(item.name == "Role 1");
    KEEL_CHECK(dropdown.menu()->describeItem(26, item));
    KEEL_CHECK(item.name == "Role 27");
    rig.scene.key(key(Key::Escape));

    // A short list does not scroll, and lets the wheel through to what is under it.
    Dropdown& shortList = rig.scene.root().emplace<Dropdown>(std::vector<std::string>{"A", "B", "C"}, 0);
    rig.scene.layoutIfNeeded();
    rig.scene.setFocus(&shortList);
    rig.scene.key(key(Key::Space));
    rig.scene.layoutIfNeeded();
    KEEL_REQUIRE(shortList.menu() != nullptr);
    const float shortTop = shortList.menu()->itemRect(0).y;
    PointerEvent shortWheel = at(PointerKind::Wheel, shortList.menu()->localBounds().center(), PointerButton::None);
    shortWheel.wheelY = -1.0f;
    KEEL_CHECK_FALSE(shortList.menu()->onPointer(shortWheel));
    KEEL_CHECK_EQ(shortList.menu()->itemRect(0).y, shortTop);
    rig.scene.key(key(Key::Escape));
    KEEL_CHECK_EQ(changes.size(), std::size_t{1});
}

KEEL_TEST(ui_widgets_scroll_view_scrolls_by_wheel_thumb_and_keys_and_reveals_the_focus) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    ScrollView& view = rig.scene.root().emplace<ScrollView>();
    view.layoutStyle().width = 200.0f;
    view.layoutStyle().height = 100.0f;
    view.content().layoutStyle().gap = 8.0f;
    std::vector<Button*> buttons;
    int clicks = 0;
    for (int i = 0; i < 10; ++i) {
        Button& b = view.content().emplace<Button>("Item");
        b.setOnClick([&clicks] { ++clicks; });
        buttons.push_back(&b);
    }
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(view.scrollable());
    KEEL_CHECK(view.contentHeight() > 250.0f);
    KEEL_CHECK_NEAR(view.maxScroll(), view.contentHeight() - 100.0f, 1e-3f);
    KEEL_CHECK_EQ(view.scrollOffset(), 0.0f);
    KEEL_CHECK_EQ(view.content().bounds().y, 0.0f);
    KEEL_CHECK_NEAR(view.content().bounds().width, 200.0f, 1e-3f);
    // The wheel scrolls by steps and the content moves; a press reaches the button under the pointer;
    // a button clipped away is not hit.
    PointerEvent wheel = at(PointerKind::Wheel, view.sceneBounds().center(), PointerButton::None);
    wheel.wheelY = -1.0f;
    rig.scene.pointer(wheel);
    KEEL_CHECK_NEAR(view.scrollOffset(), ScrollView::kWheelStep, 1e-3f);
    KEEL_CHECK_NEAR(view.content().bounds().y, -ScrollView::kWheelStep, 1e-3f);
    const Point onSecond = buttons[1]->toScene(buttons[1]->localBounds().center());
    KEEL_CHECK(view.sceneBounds().contains(onSecond));
    rig.scene.pointer(at(PointerKind::Down, onSecond));
    rig.scene.pointer(at(PointerKind::Up, onSecond));
    KEEL_CHECK_EQ(clicks, 1);
    const Point onLast = buttons[9]->toScene(buttons[9]->localBounds().center());
    KEEL_CHECK(!view.sceneBounds().contains(onLast));
    KEEL_CHECK(rig.scene.hitTest(onLast) != buttons[9]);
    // The thumb drags the content proportionally.
    const Rect thumb = view.scrollbarThumb();
    KEEL_CHECK(!thumb.isEmpty());
    KEEL_CHECK(thumb.height < 100.0f);
    const Point grab = view.toScene(thumb.center());
    rig.scene.pointer(at(PointerKind::Down, grab));
    rig.scene.pointer(at(PointerKind::Move, {grab.x, grab.y + 20.0f}, PointerButton::None));
    KEEL_CHECK(view.scrollOffset() > ScrollView::kWheelStep);
    rig.scene.pointer(at(PointerKind::Up, {grab.x, grab.y + 20.0f}));
    // The keys from a focused child page; Home and End jump; a focused child out of view is revealed.
    rig.scene.setFocus(buttons[0]);
    KEEL_CHECK_EQ(view.scrollOffset(), 0.0f); // revealed at the top
    rig.scene.key(key(Key::PageDown));
    KEEL_CHECK_NEAR(view.scrollOffset(), 100.0f, 1e-3f);
    rig.scene.key(key(Key::End));
    KEEL_CHECK_NEAR(view.scrollOffset(), view.maxScroll(), 1e-3f);
    rig.scene.key(key(Key::Home));
    KEEL_CHECK_EQ(view.scrollOffset(), 0.0f);
    rig.scene.setFocus(buttons[9]);
    KEEL_CHECK_NEAR(view.scrollOffset(), view.maxScroll(), 1e-3f);
    KEEL_CHECK(view.sceneBounds().contains(buttons[9]->toScene(buttons[9]->localBounds().center())));
    rig.scene.setFocus(buttons[0]);
    KEEL_CHECK_EQ(view.scrollOffset(), 0.0f);
    // A programmatic offset clamps; a view that fits its content scrolls nothing.
    view.setScrollOffset(1.0e6f);
    KEEL_CHECK_NEAR(view.scrollOffset(), view.maxScroll(), 1e-3f);
    rig.scene.setSize({400.0f, 1200.0f}); // room for the whole content
    view.layoutStyle().height = 1000.0f;
    view.requestLayout();
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(!view.scrollable());
    KEEL_CHECK_EQ(view.scrollOffset(), 0.0f);
    KEEL_CHECK(view.scrollbarThumb().isEmpty());
}

namespace {

/// A block of one colour, whose edges a picture can find.
class Swatch final : public Element {
public:
    Swatch(float width, float height, Color color) : color_(color) {
        layoutStyle().width = width;
        layoutStyle().height = height;
    }
    void paint(Painter& painter) override { painter.fillRect(localBounds(), color_); }

private:
    Color color_;
};

/// A small thing an assistive technology is told about, to be placed where a test needs one.
class Marker final : public Element {
public:
    explicit Marker(float size) {
        layoutStyle().width = size;
        layoutStyle().height = size;
    }
    void describe(SemanticNode& node) const override {
        node.role = SemanticRole::Button;
        node.name = "marker";
    }
};

/// A container that counts the wheel notches reaching it and takes none of them.
class WheelSink final : public Element {
public:
    bool onPointer(const PointerEvent& event) override {
        wheels += event.kind == PointerKind::Wheel ? 1 : 0;
        return false;
    }
    int wheels = 0;
};

PointerEvent notch(Point scene, float wheelY, float wheelX = 0.0f, double time = 0.0, bool shift = false) {
    PointerEvent e = at(PointerKind::Wheel, scene, PointerButton::None);
    e.wheelY = wheelY;
    e.wheelX = wheelX;
    e.time = time;
    e.modifiers.shift = shift;
    return e;
}

/// The scene drawn by the software backend at `scale`, as the gallery's references are.
image::Image renderScene(Scene& scene, gpu::Renderer& renderer, float scale) {
    DisplayList list;
    static_cast<void>(scene.paint(list));
    const auto width = static_cast<std::uint32_t>(scene.size().width * scale);
    const auto height = static_cast<std::uint32_t>(scene.size().height * scale);
    auto target = renderer.createOffscreenTarget(width, height);
    if (!target.ok()) {
        return {};
    }
    gpu::RenderParams params;
    params.scale = scale;
    params.clearColor = scene.theme().color(theme::kColorBackground);
    if (!renderer.render(list, *target.value(), params).ok()) {
        return {};
    }
    auto pixels = renderer.readback(*target.value());
    return pixels.ok() ? std::move(pixels.value()) : image::Image{};
}

/// Compares `actual` with the reference image `name`, writing `actual` beside the test run either
/// way; KEEL_UPDATE_REFERENCES=1 writes a missing or differing reference instead of failing.
bool matchesReference(const base::NonRealtime& nrt, const image::Image& actual, const char* name, image::Difference& d) {
    const std::string actualPath = std::string("keel_ui_widgets_actual_") + name;
    static_cast<void>(image::savePng(nrt, actualPath.c_str(), actual));
    const bool update = std::getenv("KEEL_UPDATE_REFERENCES") != nullptr;
    const std::string refPath = std::string(KEEL_UI_WIDGETS_TEST_DIR) + "/references/" + name;
    auto reference = image::load(nrt, refPath.c_str());
    if (!reference.ok()) {
        std::printf("      missing reference %s (KEEL_UPDATE_REFERENCES=1 creates it)\n", refPath.c_str());
        if (update) {
            static_cast<void>(image::savePng(nrt, refPath.c_str(), actual));
        }
        return false;
    }
    d = image::compare(reference.value(), actual, 0);
    std::printf("      %s: max channel delta %u, %.4f%% of pixels differ\n", name, d.maxChannelDelta, d.differingFraction * 100.0);
    const bool same = d.comparable && d.maxChannelDelta == 0;
    if (!same && update) {
        static_cast<void>(image::savePng(nrt, refPath.c_str(), actual));
    }
    return same;
}

} // namespace

// The ScrollView every product used before it had a second axis, pinned on 2026-09-25 against the code
// as it was then: what it does with a sideways notch and with Shift, how wide it lays its content, that
// a knob a scroll brings under a resting pointer takes the next notch, and its pixels, to the channel.
// High Wired Nerves' rack and the standalone app's settings sheet rely on all of it.
KEEL_TEST(ui_widgets_scroll_view_asks_for_the_size_it_is_given_when_its_style_fixes_none) {
    // Backlog row 124 (Spectral Scrambler, 2026-09-25): a product sets a view's opening size as it sets a
    // ListView's or a TextArea's, without subclassing it to override measure(). The style still wins, the
    // container still bounds it, and the content still never sets it.
    Rig rig;
    rig.scene.setSize({1200.0f, 900.0f});
    ScrollView& view = rig.scene.root().emplace<ScrollView>();
    view.content().emplace<Swatch>(2000.0f, 3000.0f, rig.scene.theme().color(theme::kColorAccent));
    BoxConstraints loose;
    loose.minWidth = 0.0f;
    loose.minHeight = 0.0f;
    loose.maxWidth = BoxConstraints::kUnbounded;
    loose.maxHeight = BoxConstraints::kUnbounded;
    const auto sized = [](Size s, float w, float h) { return std::fabs(s.width - w) < 1e-3f && std::fabs(s.height - h) < 1e-3f; };
    KEEL_CHECK(sized(view.preferredSize(), 200.0f, 150.0f));
    KEEL_CHECK(sized(view.measure(loose), 200.0f, 150.0f)); // the default it always had, whatever the content

    view.setPreferredSize({970.0f, 740.0f}); // Spectral Scrambler's opening size
    KEEL_CHECK(sized(view.measure(loose), 970.0f, 740.0f));
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(sized(view.bounds().size(), 970.0f, 740.0f));
    view.setPreferredSize({300.0f, 200.0f}); // a new size lays the view out again
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(sized(view.bounds().size(), 300.0f, 200.0f));

    BoxConstraints tight = loose;
    tight.maxWidth = 250.0f;
    tight.maxHeight = 120.0f;
    KEEL_CHECK(sized(view.measure(tight), 250.0f, 120.0f)); // the container bounds it
    view.layoutStyle().width = 410.0f;
    KEEL_CHECK(sized(view.measure(loose), 410.0f, 200.0f)); // the style's width wins, the height is still asked
    view.layoutStyle().width.reset();

    view.setPreferredSize({-5.0f, -1.0f});
    KEEL_CHECK(sized(view.preferredSize(), 0.0f, 0.0f));
}

KEEL_TEST(ui_widgets_scroll_view_default_is_the_vertical_view_it_always_was) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(rig.nrt, options);
    KEEL_REQUIRE(renderer.ok());
    renderer.value()->setGlyphRasterizer(&rig.fonts->rasterizer());
    rig.scene.setSize({240.0f, 150.0f});
    WheelSink& sink = rig.scene.root().emplace<WheelSink>();
    ScrollView& view = sink.emplace<ScrollView>();
    view.layoutStyle().width = 200.0f;
    view.layoutStyle().height = 110.0f;
    view.content().layoutStyle().gap = 6.0f;
    view.content().emplace<Label>("Scrolls down only");
    view.content().emplace<Swatch>(320.0f, 16.0f, rig.scene.theme().color(theme::kColorAccent));
    view.content().emplace<Button>("First");
    view.content().emplace<Button>("Second");
    Knob& knob = view.content().emplace<Knob>("Depth");
    knob.setValue(0.25f);
    view.content().emplace<Button>("Last");
    rig.scene.layoutIfNeeded();

    // One column as wide as the view: the swatch is wider, and it is cut rather than scrolled to.
    KEEL_CHECK_NEAR(view.content().bounds().width, 200.0f, 1e-3f);
    KEEL_REQUIRE(view.scrollable());
    // Nothing of the second axis shows: no gutters, the whole box is the viewport and the clip.
    KEEL_CHECK_FALSE(view.horizontalScrolling());
    KEEL_CHECK_FALSE(view.horizontallyScrollable());
    KEEL_CHECK_EQ(view.maxHorizontalScroll(), 0.0f);
    KEEL_CHECK_NEAR(view.contentWidth(), 200.0f, 1e-3f);
    KEEL_CHECK(view.viewport() == view.contentBounds());
    KEEL_CHECK(view.childClip() == view.localBounds());
    KEEL_CHECK(view.gutter(false).isEmpty() && view.gutter(true).isEmpty());
    KEEL_CHECK(view.horizontalScrollbarThumb().isEmpty());
    KEEL_CHECK_FALSE(view.latchesWheel());
    const Point onLabel = view.toScene({20.0f, 6.0f});
    // A sideways notch moves nothing, and the view takes it all the same.
    rig.scene.pointer(notch(onLabel, 0.0f, 1.0f));
    KEEL_CHECK_EQ(view.scrollOffset(), 0.0f);
    KEEL_CHECK_EQ(view.horizontalOffset(), 0.0f);
    KEEL_CHECK_EQ(view.content().bounds().x, 0.0f);
    KEEL_CHECK_EQ(sink.wheels, 0);
    // Shift changes nothing: a notch towards the person scrolls down.
    rig.scene.pointer(notch(onLabel, -1.0f, 0.0f, 0.0, true));
    KEEL_CHECK_NEAR(view.scrollOffset(), ScrollView::kWheelStep, 1e-3f);
    KEEL_CHECK_EQ(view.horizontalOffset(), 0.0f);
    KEEL_CHECK_EQ(sink.wheels, 0);
    KEEL_CHECK(rig.scene.wheelLatch() == nullptr); // a view left alone does not latch the wheel

    // A knob the scroll brings under a resting pointer takes the next notch, however soon it comes.
    view.setScrollOffset(0.0f);
    rig.scene.layoutIfNeeded();
    const Rect face = knob.sceneBounds();
    const int notches = static_cast<int>(std::ceil((face.height * 0.5f + 2.0f) / ScrollView::kWheelStep));
    const Point resting{face.center().x, face.center().y - static_cast<float>(notches) * ScrollView::kWheelStep};
    KEEL_REQUIRE(view.maxScroll() >= static_cast<float>(notches) * ScrollView::kWheelStep);
    KEEL_REQUIRE(rig.scene.hitTest(resting) != &knob && !knob.isAncestorOf(*rig.scene.hitTest(resting)));
    for (int i = 0; i < notches; ++i) {
        rig.scene.pointer(notch(resting, -1.0f));
    }
    KEEL_CHECK_NEAR(view.scrollOffset(), static_cast<float>(notches) * ScrollView::kWheelStep, 1e-3f);
    Element* under = rig.scene.hitTest(resting);
    KEEL_REQUIRE(under == &knob || knob.isAncestorOf(*under));
    const float scrolled = view.scrollOffset();
    rig.scene.pointer(notch(resting, 1.0f));
    KEEL_CHECK(knob.value() > 0.25f);
    KEEL_CHECK_EQ(view.scrollOffset(), scrolled);

    // Its semantics, and its pixels to the channel, scrolled so that the top, the right and the
    // bottom edges each cut something: the label, the swatch and the knob.
    SemanticTree tree;
    rig.scene.semantics(tree);
    bool group = false;
    for (const SemanticNode& node : tree.nodes) {
        group = group || (node.role == SemanticRole::Group && node.name == "Scroll view");
    }
    KEEL_CHECK(group);
    knob.setValue(0.25f);
    view.setScrollOffset(12.0f);
    const image::Image shot = renderScene(rig.scene, *renderer.value(), 2.0f);
    KEEL_REQUIRE(!shot.empty());
    image::Difference d;
    KEEL_CHECK(matchesReference(rig.nrt, shot, "scroll_view_vertical_2x.png", d));
}

namespace {

/// A two-axis view over content wider and taller than it: a swatch wider than the view, a row whose
/// button sits out to the right, six items, a knob, and a row whose button is at the far corner.
struct TwoAxisView {
    WheelSink* sink = nullptr;
    ScrollView* view = nullptr;
    Button* first = nullptr;
    Button* far = nullptr;
    Button* corner = nullptr;
    Knob* knob = nullptr;

    /// In `parent`, or 20 dips into the scene's root when there is none.
    explicit TwoAxisView(Rig& rig, Element* parent = nullptr) {
        if (parent == nullptr) {
            parent = &rig.scene.root();
            parent->layoutStyle().padding = Edges::uniform(20.0f);
        }
        sink = &parent->emplace<WheelSink>();
        view = &sink->emplace<ScrollView>();
        view->setHorizontalScrolling(true);
        view->layoutStyle().width = 200.0f;
        view->layoutStyle().height = 120.0f;
        Element& content = view->content();
        content.layoutStyle().padding = Edges::uniform(8.0f);
        content.layoutStyle().gap = 6.0f;
        content.emplace<Swatch>(360.0f, 20.0f, rig.scene.theme().color(theme::kColorAccent));
        Element& row = content.emplace<Element>();
        row.layoutStyle().gap = 8.0f;
        row.emplace<Swatch>(150.0f, 24.0f, rig.scene.theme().color(theme::kColorSurfaceRaised));
        far = &row.emplace<Button>("Far");
        for (int i = 0; i < 6; ++i) {
            Button& item = content.emplace<Button>("Item");
            if (i == 0) {
                first = &item;
            }
        }
        knob = &content.emplace<Knob>("Depth");
        Element& bottom = content.emplace<Element>();
        bottom.layoutStyle().gap = 8.0f;
        bottom.emplace<Swatch>(250.0f, 24.0f, rig.scene.theme().color(theme::kColorSurfaceRaised));
        corner = &bottom.emplace<Button>("Go");
        rig.scene.layoutIfNeeded();
    }
    [[nodiscard]] Point at(float x, float y) const { return view->toScene({x, y}); }
};

} // namespace

// The second axis, opted in (Spectral Scrambler's ask, KEEL_AUDIT.md 2.8): the content laid out at
// the larger of its natural size and the viewport's, a bar in a gutter of its own on each axis that
// scrolls, the hit test finding the bar before the content, the wheel, Shift and the tilt, the keys,
// and the focus revealed on both axes.
KEEL_TEST(ui_widgets_scroll_view_scrolls_both_ways_with_each_bar_in_a_gutter_of_its_own) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    TwoAxisView two(rig);
    ScrollView& view = *two.view;
    const float gutter = ScrollView::kGutter;

    // Both axes scroll: each bar has its gutter, and the viewport is what is left.
    KEEL_CHECK(view.horizontalScrolling());
    KEEL_CHECK(view.scrollable() && view.horizontallyScrollable());
    KEEL_CHECK(view.viewport() == Rect(0.0f, 0.0f, 200.0f - gutter, 120.0f - gutter));
    KEEL_CHECK(view.gutter(false) == Rect(200.0f - gutter, 0.0f, gutter, 120.0f)); // the corner is its
    KEEL_CHECK(view.gutter(true) == Rect(0.0f, 120.0f - gutter, 200.0f - gutter, gutter));
    KEEL_CHECK(view.childClip() == view.viewport());
    // The content keeps its natural width, which the widest child sets, and is as tall as it
    // measures at that width.
    const Rect viewport = view.viewport();
    std::printf("      200 x 120 view: content %.1f x %.1f, scrolls %.1f across and %.1f down\n",
                static_cast<double>(view.contentWidth()), static_cast<double>(view.contentHeight()),
                static_cast<double>(view.maxHorizontalScroll()), static_cast<double>(view.maxScroll()));
    KEEL_CHECK_NEAR(view.contentWidth(), 376.0f, 0.01f);
    KEEL_CHECK(view.content().bounds() == Rect(0.0f, 0.0f, view.contentWidth(), view.contentHeight()));
    KEEL_CHECK_NEAR(view.maxHorizontalScroll(), view.contentWidth() - viewport.width, 1e-3f);
    KEEL_CHECK_NEAR(view.maxScroll(), view.contentHeight() - viewport.height, 1e-3f);

    // The wheel over the content: down and back, a tilt and Shift across, and the view takes them all.
    const Point onSwatch = two.at(20.0f, 12.0f);
    const float step = ScrollView::kWheelStep;
    rig.scene.pointer(notch(onSwatch, -1.0f));
    KEEL_CHECK_NEAR(view.scrollOffset(), step, 1e-3f);
    KEEL_CHECK_EQ(view.horizontalOffset(), 0.0f);
    rig.scene.pointer(notch(onSwatch, 1.0f));
    KEEL_CHECK_EQ(view.scrollOffset(), 0.0f);
    rig.scene.pointer(notch(onSwatch, 0.0f, 1.0f));
    KEEL_CHECK_NEAR(view.horizontalOffset(), step, 1e-3f);
    rig.scene.pointer(notch(onSwatch, -1.0f, 0.0f, 0.0, true));
    KEEL_CHECK_NEAR(view.horizontalOffset(), 2.0f * step, 1e-3f);
    KEEL_CHECK_EQ(view.scrollOffset(), 0.0f);
    rig.scene.pointer(notch(onSwatch, 1.0f, 0.0f, 0.0, true));
    KEEL_CHECK_NEAR(view.horizontalOffset(), step, 1e-3f);
    KEEL_CHECK(view.content().bounds().origin() == Point(-step, 0.0f));
    KEEL_CHECK_EQ(two.sink->wheels, 0);

    // The hit test finds the bar before the content: an item runs on under the down bar's gutter,
    // and a press there pages instead of clicking it. The corner is the down bar's, and does nothing.
    int clicks = 0;
    two.first->setOnClick([&clicks] { ++clicks; });
    view.setScrollOffset(0.0f);
    const Point inGutter = two.at(200.0f - gutter * 0.5f, two.first->bounds().center().y);
    KEEL_REQUIRE(two.first->sceneBounds().contains(inGutter)); // under the gutter, the item goes on
    KEEL_CHECK(rig.scene.hitTest(inGutter) == &view);
    KEEL_CHECK(rig.scene.semanticSurface()->hitTest(inGutter).id == view.semanticId());
    KEEL_REQUIRE(inGutter.y > two.at(0.0f, view.scrollbarThumb().bottom()).y); // below the thumb
    rig.scene.pointer(at(PointerKind::Down, inGutter));
    rig.scene.pointer(at(PointerKind::Up, inGutter));
    KEEL_CHECK_EQ(clicks, 0);
    KEEL_CHECK_NEAR(view.scrollOffset(), std::min(viewport.height, view.maxScroll()), 1e-3f);
    const Point inCorner = two.at(200.0f - gutter * 0.5f, 120.0f - gutter * 0.5f);
    KEEL_CHECK(rig.scene.hitTest(inCorner) == &view);
    const Point before{view.horizontalOffset(), view.scrollOffset()};
    rig.scene.pointer(at(PointerKind::Down, inCorner));
    rig.scene.pointer(at(PointerKind::Up, inCorner));
    KEEL_CHECK(Point(view.horizontalOffset(), view.scrollOffset()) == before);

    // Each thumb runs in its gutter, 2 dips in from its edges, and drags in proportion.
    view.setScrollOffset(0.0f);
    view.setHorizontalOffset(0.0f);
    const Rect down = view.scrollbarThumb();
    KEEL_CHECK_NEAR(down.x, 200.0f - gutter + 2.0f, 1e-3f);
    KEEL_CHECK_NEAR(down.width, ScrollView::kScrollbarWidth, 1e-3f);
    KEEL_CHECK_NEAR(down.y, 2.0f, 1e-3f);
    const float downRun = 120.0f - gutter - 4.0f; // stops short of the corner
    KEEL_CHECK_NEAR(down.height, std::max(downRun * viewport.height / view.contentHeight(), 20.0f), 1e-3f);
    const Point grab = two.at(down.center().x, down.center().y);
    rig.scene.pointer(at(PointerKind::Down, grab));
    rig.scene.pointer(at(PointerKind::Move, {grab.x, grab.y + 20.0f}, PointerButton::None));
    rig.scene.pointer(at(PointerKind::Up, {grab.x, grab.y + 20.0f}));
    KEEL_CHECK_NEAR(view.scrollOffset(), 20.0f / (downRun - down.height) * view.maxScroll(), 1e-3f);
    const Rect across = view.horizontalScrollbarThumb();
    KEEL_CHECK_NEAR(across.y, 120.0f - gutter + 2.0f, 1e-3f);
    KEEL_CHECK_NEAR(across.height, ScrollView::kScrollbarWidth, 1e-3f);
    KEEL_CHECK_NEAR(across.x, 2.0f, 1e-3f);
    const float acrossRun = 200.0f - gutter - 4.0f;
    KEEL_CHECK_NEAR(across.width, std::max(acrossRun * viewport.width / view.contentWidth(), 20.0f), 1e-3f);
    const Point hold = two.at(across.center().x, across.center().y);
    rig.scene.pointer(at(PointerKind::Down, hold));
    rig.scene.pointer(at(PointerKind::Move, {hold.x + 15.0f, hold.y}, PointerButton::None));
    rig.scene.pointer(at(PointerKind::Up, {hold.x + 15.0f, hold.y}));
    KEEL_CHECK_NEAR(view.horizontalOffset(), 15.0f / (acrossRun - across.width) * view.maxHorizontalScroll(), 1e-3f);
    // A press on the horizontal track pages across.
    view.setHorizontalOffset(0.0f);
    const Point rightOfThumb = two.at(view.horizontalScrollbarThumb().right() + 20.0f, 120.0f - gutter * 0.5f);
    rig.scene.pointer(at(PointerKind::Down, rightOfThumb));
    rig.scene.pointer(at(PointerKind::Up, rightOfThumb));
    KEEL_CHECK_NEAR(view.horizontalOffset(), std::min(viewport.width, view.maxHorizontalScroll()), 1e-3f);

    // The keys from a focused item: Page Up and Down, Home and End, and each across with Shift.
    view.setScrollOffset(0.0f);
    view.setHorizontalOffset(0.0f);
    rig.scene.setFocus(two.first);
    const float x0 = view.horizontalOffset();
    rig.scene.key(key(Key::PageDown));
    KEEL_CHECK_NEAR(view.scrollOffset(), viewport.height, 1e-3f);
    KEEL_CHECK_EQ(view.horizontalOffset(), x0);
    rig.scene.key(key(Key::PageDown, true));
    KEEL_CHECK_NEAR(view.horizontalOffset(), std::min(x0 + viewport.width, view.maxHorizontalScroll()), 1e-3f);
    rig.scene.key(key(Key::PageUp, true));
    KEEL_CHECK_NEAR(view.horizontalOffset(), std::max(std::min(x0 + viewport.width, view.maxHorizontalScroll()) - viewport.width, 0.0f), 1e-3f);
    rig.scene.key(key(Key::End));
    KEEL_CHECK_NEAR(view.scrollOffset(), view.maxScroll(), 1e-3f);
    rig.scene.key(key(Key::Home));
    KEEL_CHECK_EQ(view.scrollOffset(), 0.0f);
    rig.scene.key(key(Key::End, true));
    KEEL_CHECK_NEAR(view.horizontalOffset(), view.maxHorizontalScroll(), 1e-3f);
    rig.scene.key(key(Key::Home, true));
    KEEL_CHECK_EQ(view.horizontalOffset(), 0.0f);
    // The arrows, when the view itself has the focus.
    view.setFocusable(true);
    rig.scene.setFocus(&view);
    rig.scene.key(key(Key::Right));
    KEEL_CHECK_NEAR(view.horizontalOffset(), step, 1e-3f);
    rig.scene.key(key(Key::Down));
    KEEL_CHECK_NEAR(view.scrollOffset(), step, 1e-3f);
    rig.scene.key(key(Key::Left));
    rig.scene.key(key(Key::Up));
    KEEL_CHECK(Point(view.horizontalOffset(), view.scrollOffset()) == Point(0.0f, 0.0f));

    // The focus is revealed on both axes: the button at the far corner comes wholly into view...
    const auto shows = [&view](const Element& e) {
        const Rect r = e.sceneBounds();
        const Rect v = view.viewport().translated(view.toScene({0.0f, 0.0f}));
        return r.x >= v.x - 0.01f && r.y >= v.y - 0.01f && r.right() <= v.right() + 0.01f && r.bottom() <= v.bottom() + 0.01f;
    };
    KEEL_REQUIRE(!shows(*two.corner));
    rig.scene.setFocus(two.corner);
    KEEL_CHECK(shows(*two.corner));
    KEEL_CHECK(view.horizontalOffset() > 0.0f && view.scrollOffset() > 0.0f);
    // ...and one wider than the view shows its start, where its label begins.
    rig.scene.setFocus(two.first);
    KEEL_CHECK_NEAR(two.first->sceneBounds().x, view.toScene({0.0f, 0.0f}).x, 1e-3f);
    KEEL_CHECK(two.first->sceneBounds().y >= view.toScene({0.0f, 0.0f}).y - 0.01f);

    // What lies under a gutter is off screen to an assistive technology too: a marker placed wholly
    // under the down bar's gutter, level with the viewport, is reported off screen.
    Element& row = view.content().emplace<Element>();
    row.emplace<Swatch>(200.0f - gutter + 2.0f - 8.0f, 6.0f, rig.scene.theme().color(theme::kColorAccent));
    Marker& marker = row.emplace<Marker>(6.0f);
    rig.scene.layoutIfNeeded();
    view.setHorizontalOffset(0.0f);
    view.setScrollOffset(view.maxScroll());
    const Rect underGutter = marker.sceneBounds().translated(-view.toScene({0.0f, 0.0f}).x, -view.toScene({0.0f, 0.0f}).y);
    KEEL_REQUIRE(view.gutter(false).contains(underGutter) && underGutter.y >= 0.0f && underGutter.bottom() <= view.viewport().bottom());
    SemanticTree tree;
    rig.scene.semantics(tree);
    bool reported = false;
    for (const SemanticNode& node : tree.nodes) {
        if (node.name == "marker") {
            reported = true;
            KEEL_CHECK(node.offscreen);
        }
    }
    KEEL_CHECK(reported);
}

KEEL_TEST(ui_widgets_scroll_view_lays_its_content_out_at_the_larger_of_its_own_size_and_the_view) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    rig.scene.setSize({700.0f, 700.0f});
    TwoAxisView two(rig);
    ScrollView& view = *two.view;
    const float natural = view.contentWidth();
    const auto resize = [&](float width, float height) {
        view.layoutStyle().width = width;
        view.layoutStyle().height = height;
        view.requestLayout();
        rig.scene.layoutIfNeeded();
    };
    // Larger on both axes: no bars, and the content fills the view.
    resize(600.0f, 600.0f);
    KEEL_CHECK(view.gutter(false).isEmpty() && view.gutter(true).isEmpty());
    KEEL_CHECK(view.viewport() == Rect(0.0f, 0.0f, 600.0f, 600.0f));
    KEEL_CHECK(view.content().bounds() == Rect(0.0f, 0.0f, 600.0f, 600.0f));
    KEEL_CHECK(view.scrollbarThumb().isEmpty() && view.horizontalScrollbarThumb().isEmpty());
    // Wider only: the down bar alone, and the content as wide as what is left of the view.
    resize(600.0f, 150.0f);
    KEEL_CHECK(!view.gutter(false).isEmpty() && view.gutter(true).isEmpty());
    KEEL_CHECK_NEAR(view.content().bounds().width, 600.0f - ScrollView::kGutter, 1e-3f);
    KEEL_CHECK_FALSE(view.horizontallyScrollable());
    // A tilt then asks for an axis the view does not scroll, and passes on to what is outside it.
    rig.scene.pointer(notch(two.at(20.0f, 12.0f), 0.0f, 1.0f));
    KEEL_CHECK_EQ(two.sink->wheels, 1);
    KEEL_CHECK_EQ(view.horizontalOffset(), 0.0f);
    // Taller only: the across bar alone, and the content as tall as what is left of the view.
    resize(250.0f, 650.0f);
    KEEL_CHECK(view.gutter(false).isEmpty() && !view.gutter(true).isEmpty());
    KEEL_CHECK_NEAR(view.content().bounds().width, natural, 1e-3f);
    KEEL_CHECK_NEAR(view.content().bounds().height, 650.0f - ScrollView::kGutter, 1e-3f);
    KEEL_CHECK_FALSE(view.scrollable());
    // The content's own minimum width is its natural width's floor, as a product declares its
    // layout's width; growing the view keeps the offsets inside what is left to scroll.
    view.content().layoutStyle().minWidth = 500.0f;
    view.content().requestLayout();
    resize(200.0f, 120.0f);
    KEEL_CHECK_NEAR(view.contentWidth(), 500.0f, 1e-3f);
    view.setHorizontalOffset(1.0e6f);
    view.setScrollOffset(1.0e6f);
    KEEL_CHECK_NEAR(view.horizontalOffset(), 500.0f - view.viewport().width, 1e-3f);
    resize(450.0f, 300.0f);
    KEEL_CHECK(view.horizontalOffset() <= view.maxHorizontalScroll() + 1e-3f);
    KEEL_CHECK(view.scrollOffset() <= view.maxScroll() + 1e-3f);
    // Turned off again, it is a vertical view: the content as wide as the view, nothing across.
    view.setHorizontalScrolling(false);
    rig.scene.layoutIfNeeded();
    KEEL_CHECK_EQ(view.horizontalOffset(), 0.0f);
    KEEL_CHECK_NEAR(view.content().bounds().width, 450.0f, 1e-3f);
    KEEL_CHECK(view.childClip() == view.localBounds());
}

// A view that latches the wheel keeps it for Scene::kWheelLatchSeconds after each notch it takes: a
// knob and a menu that the scroll carries under a resting pointer do not change on the next notch,
// and do once the wheel has rested. Keel's Dropdown is final, so no product could hold its wheel
// back itself; the scene does it for every control (Spectral Scrambler, KEEL_AUDIT.md 2.8).
KEEL_TEST(ui_widgets_a_latching_scroll_view_keeps_the_wheel_from_a_knob_and_a_menu_it_brings_under_the_pointer) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    rig.scene.setSize({300.0f, 200.0f});
    ScrollView& view = rig.scene.root().emplace<ScrollView>();
    view.setHorizontalScrolling(true);
    view.setLatchesWheel(true);
    view.layoutStyle().width = 240.0f;
    view.layoutStyle().height = 150.0f;
    view.content().layoutStyle().gap = 6.0f;
    for (int i = 0; i < 4; ++i) {
        view.content().emplace<Button>("Above");
    }
    Knob& knob = view.content().emplace<Knob>("Depth");
    knob.setValue(0.5f);
    for (int i = 0; i < 4; ++i) {
        view.content().emplace<Button>("Between");
    }
    Dropdown& menu = view.content().emplace<Dropdown>(std::vector<std::string>{"Sine", "Saw", "Pulse", "Triangle"}, 1);
    for (int i = 0; i < 6; ++i) {
        view.content().emplace<Button>("Below");
    }
    rig.scene.layoutIfNeeded();
    const float step = ScrollView::kWheelStep;
    const auto isOver = [&rig](const Element& control, Point p) {
        const Element* hit = rig.scene.hitTest(p);
        return hit == &control || (hit != nullptr && control.isAncestorOf(*hit));
    };

    // Each control in turn: the view scrolled so that the control sits 20 dips below the resting
    // pointer, one notch that brings it under the pointer, and the next notch 0.2 s later.
    struct Pass {
        Point pointer; ///< where the pointer rests
        float under;   ///< the offset at which the first notch left the control under it
    };
    double clock = 1.0;
    const auto scrollPast = [&](Element& control) -> Pass {
        const float resting = 60.0f; // in the view, from its top
        view.setScrollOffset(control.bounds().y - resting - 20.0f);
        const Point p = view.toScene({control.bounds().center().x, resting});
        KEEL_CHECK(!isOver(control, p));
        rig.scene.pointer(notch(p, -1.0f, 0.0f, clock));
        const float under = view.scrollOffset();
        KEEL_CHECK(rig.scene.wheelLatch() == &view);
        KEEL_CHECK(isOver(control, p));
        rig.scene.pointer(notch(p, -1.0f, 0.0f, clock + 0.2));
        KEEL_CHECK_NEAR(view.scrollOffset(), under + step, 1e-3f); // the notch went on scrolling
        return {p, under};
    };
    const double rested = 0.2 + Scene::kWheelLatchSeconds + 0.01;

    const Pass knobPass = scrollPast(knob);
    KEEL_CHECK_EQ(knob.value(), 0.5f);
    // Once the wheel has rested, the notch is the knob's: with the knob back under the pointer, as
    // the first notch left it, it turns and the view stays where it is.
    view.setScrollOffset(knobPass.under);
    KEEL_REQUIRE(isOver(knob, knobPass.pointer));
    const float turned = knob.value();
    rig.scene.pointer(notch(knobPass.pointer, -1.0f, 0.0f, clock + rested));
    KEEL_CHECK(knob.value() < turned);
    KEEL_CHECK_EQ(view.scrollOffset(), knobPass.under);

    clock = 10.0;
    const Pass menuPass = scrollPast(menu);
    KEEL_CHECK_EQ(menu.selected(), std::size_t{1});
    view.setScrollOffset(menuPass.under);
    KEEL_REQUIRE(isOver(menu, menuPass.pointer));
    const std::size_t chosen = menu.selected();
    rig.scene.pointer(notch(menuPass.pointer, -1.0f, 0.0f, clock + rested));
    KEEL_CHECK_EQ(menu.selected(), chosen + 1);
    KEEL_CHECK_EQ(view.scrollOffset(), menuPass.under);
}

KEEL_TEST(ui_widgets_list_view_cuts_a_text_that_would_run_into_its_detail) {
    // EARTHQUAKE, 2026-09-20: in the matrix panel's destination column a parameter's name ran into
    // its group at the right - "Tuning Reference" over "Pitch". A row's text now has the row up to
    // its detail, less kDetailGap, and a longer one is cut at the end with an ellipsis; a text that
    // fits is drawn whole, and a long one with no detail is cut at the row's pad instead of being
    // clipped mid-glyph at the edge. Read back from what was drawn: no row's text may end within
    // kDetailGap of its detail, or past the row's pad when it has none. At this width the old drawing
    // ran into the details. The rows as a person
    // sees them are drawn by the software backend at 2x and written beside the test run as
    // keel_ui_widgets_actual_list_view_cut_text_2x.png, for looking at.
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    rig.scene.setSize({420.0f, 150.0f});
    ListView& list = rig.scene.root().emplace<ListView>();
    list.layoutStyle().width = 130.0f;
    list.layoutStyle().height = 140.0f;
    // The last two rows are multi-byte characters only, so a cut that walked back by bytes would land
    // inside one. With two-byte letters the shaper hides it - a stray lead byte shapes as a replacement
    // glyph no narrower than the letter, so that cut never fits first - and a full-em dash of three
    // bytes is what shows it.
    std::string accented;
    for (int k = 0; k < 24; ++k) {
        accented += "\xc3\xa9"; // U+00E9
    }
    std::string dashes;
    for (int k = 0; k < 20; ++k) {
        dashes += "\xe2\x80\x94"; // U+2014
    }
    const std::vector<ListRow> rows{ListRow{"Tuning Reference", "Pitch"}, ListRow{"Foundation Level", "Foundation"},
                                    ListRow{"Init", "Factory"}, ListRow{"A name far too long for this list to show whole", ""},
                                    ListRow{accented, "Detail"}, ListRow{dashes, "Detail"}};
    list.setRows(rows);
    rig.scene.layoutIfNeeded();
    DisplayList painted;
    static_cast<void>(rig.scene.paint(painted));

    // Each glyph command's first glyph origin in scene space, sorted into rows by height and, within a
    // row, from left to right: the text, then its detail. Where a row's text ends is that origin plus
    // the advance of the string it shows, shaped here in the list's own font: an em past the last
    // glyph, the first form of this check, failed a whole "Foundation Level" whose narrow last letter
    // kept the gap.
    struct Drawn {
        float first = 0.0f;
    };
    const auto advanceOf = [&](std::string_view shown) {
        const text::FontSpec spec = rig.scene.resolveFont(rig.scene.theme().font(theme::kFontLabel));
        GlyphRun run;
        std::vector<text::ShapedGlyph> scratch;
        return text::layoutLine(*rig.fonts, spec, shown, {0.0f, 0.0f}, run, scratch);
    };
    const auto drawnRows = [&](const DisplayList& frame) {
        const Rect box = list.sceneBounds();
        std::vector<std::vector<Drawn>> byRow(rows.size());
        for (const Command& c : frame.commands()) {
            if (c.kind != CommandKind::DrawGlyphs) {
                continue;
            }
            const GlyphRunRange& range = frame.glyphRuns()[c.geometry];
            if (range.count == 0) {
                continue;
            }
            const Point first = frame.transforms()[c.transform].apply(frame.glyphs()[range.begin].position);
            for (std::size_t i = 0; i < rows.size(); ++i) {
                const Rect r = list.rowRect(i);
                if (first.y >= box.y + r.y && first.y < box.y + r.bottom()) {
                    byRow[i].push_back(Drawn{first.x});
                }
            }
        }
        for (std::vector<Drawn>& row : byRow) {
            std::sort(row.begin(), row.end(), [](const Drawn& x, const Drawn& y) { return x.first < y.first; });
        }
        return byRow;
    };
    const Rect scene = list.sceneBounds();
    const std::vector<std::vector<Drawn>> byRow = drawnRows(painted);
    std::size_t overlaps = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        KEEL_REQUIRE(!byRow[i].empty());
        // Where the text must end: kDetailGap before its detail, or at the row's pad when it has none.
        const float limit = byRow[i].size() > 1 ? byRow[i][1].first - ListView::kDetailGap : scene.right() - ListView::kPadX;
        const float end = byRow[i].front().first + advanceOf(list.shownText(i));
        const bool clear = end <= limit + 0.01f;
        overlaps += clear ? 0u : 1u;
        std::printf("    \"%s\" shown as \"%s\": ends at %.2f, its limit %.2f%s\n", rows[i].text.c_str(),
                    std::string(list.shownText(i)).c_str(), static_cast<double>(end), static_cast<double>(limit),
                    clear ? "" : "  RUNS INTO IT");
    }
    KEEL_CHECK_EQ(overlaps, std::size_t{0});
    // What each row shows: a cut text keeps its start and ends in the ellipsis; one that fits is whole.
    const std::string_view ellipsis = "\xe2\x80\xa6";
    for (const std::size_t i : {std::size_t{0}, std::size_t{1}, std::size_t{3}, std::size_t{4}, std::size_t{5}}) {
        const std::string_view shown = list.shownText(i);
        KEEL_CHECK(shown.ends_with(ellipsis));
        const std::string_view kept = shown.substr(0, shown.size() >= ellipsis.size() ? shown.size() - ellipsis.size() : 0);
        KEEL_CHECK(!kept.empty());
        KEEL_CHECK(rows[i].text.starts_with(kept));
        KEEL_CHECK(kept.empty() || kept.back() != ' ');
        // Cut between characters: the byte after what is kept starts a character.
        KEEL_CHECK(kept.size() >= rows[i].text.size() || (static_cast<unsigned char>(rows[i].text[kept.size()]) & 0xC0u) != 0x80u);
    }
    KEEL_CHECK(list.shownText(2) == "Init");
    // The row keeps its whole name for assistive technology.
    SemanticItem item;
    KEEL_REQUIRE(list.describeItem(0, item));
    KEEL_CHECK(item.name == "Tuning Reference");
    KEEL_CHECK(item.value == "Pitch");
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(rig.nrt, options);
    KEEL_REQUIRE(renderer.ok());
    renderer.value()->setGlyphRasterizer(&rig.fonts->rasterizer());
    const image::Image shot = renderScene(rig.scene, *renderer.value(), 2.0f);
    KEEL_REQUIRE(!shot.empty());
    static_cast<void>(image::savePng(rig.nrt, "keel_ui_widgets_actual_list_view_cut_text_2x.png", shot));
    // A larger label font cuts again, though the room is the same: a cut made for the old font is
    // stale (checked before anything else moves the room, which would hide a stale cut).
    const std::string cutBefore(list.shownText(0));
    const Theme original = rig.scene.theme();
    Theme larger = original;
    ThemeFont label;
    label.sizePx = 18.0f;
    larger.setFont(theme::kFontLabel, label);
    rig.scene.setTheme(larger);
    rig.scene.layoutIfNeeded();
    static_cast<void>(rig.scene.paint(painted));
    const std::string_view cutAfter = list.shownText(0);
    std::printf("    \"Tuning Reference\" at 13 px: \"%s\"; at 18 px: \"%s\"\n", cutBefore.c_str(), std::string(cutAfter).c_str());
    KEEL_CHECK(cutAfter.ends_with(ellipsis));
    KEEL_CHECK(cutAfter.size() < cutBefore.size());
    // Back in the original font, every width from 90 to 220 dips, one at a time, so that the cut
    // passes every character of every row: a space left before the ellipsis, a cut inside a two-byte
    // character or a run into the detail would show at some width. At 130 dips alone none of the
    // first two was possible, and two faults that made them passed.
    rig.scene.setTheme(original);
    std::size_t sweptWidths = 0;
    std::size_t cuts = 0;
    std::size_t atSpaces = 0;
    std::size_t sweepFailures = 0;
    for (int width = 90; width <= 220; ++width) {
        list.layoutStyle().width = static_cast<float>(width);
        list.requestLayout();
        rig.scene.layoutIfNeeded();
        DisplayList frame;
        static_cast<void>(rig.scene.paint(frame));
        const std::vector<std::vector<Drawn>> drawn = drawnRows(frame);
        const float right = list.sceneBounds().right();
        ++sweptWidths;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const std::string_view shown = list.shownText(i);
            if (!shown.empty() && shown != rows[i].text) {
                ++cuts;
                const bool ellipsed = shown.ends_with(ellipsis);
                const std::string_view kept = shown.substr(0, ellipsed ? shown.size() - ellipsis.size() : shown.size());
                const std::string& full = rows[i].text;
                const bool boundary = kept.size() >= full.size() || (static_cast<unsigned char>(full[kept.size()]) & 0xC0u) != 0x80u;
                const bool spaced = !kept.empty() && kept.back() == ' ';
                atSpaces += kept.size() < full.size() && full[kept.size()] == ' ' ? 1u : 0u;
                const bool good = ellipsed && boundary && !spaced && full.starts_with(kept);
                sweepFailures += good ? 0u : 1u;
                if (!good) {
                    std::printf("    at %d dips row %zu shows \"%s\": ellipsis %d, between characters %d, space before it %d\n", width, i,
                                std::string(shown).c_str(), ellipsed ? 1 : 0, boundary ? 1 : 0, spaced ? 1 : 0);
                }
            }
            if (!shown.empty() && !drawn[i].empty()) {
                const float limit = drawn[i].size() > 1 ? drawn[i][1].first - ListView::kDetailGap : right - ListView::kPadX;
                const float end = drawn[i].front().first + advanceOf(shown);
                const bool clear = end <= limit + 0.01f;
                sweepFailures += clear ? 0u : 1u;
                if (!clear) {
                    std::printf("    at %d dips row %zu shows \"%s\": ends at %.2f, its limit %.2f\n", width, i, std::string(shown).c_str(),
                                static_cast<double>(end), static_cast<double>(limit));
                }
            }
        }
    }
    std::printf("    widths 90 to 220 dips: %zu widths, %zu cut rows, %zu of them cut at a space, %zu failures\n", sweptWidths, cuts,
                atSpaces, sweepFailures);
    KEEL_CHECK_EQ(sweepFailures, std::size_t{0});
    KEEL_CHECK(atSpaces > 0); // the sweep reached cuts where a space had to go
    // Wide enough, nothing is cut.
    list.layoutStyle().width = 400.0f;
    list.requestLayout();
    rig.scene.layoutIfNeeded();
    KEEL_CHECK_NEAR(list.bounds().width, 400.0f, 1e-3f);
    static_cast<void>(rig.scene.paint(painted));
    for (std::size_t i = 0; i < rows.size(); ++i) {
        KEEL_CHECK(list.shownText(i) == rows[i].text);
    }
}

// The two-axis view as a person sees it: on a panel, drawn by the software backend at 2x and written
// beside the test run as keel_ui_widgets_actual_scroll_two_axes_2x.png, scrolled part way on both
// axes. The content is cut at the viewport, each thumb runs in its own gutter, nothing else is drawn
// in a gutter - the panel shows through, whatever its colour - and the corner where the two meet is
// left alone. Checked here by pixels; the picture is for looking at.
KEEL_TEST(ui_widgets_scroll_view_draws_both_bars_in_their_gutters_and_clips_to_the_viewport) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(rig.nrt, options);
    KEEL_REQUIRE(renderer.ok());
    renderer.value()->setGlyphRasterizer(&rig.fonts->rasterizer());
    rig.scene.setSize({260.0f, 180.0f});
    Panel& panel = rig.scene.root().emplace<Panel>();
    panel.setBorder(false);
    panel.setRadius(0.0f);
    panel.layoutStyle().padding = Edges::uniform(20.0f);
    panel.layoutStyle().grow = 1.0f;
    panel.layoutStyle().alignSelf = Align::Stretch;
    TwoAxisView two(rig, &panel);
    ScrollView& view = *two.view;
    view.setHorizontalOffset(60.0f);
    view.setScrollOffset(50.0f);
    const image::Image shot = renderScene(rig.scene, *renderer.value(), 2.0f);
    KEEL_REQUIRE(!shot.empty());
    static_cast<void>(image::savePng(rig.nrt, "keel_ui_widgets_actual_scroll_two_axes_2x.png", shot));

    // The pixel at a point of the view, 2 pixels to the dip, against the panel beside the view: what
    // shows through where nothing is drawn. It is not the window's background, so a gutter painted
    // opaque in that colour would not pass for bare.
    const Point origin = view.toScene({0.0f, 0.0f});
    const auto rgba = [&shot](std::uint32_t x, std::uint32_t y) {
        const std::uint8_t* p = shot.pixel(x, y);
        return std::array<std::uint8_t, 4>{p[0], p[1], p[2], p[3]};
    };
    const std::array<std::uint8_t, 4> background = rgba(static_cast<std::uint32_t>((origin.x - 10.0f) * 2.0f),
                                                        static_cast<std::uint32_t>((origin.y - 10.0f) * 2.0f));
    KEEL_REQUIRE(rig.scene.theme().color(theme::kColorSurface) != rig.scene.theme().color(theme::kColorBackground));
    KEEL_REQUIRE(rig.scene.theme().color(theme::kColorSurface) != rig.scene.theme().color(theme::kColorSurfaceRaised));
    const auto bare = [&](float x, float y) {
        return rgba(static_cast<std::uint32_t>((origin.x + x) * 2.0f), static_cast<std::uint32_t>((origin.y + y) * 2.0f)) == background;
    };
    const Rect down = view.gutter(false);
    const Rect across = view.gutter(true);
    const Rect viewport = view.viewport();
    // Nothing but the thumbs in the gutters: their outer pixel lines, on either side of the thumbs,
    // are bare along their whole length, and so is the corner.
    int inked = 0;
    for (float y = 0.25f; y < 120.0f; y += 0.5f) {
        inked += bare(down.x + 0.25f, y) ? 0 : 1;
        inked += bare(down.right() - 0.25f, y) ? 0 : 1;
    }
    for (float x = 0.25f; x < across.right(); x += 0.5f) {
        inked += bare(x, across.y + 0.25f) ? 0 : 1;
        inked += bare(x, across.bottom() - 0.25f) ? 0 : 1;
    }
    for (float y = across.y + 0.25f; y < 120.0f; y += 0.5f) {
        for (float x = down.x + 0.25f; x < 200.0f; x += 0.5f) {
            inked += bare(x, y) ? 0 : 1;
        }
    }
    KEEL_CHECK_EQ(inked, 0);
    // The thumbs are drawn, and the tracks around them are bare.
    const Rect thumbDown = view.scrollbarThumb();
    const Rect thumbAcross = view.horizontalScrollbarThumb();
    KEEL_CHECK(!bare(thumbDown.center().x, thumbDown.center().y));
    KEEL_CHECK(!bare(thumbAcross.center().x, thumbAcross.center().y));
    KEEL_CHECK(bare(thumbDown.center().x, thumbDown.bottom() + 10.0f));
    KEEL_CHECK(bare(thumbAcross.right() + 10.0f, thumbAcross.center().y));
    // The content is drawn up to the viewport's edge and cut there: an item, which runs on under the
    // gutter, shows in the viewport's last pixel column and not in the gutter's first.
    const Rect item = two.first->sceneBounds().translated(-origin.x, -origin.y);
    const float row = item.y + item.height * 0.5f;
    KEEL_REQUIRE(item.right() > down.right() && row > 0.0f && row < viewport.bottom());
    KEEL_CHECK(!bare(viewport.right() - 0.25f, row));
    KEEL_CHECK(bare(down.x + 0.25f, row));
    std::printf("      thumbs at %.1f,%.1f %.1fx%.1f and %.1f,%.1f %.1fx%.1f; content %.1f x %.1f at %.1f,%.1f\n",
                static_cast<double>(thumbDown.x), static_cast<double>(thumbDown.y), static_cast<double>(thumbDown.width),
                static_cast<double>(thumbDown.height), static_cast<double>(thumbAcross.x), static_cast<double>(thumbAcross.y),
                static_cast<double>(thumbAcross.width), static_cast<double>(thumbAcross.height),
                static_cast<double>(view.content().bounds().width), static_cast<double>(view.content().bounds().height),
                static_cast<double>(view.content().bounds().x), static_cast<double>(view.content().bounds().y));

    // The product's own case, for looking at: rows of knobs and a menu in a window smaller than the
    // panel, part way across and down (keel_ui_widgets_actual_scroll_two_axes_knobs_2x.png). Its
    // gutters and corner are bare too.
    Rig knobsRig;
    KEEL_REQUIRE(knobsRig.fonts != nullptr);
    knobsRig.scene.setSize({300.0f, 200.0f});
    Panel& backing = knobsRig.scene.root().emplace<Panel>();
    backing.setBorder(false);
    backing.setRadius(0.0f);
    backing.layoutStyle().padding = Edges::uniform(20.0f);
    backing.layoutStyle().grow = 1.0f;
    backing.layoutStyle().alignSelf = Align::Stretch;
    ScrollView& knobs = backing.emplace<ScrollView>();
    knobs.setHorizontalScrolling(true);
    knobs.layoutStyle().width = 260.0f;
    knobs.layoutStyle().height = 160.0f;
    knobs.content().layoutStyle().padding = Edges::uniform(12.0f);
    knobs.content().layoutStyle().gap = 10.0f;
    knobs.content().emplace<Label>("A panel wider and taller than its window", theme::kFontTitle);
    const char* titles[] = {"Drive", "Tone", "Mix", "Width", "Decay", "Depth"};
    for (int r = 0; r < 3; ++r) {
        Element& knobRow = knobs.content().emplace<Element>();
        knobRow.layoutStyle().gap = 16.0f;
        for (int k = 0; k < 6; ++k) {
            Knob& knob = knobRow.emplace<Knob>(titles[k]);
            knob.setValue(static_cast<float>((r * 6 + k) % 7) / 6.0f);
        }
    }
    knobs.content().emplace<Dropdown>(std::vector<std::string>{"Sine", "Saw", "Pulse"}, 1).setTitle("Wave");
    knobsRig.scene.layoutIfNeeded();
    knobs.setHorizontalOffset(110.0f); // a knob cut by the left edge and one by the right
    knobs.setScrollOffset(70.0f);
    const image::Image panelShot = renderScene(knobsRig.scene, *renderer.value(), 2.0f);
    KEEL_REQUIRE(!panelShot.empty());
    static_cast<void>(image::savePng(knobsRig.nrt, "keel_ui_widgets_actual_scroll_two_axes_knobs_2x.png", panelShot));
    const Point at2 = knobs.toScene({0.0f, 0.0f});
    const auto bytes = [&panelShot](float sx, float sy) {
        const std::uint8_t* p = panelShot.pixel(static_cast<std::uint32_t>(sx * 2.0f), static_cast<std::uint32_t>(sy * 2.0f));
        return std::array<std::uint8_t, 4>{p[0], p[1], p[2], p[3]};
    };
    const std::array<std::uint8_t, 4> surface = bytes(at2.x - 10.0f, at2.y - 10.0f);
    int marked = 0;
    const Rect right = knobs.gutter(false).translated(at2);
    const Rect bottom = knobs.gutter(true).translated(at2);
    KEEL_REQUIRE(!right.isEmpty() && !bottom.isEmpty());
    for (float y = right.y + 0.25f; y < right.bottom(); y += 0.5f) {
        marked += bytes(right.x + 0.25f, y) == surface && bytes(right.right() - 0.25f, y) == surface ? 0 : 1;
    }
    for (float x = bottom.x + 0.25f; x < bottom.right(); x += 0.5f) {
        marked += bytes(x, bottom.y + 0.25f) == surface && bytes(x, bottom.bottom() - 0.25f) == surface ? 0 : 1;
    }
    KEEL_CHECK_EQ(marked, 0);
    std::printf("      knob panel: content %.1f x %.1f in a %.1f x %.1f viewport, at %.0f across and %.0f down\n",
                static_cast<double>(knobs.contentWidth()), static_cast<double>(knobs.contentHeight()),
                static_cast<double>(knobs.viewport().width), static_cast<double>(knobs.viewport().height),
                static_cast<double>(knobs.horizontalOffset()), static_cast<double>(knobs.scrollOffset()));
}

KEEL_TEST(ui_widgets_tabs_switch_pages_by_pointer_and_keys) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    Tabs& tabs = rig.scene.root().emplace<Tabs>();
    tabs.layoutStyle().width = 300.0f;
    tabs.layoutStyle().height = 200.0f;
    std::vector<std::size_t> changes;
    tabs.setOnChange([&changes](std::size_t index) { changes.push_back(index); });
    Element& first = tabs.addTab("Oscillator");
    Element& second = tabs.addTab("Filter");
    Element& third = tabs.addTab("Output");
    Label& a = first.emplace<Label>("A");
    second.emplace<Label>("B");
    third.emplace<Label>("C");
    rig.scene.layoutIfNeeded();
    KEEL_CHECK_EQ(tabs.tabCount(), std::size_t{3});
    KEEL_CHECK_EQ(tabs.selected(), std::size_t{0});
    KEEL_CHECK(first.visible());
    KEEL_CHECK(!second.visible());
    KEEL_CHECK(tabs.strip().bounds().height > 20.0f);
    KEEL_CHECK(a.sceneBounds().y >= tabs.strip().sceneBounds().bottom() - 1e-3f);
    KEEL_CHECK(tabs.title(1) == "Filter");
    // A press on a title selects it: the page shows, the others hide, the callback fires once.
    const Point onFilter = tabs.tabButton(1).sceneBounds().center();
    rig.scene.pointer(at(PointerKind::Down, onFilter));
    rig.scene.pointer(at(PointerKind::Up, onFilter));
    KEEL_CHECK_EQ(tabs.selected(), std::size_t{1});
    KEEL_CHECK(second.visible());
    KEEL_CHECK(!first.visible());
    KEEL_REQUIRE_EQ(changes.size(), std::size_t{1});
    KEEL_CHECK(rig.scene.focused() == &tabs.tabButton(1));
    // Keys on a focused title move the selection and the focus; Home and End jump; the ends hold.
    rig.scene.key(key(Key::Right));
    KEEL_CHECK_EQ(tabs.selected(), std::size_t{2});
    KEEL_CHECK(rig.scene.focused() == &tabs.tabButton(2));
    rig.scene.key(key(Key::Right));
    KEEL_CHECK_EQ(tabs.selected(), std::size_t{2});
    rig.scene.key(key(Key::Home));
    KEEL_CHECK_EQ(tabs.selected(), std::size_t{0});
    rig.scene.key(key(Key::End));
    KEEL_CHECK_EQ(tabs.selected(), std::size_t{2});
    rig.scene.key(key(Key::Left));
    KEEL_CHECK_EQ(tabs.selected(), std::size_t{1});
    KEEL_CHECK_EQ(changes.size(), std::size_t{5});
    // Space on a focused title selects it; a programmatic selection is silent; a hidden page's
    // children are no tab stops.
    rig.scene.setFocus(&tabs.tabButton(0));
    rig.scene.key(key(Key::Space));
    KEEL_CHECK_EQ(tabs.selected(), std::size_t{0});
    KEEL_CHECK_EQ(changes.size(), std::size_t{6});
    tabs.setSelected(1);
    KEEL_CHECK_EQ(changes.size(), std::size_t{6});
    KEEL_CHECK(second.visible());
    Button& hidden = third.emplace<Button>("Hidden");
    rig.scene.layoutIfNeeded();
    rig.scene.setFocus(&tabs.tabButton(2));
    KEEL_CHECK(rig.scene.focusNext());
    KEEL_CHECK(rig.scene.focused() != &hidden);
    // Semantics: three tabs, the selected one checked.
    SemanticTree tree;
    rig.scene.semantics(tree);
    int tabsSeen = 0;
    bool filterChecked = false;
    for (const SemanticNode& node : tree.nodes) {
        if (node.role == SemanticRole::Tab) {
            ++tabsSeen;
            if (node.name == "Filter") {
                filterChecked = node.checked;
            }
        }
    }
    KEEL_CHECK_EQ(tabsSeen, 3);
    KEEL_CHECK(filterChecked);
}

KEEL_TEST(ui_widgets_text_area_edits_lines_and_keeps_a_history) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    TextArea& area = rig.scene.root().emplace<TextArea>("alpha beta\ngamma");
    area.setPreferredSize({200.0f, 80.0f});
    area.setPlaceholder("Notes");
    std::vector<std::string> changes;
    std::string submitted;
    area.setOnChange([&](std::string_view t) { changes.emplace_back(t); });
    area.setOnSubmit([&](std::string_view t) { submitted = std::string(t); });
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(area.bounds().width == 200.0f);
    KEEL_CHECK(area.bounds().height == 80.0f);
    KEEL_CHECK_EQ(area.lineCount(), std::size_t{2});
    KEEL_CHECK_EQ(area.caret(), std::size_t{0});
    KEEL_CHECK_EQ(area.line(0).begin, std::size_t{0});
    KEEL_CHECK_EQ(area.line(0).end, std::size_t{10});
    KEEL_CHECK_FALSE(area.line(0).wrapped);
    KEEL_CHECK_EQ(area.line(1).begin, std::size_t{11});
    KEEL_CHECK_EQ(area.line(1).end, std::size_t{16});

    // Enter breaks the line, typing lands at the caret, Up and Down keep the column, Home and End
    // work on the line and on the text with the shortcut modifier.
    rig.scene.setFocus(&area);
    KEEL_CHECK(area.focused());
    KEEL_CHECK(rig.scene.animating());
    rig.scene.key(shortcut(Key::End));
    KEEL_CHECK_EQ(area.caret(), std::size_t{16});
    KEEL_CHECK_EQ(area.caretLine(), std::size_t{1});
    rig.scene.key(key(Key::Enter));
    KEEL_CHECK(area.text() == "alpha beta\ngamma\n");
    KEEL_CHECK_EQ(area.lineCount(), std::size_t{3});
    KEEL_CHECK_EQ(area.caretLine(), std::size_t{2});
    rig.scene.key(typed("d"));
    rig.scene.key(typed("e"));
    rig.scene.key(typed("l"));
    KEEL_CHECK(area.text() == "alpha beta\ngamma\ndel");
    KEEL_CHECK_EQ(changes.size(), std::size_t{4});
    rig.scene.key(key(Key::Up));
    KEEL_CHECK_EQ(area.caretLine(), std::size_t{1});
    KEEL_CHECK(area.caret() >= 12 && area.caret() <= 15); // near the column of "del" in "gamma"
    rig.scene.key(key(Key::Up));
    KEEL_CHECK_EQ(area.caretLine(), std::size_t{0});
    KEEL_CHECK(area.caret() >= 1 && area.caret() <= 4);
    rig.scene.key(key(Key::Up)); // above the first line: its start
    KEEL_CHECK_EQ(area.caret(), std::size_t{0});
    rig.scene.key(key(Key::Down));
    KEEL_CHECK_EQ(area.caret(), std::size_t{11});
    rig.scene.key(key(Key::End));
    KEEL_CHECK_EQ(area.caret(), std::size_t{16});
    rig.scene.key(key(Key::Home));
    KEEL_CHECK_EQ(area.caret(), std::size_t{11});
    rig.scene.key(shortcut(Key::Home));
    KEEL_CHECK_EQ(area.caret(), std::size_t{0});

    // Shift extends across lines; Backspace at a line's start joins it to the previous one; the
    // shortcut deletes a word.
    rig.scene.key(key(Key::Down, true));
    KEEL_CHECK(area.selectedText() == "alpha beta\n");
    rig.scene.key(key(Key::Right));
    KEEL_CHECK_EQ(area.caret(), std::size_t{11});
    KEEL_CHECK_FALSE(area.hasSelection());
    rig.scene.key(key(Key::Backspace));
    KEEL_CHECK(area.text() == "alpha betagamma\ndel");
    KEEL_CHECK_EQ(area.lineCount(), std::size_t{2});
    rig.scene.key(shortcut(Key::Backspace));
    KEEL_CHECK(area.text() == "alpha gamma\ndel");
    KEEL_CHECK_EQ(changes.size(), std::size_t{6});

    // Undo takes the edits back in order, the typed letters as one; redo replays them.
    KEEL_CHECK(area.canUndo());
    rig.scene.key(shortcut(Key::Z));
    KEEL_CHECK(area.text() == "alpha betagamma\ndel");
    KEEL_CHECK_EQ(area.caret(), std::size_t{10});
    rig.scene.key(shortcut(Key::Z));
    KEEL_CHECK(area.text() == "alpha beta\ngamma\ndel");
    KEEL_CHECK_EQ(area.caret(), std::size_t{11});
    rig.scene.key(shortcut(Key::Z));
    KEEL_CHECK(area.text() == "alpha beta\ngamma\n");
    KEEL_CHECK_EQ(area.caret(), std::size_t{17});
    rig.scene.key(shortcut(Key::Z));
    KEEL_CHECK(area.text() == "alpha beta\ngamma");
    KEEL_CHECK_FALSE(area.canUndo());
    KEEL_CHECK_FALSE(area.undo());
    KEEL_CHECK_EQ(changes.size(), std::size_t{10});
    rig.scene.key(shortcut(Key::Y));
    KEEL_CHECK(area.text() == "alpha beta\ngamma\n");
    rig.scene.key(shortcut(Key::Y));
    KEEL_CHECK(area.text() == "alpha beta\ngamma\ndel");
    KEEL_CHECK_EQ(area.caret(), std::size_t{20});
    KeyEvent redoToo = shortcut(Key::Z);
    redoToo.modifiers.shift = true;
    rig.scene.key(redoToo);
    KEEL_CHECK(area.text() == "alpha betagamma\ndel");
    KEEL_CHECK(area.canRedo());
    KEEL_CHECK_EQ(changes.size(), std::size_t{13});

    // The clipboard carries line breaks; setText is silent and drops the history; pasted text is
    // normalised: Windows and old Mac line endings, tabs as spaces, other controls dropped.
    area.setText("one\ntwo");
    KEEL_CHECK_EQ(changes.size(), std::size_t{13});
    KEEL_CHECK_FALSE(area.canUndo());
    KEEL_CHECK_EQ(area.caret(), std::size_t{0});
    rig.scene.key(shortcut(Key::A));
    rig.scene.key(shortcut(Key::C));
    KEEL_CHECK(rig.scene.clipboardText() == "one\ntwo");
    rig.scene.key(shortcut(Key::End));
    rig.scene.key(shortcut(Key::V));
    KEEL_CHECK(area.text() == "one\ntwoone\ntwo");
    KEEL_CHECK_EQ(area.lineCount(), std::size_t{3});
    rig.scene.key(shortcut(Key::A));
    rig.scene.key(shortcut(Key::X));
    KEEL_CHECK(area.text().empty());
    KEEL_CHECK(rig.scene.clipboardText() == "one\ntwoone\ntwo");
    area.insertText("a\r\nb\rc\td\001e");
    KEEL_CHECK(area.text() == "a\nb\nc    de");
    KEEL_CHECK_EQ(area.lineCount(), std::size_t{3});

    // Read-only refuses every edit and still selects and copies.
    area.setReadOnly(true);
    rig.scene.key(typed("z"));
    rig.scene.key(key(Key::Backspace));
    rig.scene.key(key(Key::Enter));
    KEEL_CHECK(area.text() == "a\nb\nc    de");
    rig.scene.key(shortcut(Key::A));
    rig.scene.key(shortcut(Key::C));
    KEEL_CHECK(rig.scene.clipboardText() == "a\nb\nc    de");
    rig.scene.key(shortcut(Key::X));
    KEEL_CHECK(area.text() == "a\nb\nc    de");
    KEEL_CHECK_FALSE(area.undo());
    area.setReadOnly(false);

    // Ctrl+Enter submits; Tab and Escape are left to the ancestors.
    rig.scene.key(shortcut(Key::Enter));
    KEEL_CHECK(submitted == "a\nb\nc    de");
    KEEL_CHECK_FALSE(area.onKey(key(Key::Tab)));
    KEEL_CHECK_FALSE(area.onKey(key(Key::Escape)));

    // Semantics carry the placeholder as the name and the text as the value; an empty editor
    // paints its placeholder.
    SemanticTree tree;
    rig.scene.semantics(tree);
    KEEL_REQUIRE(!tree.nodes.empty());
    KEEL_CHECK(tree.nodes[0].role == SemanticRole::TextField);
    KEEL_CHECK(tree.nodes[0].name == "Notes");
    KEEL_CHECK(tree.nodes[0].value == "a\nb\nc    de");
    area.setText("");
    DisplayList list;
    static_cast<void>(rig.scene.paint(list));
    bool glyphs = false;
    for (const Command& c : list.commands()) {
        glyphs = glyphs || c.kind == CommandKind::DrawGlyphs;
    }
    KEEL_CHECK(glyphs);
}

KEEL_TEST(ui_widgets_text_area_wraps_scrolls_and_places_the_caret) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    TextArea& area = rig.scene.root().emplace<TextArea>();
    area.setPreferredSize({200.0f, 60.0f}); // a 184 x 52 text box: three lines of 16 px
    std::string text;
    for (int i = 0; i < 6; ++i) {
        text += "The quick brown fox jumps over the lazy dog\n";
    }
    text += "end";
    area.setText(text);
    rig.scene.layoutIfNeeded();
    const float lh = area.lineHeight();
    KEEL_CHECK(lh >= 14.0f && lh <= 20.0f);

    // Every paragraph wraps at a space (the space stays on the upper line); the last line ends the
    // text; without wrapping every paragraph is one line.
    KEEL_CHECK(area.lineCount() > std::size_t{7});
    const TextArea::LineRange l0 = area.line(0);
    KEEL_CHECK(l0.wrapped);
    KEEL_CHECK(l0.end > 0 && area.text()[l0.end - 1] == ' ');
    KEEL_CHECK_EQ(area.line(1).begin, l0.end);
    const std::size_t lines = area.lineCount();
    KEEL_CHECK_EQ(area.line(lines - 1).end, text.size());
    KEEL_CHECK_FALSE(area.line(lines - 1).wrapped);
    KEEL_CHECK(area.scrollable());
    area.setWordWrap(false);
    KEEL_CHECK_EQ(area.lineCount(), std::size_t{7});
    area.setWordWrap(true);
    KEEL_CHECK_EQ(area.lineCount(), lines);

    // setText leaves the view at the top with the caret at the start; the caret's moves scroll the
    // view to keep it in sight.
    KEEL_CHECK(area.scrollOffset() == 0.0f);
    KEEL_CHECK_EQ(area.caret(), std::size_t{0});
    KEEL_CHECK(area.caretPosition().x == 8.0f);
    KEEL_CHECK(area.caretPosition().y == 4.0f);
    rig.scene.setFocus(&area);
    rig.scene.key(shortcut(Key::End));
    KEEL_CHECK_EQ(area.caretLine(), lines - 1);
    KEEL_CHECK(area.scrollOffset() > 0.0f);
    KEEL_CHECK(std::fabs(area.scrollOffset() - area.maxScroll()) < 0.01f);
    rig.scene.key(shortcut(Key::Home));
    KEEL_CHECK(area.scrollOffset() == 0.0f);

    // End on a wrapped line keeps the caret on it; Down then Home puts the same offset on the next
    // line; Left from there is the upper line again.
    rig.scene.key(key(Key::End));
    KEEL_CHECK_EQ(area.caret(), l0.end);
    KEEL_CHECK_EQ(area.caretLine(), std::size_t{0});
    rig.scene.key(key(Key::Down));
    KEEL_CHECK_EQ(area.caretLine(), std::size_t{1});
    rig.scene.key(key(Key::Home));
    KEEL_CHECK_EQ(area.caret(), l0.end);
    KEEL_CHECK_EQ(area.caretLine(), std::size_t{1});
    rig.scene.key(key(Key::Left));
    KEEL_CHECK_EQ(area.caret(), l0.end - 1);
    KEEL_CHECK_EQ(area.caretLine(), std::size_t{0});

    // Page keys move by the viewport; the wheel scrolls without moving the caret.
    rig.scene.key(key(Key::PageDown));
    KEEL_CHECK(area.caretLine() >= std::size_t{3});
    rig.scene.key(key(Key::PageUp));
    KEEL_CHECK_EQ(area.caretLine(), std::size_t{0});
    const Rect b = area.sceneBounds();
    PointerEvent wheel = at(PointerKind::Wheel, b.center(), PointerButton::None);
    wheel.wheelY = -1.0f; // towards the user: down the text
    rig.scene.pointer(wheel);
    KEEL_CHECK(std::fabs(area.scrollOffset() - 3.0f * lh) < 0.01f);
    KEEL_CHECK_EQ(area.caretLine(), std::size_t{0});
    area.setScrollOffset(0.0f);

    // The pointer places the caret on the line under it, a drag selects across lines, a double
    // click selects the word and a triple click the paragraph.
    const Point origin{b.x + 8.0f, b.y + 4.0f};
    rig.scene.pointer(at(PointerKind::Down, {origin.x + 1.0f, origin.y + 1.5f * lh}));
    KEEL_CHECK_EQ(area.caret(), l0.end);
    KEEL_CHECK_EQ(area.caretLine(), std::size_t{1});
    rig.scene.pointer(at(PointerKind::Move, {origin.x + 1.0f, origin.y + 2.5f * lh}, PointerButton::None));
    KEEL_CHECK_EQ(area.selectionStart(), l0.end);
    KEEL_CHECK_EQ(area.selectionEnd(), area.line(2).begin);
    rig.scene.pointer(at(PointerKind::Up, {origin.x + 1.0f, origin.y + 2.5f * lh}));
    PointerEvent dbl = at(PointerKind::Down, {origin.x + 2.0f, origin.y + 0.5f * lh});
    dbl.clickCount = 2;
    rig.scene.pointer(dbl);
    rig.scene.pointer(at(PointerKind::Up, dbl.scenePosition));
    KEEL_CHECK(area.selectedText() == "The");
    PointerEvent triple = dbl;
    triple.clickCount = 3;
    rig.scene.pointer(triple);
    rig.scene.pointer(at(PointerKind::Up, triple.scenePosition));
    KEEL_CHECK(area.selectedText() == "The quick brown fox jumps over the lazy dog");
    KEEL_CHECK_EQ(area.offsetAt({9.0f, 5.0f}), std::size_t{0});
    KEEL_CHECK(rig.scene.cursor() == Cursor::IBeam);

    // A press on the scrollbar's track pages the view.
    const Rect thumb = area.scrollbarThumb();
    KEEL_CHECK(!thumb.isEmpty());
    const Point track{b.x + thumb.center().x, b.y + thumb.bottom() + 10.0f};
    rig.scene.pointer(at(PointerKind::Down, track));
    rig.scene.pointer(at(PointerKind::Up, track));
    KEEL_CHECK(std::fabs(area.scrollOffset() - 52.0f) < 0.01f);
    KEEL_CHECK(area.selectedText() == "The quick brown fox jumps over the lazy dog"); // the press was no placement
}

KEEL_TEST(ui_widgets_path_field_browses_and_takes_a_dropped_file) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    DialogHost host;
    rig.scene.setHost(&host);
    PathField& field = rig.scene.root().emplace<PathField>();
    field.setPlaceholder("Impulse response");
    field.setFilters({FileFilter{"Audio", {"wav", "aiff"}}});
    field.setDialogTitle("Choose an impulse response");
    std::vector<std::string> chosen;
    field.setOnChoose([&](std::string_view p) { chosen.emplace_back(p); });
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(field.path().empty());
    KEEL_CHECK(field.browseButton().enabled()); // the host has dialogs

    // The button asks the host, and the answer arrives later and fires the callback once.
    field.browseButton().activate();
    KEEL_REQUIRE_EQ(host.requests.size(), std::size_t{1});
    KEEL_CHECK(host.requests[0].title == "Choose an impulse response");
    KEEL_CHECK(host.requests[0].kind == FileDialogKind::OpenFile);
    KEEL_REQUIRE_EQ(host.requests[0].filters.size(), std::size_t{1});
    KEEL_CHECK(host.requests[0].filters[0].extensions[0] == "wav");
    KEEL_CHECK(chosen.empty());
    host.answer({"C:\\audio\\Hall.wav"});
    KEEL_REQUIRE_EQ(chosen.size(), std::size_t{1});
    KEEL_CHECK(field.path() == "C:\\audio\\Hall.wav");
    KEEL_CHECK(field.tooltip() == "C:\\audio\\Hall.wav");

    // The dialog opens where the current path is, and cancelling changes nothing.
    field.browseButton().activate();
    KEEL_REQUIRE_EQ(host.requests.size(), std::size_t{2});
    KEEL_CHECK(host.requests[1].startDirectory == "C:\\audio");
    host.answer({});
    KEEL_CHECK_EQ(chosen.size(), std::size_t{1});
    KEEL_CHECK(field.path() == "C:\\audio\\Hall.wav");

    // setPath is silent.
    field.setPath("C:\\audio\\Plate.wav");
    KEEL_CHECK_EQ(chosen.size(), std::size_t{1});

    // The filters decide which dropped files it takes; the box lights up while it would take one.
    KEEL_CHECK(field.accepts("C:\\audio\\Room.WAV")); // the extension is matched without case
    KEEL_CHECK(field.accepts("C:\\audio\\Room.aiff"));
    KEEL_CHECK_FALSE(field.accepts("C:\\audio\\Notes.txt"));
    KEEL_CHECK_FALSE(field.accepts("C:\\audio\\Room"));
    const std::vector<std::string> wav{"C:\\audio\\Room.wav"};
    const std::vector<std::string> text{"C:\\audio\\Notes.txt"};
    const Point over = field.sceneBounds().center();
    KEEL_CHECK_FALSE(rig.scene.drop(dragging(DropKind::Over, over, text)));
    KEEL_CHECK(rig.scene.dropTarget() == nullptr);
    KEEL_CHECK(rig.scene.drop(dragging(DropKind::Over, over, wav)));
    KEEL_CHECK(rig.scene.dropTarget() == &field);
    KEEL_CHECK(field.dropHovered());
    KEEL_CHECK(rig.scene.drop(dragging(DropKind::Drop, over, wav)));
    KEEL_CHECK(field.path() == "C:\\audio\\Room.wav");
    KEEL_REQUIRE_EQ(chosen.size(), std::size_t{2});
    KEEL_CHECK(chosen[1] == "C:\\audio\\Room.wav");
    KEEL_CHECK_FALSE(field.dropHovered());

    // A disabled field takes nothing.
    field.setEnabled(false);
    KEEL_CHECK_FALSE(rig.scene.drop(dragging(DropKind::Over, over, wav)));
    field.setEnabled(true);

    // A long path is drawn from its tail, so the file name survives; a short one is drawn whole.
    field.setPath("C:\\a very long directory name\\deeper still\\and deeper again\\Room.wav");
    DisplayList list;
    static_cast<void>(rig.scene.paint(list));
    KEEL_CHECK(field.textBox().width > 0.0f);

    // Semantics name the field by its placeholder and carry the path as the value.
    SemanticTree tree;
    rig.scene.semantics(tree);
    bool found = false;
    for (const SemanticNode& node : tree.nodes) {
        if (node.role == SemanticRole::TextField && node.name == "Impulse response") {
            found = true;
            KEEL_CHECK(node.value == field.path());
        }
    }
    KEEL_CHECK(found);

    // Without dialogs the button is dead, and dropping is the only way in.
    host.dialogs = false;
    PathField& second = rig.scene.root().emplace<PathField>();
    rig.scene.layoutIfNeeded();
    KEEL_CHECK_FALSE(second.browseButton().enabled());
    second.browse();
    KEEL_CHECK_EQ(host.requests.size(), std::size_t{2}); // nothing was asked
    KEEL_CHECK(rig.scene.drop(dragging(DropKind::Over, second.sceneBounds().center(), wav)));
    rig.scene.setHost(nullptr);
}

KEEL_TEST(ui_widgets_gallery_screenshots) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(rig.nrt, options);
    KEEL_REQUIRE(renderer.ok());
    renderer.value()->setGlyphRasterizer(&rig.fonts->rasterizer());

    Scene& scene = rig.scene;
    constexpr float kGalleryHeight = 392.0f;
    scene.setSize({420.0f, kGalleryHeight});
    Panel& panel = scene.root().emplace<Panel>();
    panel.setId("gallery");
    LayoutStyle ps;
    ps.direction = FlexDirection::Column;
    ps.padding = Edges::uniform(12.0f);
    ps.gap = 10.0f;
    ps.grow = 1.0f;
    ps.alignSelf = Align::Stretch;
    panel.setLayout(ps);
    panel.emplace<Label>("Keel widgets", theme::kFontTitle);
    Element& row = panel.emplace<Element>();
    row.layoutStyle().gap = 12.0f;
    row.layoutStyle().alignItems = Align::Center;
    row.emplace<Button>("Run");
    Button& disabled = row.emplace<Button>("Disabled");
    disabled.setEnabled(false);
    Toggle& toggle = row.emplace<Toggle>("Bypass", true);
    toggle.setChecked(true);
    Slider& slider = row.emplace<Slider>(false);
    slider.setValue(0.6f);
    slider.layoutStyle().grow = 1.0f;
    Element& knobs = panel.emplace<Element>();
    knobs.layoutStyle().gap = 16.0f;
    knobs.layoutStyle().alignItems = Align::Start;
    const char* names[] = {"Drive", "Cutoff", "Reso", "Mix"};
    const float values[] = {0.0f, 0.35f, 0.7f, 1.0f};
    for (int i = 0; i < 4; ++i) {
        Knob& knob = knobs.emplace<Knob>(names[i]);
        knob.setValue(values[i]);
        knob.setFormatter([](float v) {
            char text[16];
            std::snprintf(text, sizeof(text), "%.0f %%", static_cast<double>(v * 100.0f));
            return std::string(text);
        });
    }
    Meter& meter = knobs.emplace<Meter>(2);
    meter.layoutStyle().height = 80.0f;
    Dropdown& waveform = knobs.emplace<Dropdown>(std::vector<std::string>{"Sine", "Saw", "Pulse", "Triangle"}, 1);
    waveform.setTitle("Wave");
    Tabs& tabs = panel.emplace<Tabs>();
    tabs.layoutStyle().grow = 1.0f;
    Element& presetsPage = tabs.addTab("Presets");
    Element& structurePage = tabs.addTab("Structure");
    Element& aboutPage = tabs.addTab("About");
    aboutPage.emplace<Label>("A gallery of the widget set");
    // The tree and the table share a page of their own, so the pages that already have reference
    // images keep the shape those images were taken of.
    Element& structure = structurePage.emplace<Element>();
    structure.layoutStyle().gap = 12.0f;
    structure.layoutStyle().alignItems = Align::Start;
    TreeView& tree = structure.emplace<TreeView>();
    tree.layoutStyle().width = 150.0f;
    tree.layoutStyle().height = 108.0f;
    {
        TreeNode basses;
        basses.text = "Basses";
        basses.expanded = true;
        basses.children.push_back(TreeNode{"Sub", "2", {}, false, false, 0});
        basses.children.push_back(TreeNode{"Reese", "4", {}, false, false, 0});
        TreeNode pads;
        pads.text = "Pads";
        pads.children.push_back(TreeNode{"Glass", "3", {}, false, false, 0});
        tree.setNodes({std::move(basses), std::move(pads)});
        tree.setSelected({0, 1});
    }
    TableView& table = structure.emplace<TableView>();
    table.layoutStyle().width = 224.0f;
    table.layoutStyle().height = 108.0f;
    table.setRowHeight(20.0f);
    table.setColumns({TableColumn{"Source", 62.0f, false, ColumnAlign::Left},
                      TableColumn{"Destination", 1.0f, true, ColumnAlign::Left},
                      TableColumn{"Depth", 52.0f, false, ColumnAlign::Right}});
    table.setRows({TableRow{{"LFO 1", "Cutoff", "+35 %"}, true, 0},
                   TableRow{{"Env 2", "Gain", "-12 %"}, true, 0},
                   TableRow{{"Macro", "Spread", "+8 %"}, true, 0},
                   TableRow{{"Vel", "Attack", "0 %"}, false, 0}});
    table.setSelected(1);
    Element& fields = presetsPage.emplace<Element>();
    fields.layoutStyle().gap = 12.0f;
    fields.layoutStyle().alignItems = Align::Start;
    Element& column = fields.emplace<Element>();
    column.layoutStyle().direction = FlexDirection::Column;
    column.layoutStyle().gap = 8.0f;
    TextField& field = column.emplace<TextField>("Warm pad");
    field.setCaret(5);
    field.setCaret(8, true); // "pad" selected
    TextField& empty = column.emplace<TextField>();
    empty.setPlaceholder("Preset name");
    TextArea& notes = column.emplace<TextArea>("Warm analogue pad with a slow attack and a wide chorus.");
    notes.setPreferredSize({200.0f, 56.0f});
    PathField& sample = column.emplace<PathField>("C:\\Samples\\Choir\\Alto C3.wav");
    sample.setPlaceholder("Sample");
    ListView& presetList = fields.emplace<ListView>();
    presetList.setRowHeight(20.0f);
    presetList.setPreferredSize({200.0f, 104.0f});
    std::vector<ListRow> rows;
    rows.push_back(ListRow{"Factory", std::string(), true});
    for (const char* name : {"Init", "Pluck", "Pad"}) {
        rows.push_back(ListRow{name, "Factory", false});
    }
    rows.push_back(ListRow{"User", std::string(), true});
    for (const char* name : {"Bass", "Bell", "Choir"}) {
        rows.push_back(ListRow{name, std::string(), false});
    }
    presetList.setRows(std::move(rows));
    presetList.setSelected(3);
    const float levels[2] = {0.7f, 0.25f};
    static_cast<void>(scene.frame(0.0));
    meter.setLevels(levels);
    scene.setFocus(scene.find("gallery")->child(1).childCount() > 0 ? &scene.find("gallery")->child(1).child(0) : nullptr);
    // 0.2 s of animation in two frames rather than one: a frame advances at most
    // Scene::kMaxFrameStep, so a single step of 0.2 would animate half as much and every reference
    // image below would be a picture of a meter 4 dB louder than the one they were taken from.
    static_cast<void>(scene.frame(0.1));
    static_cast<void>(scene.frame(0.2));

    const bool update = std::getenv("KEEL_UPDATE_REFERENCES") != nullptr;
    struct Case {
        const char* name;
        float scale;
        std::size_t tab;
        float depth = 0.0f;
        bool light = false;
    };
    const Theme baseTheme = scene.theme();
    // The structure page has a shot of its own: a reference image that never shows the tree or the
    // table would prove nothing about either. The last case is the same page at full depth
    // (`metric.depth` = 1), which is the only thing that pins how the dimensional style looks; the
    // three before it are at the default depth of zero and must not move beyond the comparison's
    // tolerance. They did move inside it: the dimensional style (1cdf739) shifted the depth-zero
    // knob faces by one or two levels, and the references retaken on 2026-09-23, for the dimmed
    // text of disabled buttons, carry that shift too. The two dimensional references were retaken
    // on 2026-09-24, when the knob's pointer went back to the text colour; above the tolerance they
    // changed only at the four pointers.
    for (const Case& c : {Case{"gallery_1x.png", 1.0f, 0}, Case{"gallery_2x.png", 2.0f, 0},
                          Case{"gallery_structure_1x.png", 1.0f, 1},
                          Case{"gallery_dimensional_2x.png", 2.0f, 0, 1.0f},
                          Case{"gallery_dimensional_light_2x.png", 2.0f, 0, 1.0f, true}}) {
        Theme themed = c.light ? Theme::defaultLight() : baseTheme;
        themed.setMetric(theme::kMetricDepth, c.depth);
        scene.setTheme(themed);
        tabs.setSelected(c.tab);
        // The clock is deliberately not advanced per case: every pass calls frame() with the same
        // absolute time, so only the first pass animates anything and the rest tick with dt 0. That
        // is how every reference image below was taken, and it is what keeps five renders of one
        // scene comparable - a meter decaying case by case would make each image a different
        // picture of the same widget set. The 0.3 s the first pass is worth is spent before the
        // loop, in steps no larger than Scene::kMaxFrameStep.
        static_cast<void>(scene.frame(0.3));
        DisplayList list;
        static_cast<void>(scene.paint(list));
        const auto width = static_cast<std::uint32_t>(420.0f * c.scale);
        const auto height = static_cast<std::uint32_t>(kGalleryHeight * c.scale);
        auto target = renderer.value()->createOffscreenTarget(width, height);
        KEEL_REQUIRE(target.ok());
        gpu::RenderParams params;
        params.scale = c.scale;
        params.clearColor = scene.theme().color(theme::kColorBackground);
        KEEL_REQUIRE(renderer.value()->render(list, *target.value(), params).ok());
        auto pixels = renderer.value()->readback(*target.value());
        KEEL_REQUIRE(pixels.ok());
        const image::Image& actual = pixels.value();
        const std::string actualPath = std::string("keel_ui_widgets_actual_") + c.name;
        static_cast<void>(image::savePng(rig.nrt, actualPath.c_str(), actual));
        const std::string refPath = std::string(KEEL_UI_WIDGETS_TEST_DIR) + "/references/" + c.name;
        auto reference = image::load(rig.nrt, refPath.c_str());
        if (!reference.ok()) {
            if (update) {
                KEEL_REQUIRE(image::savePng(rig.nrt, refPath.c_str(), actual).ok());
                continue;
            }
            std::printf("missing reference %s (run with KEEL_UPDATE_REFERENCES=1 to create it)\n", refPath.c_str());
            KEEL_CHECK(false);
            continue;
        }
        const image::Difference d = image::compare(reference.value(), actual, 2);
        const bool same = d.comparable && d.maxChannelDelta <= 12 && d.differingFraction <= 0.005;
        KEEL_CHECK(same);
        if (!same) {
            std::printf("%s: max delta %u, differing %.4f%%\n", c.name, d.maxChannelDelta, d.differingFraction * 100.0);
            if (update) {
                KEEL_REQUIRE(image::savePng(rig.nrt, refPath.c_str(), actual).ok());
            }
        }
        scene.root().requestPaint();
    }
}

KEEL_TEST(ui_widgets_tree_view_opens_selects_and_walks_with_the_keyboard) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    TreeView& tree = rig.scene.root().emplace<TreeView>();
    std::vector<TreeNode> nodes;
    TreeNode basses;
    basses.text = "Basses";
    basses.tag = 1;
    basses.children.push_back(TreeNode{"Sub", "", {}, false, false, 11});
    basses.children.push_back(TreeNode{"Reese", "", {}, false, false, 12});
    TreeNode pads;
    pads.text = "Pads";
    pads.tag = 2;
    pads.children.push_back(TreeNode{"Glass", "", {}, false, false, 21});
    nodes.push_back(std::move(basses));
    nodes.push_back(std::move(pads));
    tree.setNodes(std::move(nodes));
    rig.scene.layoutIfNeeded();

    // Closed, only the roots are rows, and both carry a disclosure.
    KEEL_REQUIRE_EQ(tree.list().rowCount(), std::size_t{2});
    KEEL_CHECK(tree.list().rows()[0].expandable);
    KEEL_CHECK_FALSE(tree.list().rows()[0].expanded);
    KEEL_CHECK_EQ(tree.list().rows()[0].depth, std::uint16_t{0});

    // Opening one brings its children in, indented, and leaves the other alone.
    tree.setExpanded({0}, true);
    KEEL_REQUIRE_EQ(tree.list().rowCount(), std::size_t{4});
    KEEL_CHECK(tree.list().rows()[1].text == "Sub");
    KEEL_CHECK_EQ(tree.list().rows()[1].depth, std::uint16_t{1});
    KEEL_CHECK_FALSE(tree.list().rows()[1].expandable);
    KEEL_CHECK(tree.list().rows()[3].text == "Pads");

    // A path names a node, not a row, so the selection follows the thing the person chose.
    std::vector<TreePath> chosen;
    tree.setOnSelect([&chosen](const TreePath& path) { chosen.push_back(path); });
    tree.setSelected({0, 1});
    KEEL_REQUIRE(tree.hasSelection());
    KEEL_CHECK((tree.selected() == TreePath{0, 1}));
    KEEL_REQUIRE(tree.at(tree.selected()) != nullptr);
    KEEL_CHECK_EQ(tree.at(tree.selected())->tag, std::uint64_t{12});
    KEEL_CHECK(chosen.empty()); // the product selected it, so no callback

    // The keyboard, from a closed branch: Right opens it, Left closes it again.
    rig.scene.setFocus(&tree.list());
    tree.setExpanded({0}, false);
    tree.setSelected({0});
    rig.scene.key(key(Key::Right));
    KEEL_REQUIRE(tree.at({0}) != nullptr);
    KEEL_CHECK(tree.at({0})->expanded);
    KEEL_CHECK_EQ(tree.list().rowCount(), std::size_t{4});
    rig.scene.key(key(Key::Left));
    KEEL_CHECK_FALSE(tree.at({0})->expanded);
    KEEL_REQUIRE_EQ(tree.list().rowCount(), std::size_t{2});

    // On an already open branch Right steps into it, and Left from a leaf steps back out to its
    // parent - which is how a tree is walked everywhere else.
    tree.setExpanded({0}, true);
    tree.setSelected({0});
    rig.scene.key(key(Key::Right));
    KEEL_REQUIRE(tree.list().selected().has_value());
    KEEL_CHECK_EQ(*tree.list().selected(), std::size_t{1}); // Sub
    rig.scene.key(key(Key::Left));
    KEEL_CHECK_EQ(*tree.list().selected(), std::size_t{0}); // back to Basses
    KEEL_CHECK(tree.at({0})->expanded);                     // stepping out does not close it
    tree.setExpanded({0}, false);

    // A click on the disclosure opens the branch and leaves the selection where it was.
    tree.setSelected({1});
    const Rect box = tree.list().disclosureRect(0);
    KEEL_REQUIRE(!box.isEmpty());
    const Point onArrow{tree.list().sceneBounds().x + box.center().x, tree.list().sceneBounds().y + box.center().y};
    rig.scene.pointer(at(PointerKind::Down, onArrow));
    rig.scene.pointer(at(PointerKind::Up, onArrow));
    KEEL_CHECK(tree.at({0})->expanded);
    KEEL_CHECK((tree.selected() == TreePath{1})); // Pads, wherever it moved to

    // A branch filled the first time it is opened, which is what a tree over a folder needs.
    TreeView& lazy = rig.scene.root().emplace<TreeView>();
    TreeNode library;
    library.text = "Library";
    library.expandsLazily = true;
    lazy.setNodes({library});
    int asked = 0;
    lazy.setOnExpand([&asked](const TreePath&, TreeNode& node) {
        ++asked;
        node.children.push_back(TreeNode{"Found", "", {}, false, false, 71});
        return true;
    });
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(lazy.list().rows()[0].expandable); // it says it has children before it has them
    lazy.setExpanded({0}, true);
    KEEL_CHECK_EQ(asked, 1);
    KEEL_REQUIRE_EQ(lazy.list().rowCount(), std::size_t{2});
    KEEL_CHECK(lazy.list().rows()[1].text == "Found");
    lazy.setExpanded({0}, false);
    lazy.setExpanded({0}, true);
    KEEL_CHECK_EQ(asked, 1); // it has them now, so it does not ask again
}

KEEL_TEST(ui_widgets_table_view_lays_out_columns_selects_and_reads_a_row_as_its_cells) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    TableView& table = rig.scene.root().emplace<TableView>();
    table.setColumns({TableColumn{"Source", 80.0f, false, ColumnAlign::Left},
                      TableColumn{"Destination", 1.0f, true, ColumnAlign::Left},
                      TableColumn{"Depth", 60.0f, false, ColumnAlign::Right}});
    table.setRows({TableRow{{"LFO", "Cutoff", "+35 %"}, true, 1},
                   TableRow{{"Env", "Gain", "-12 %"}, true, 2},
                   TableRow{{"Macro", "Spread", "0 %"}, false, 3}});
    table.layoutStyle().width = 300.0f;
    table.layoutStyle().height = 120.0f;
    rig.scene.layoutIfNeeded();

    // The fixed columns keep their width and the flexible one takes what is left.
    KEEL_CHECK_NEAR(table.columnRect(0).width, 80.0f, 0.5f);
    KEEL_CHECK_NEAR(table.columnRect(2).width, 60.0f, 0.5f);
    KEEL_CHECK(table.columnRect(1).width > 100.0f);
    KEEL_CHECK_NEAR(table.columnRect(1).x, 80.0f, 0.5f);

    // The header is not a row: a press on it asks for a sort rather than selecting anything.
    std::vector<std::size_t> sorted;
    table.setOnHeaderClick([&sorted](std::size_t column) { sorted.push_back(column); });
    const Point onHeader{table.sceneBounds().x + 100.0f, table.sceneBounds().y + table.headerHeight() * 0.5f};
    rig.scene.pointer(at(PointerKind::Down, onHeader));
    rig.scene.pointer(at(PointerKind::Up, onHeader));
    KEEL_REQUIRE_EQ(sorted.size(), std::size_t{1});
    KEEL_CHECK_EQ(sorted[0], std::size_t{1});
    KEEL_CHECK_FALSE(table.selected().has_value());
    KEEL_CHECK_FALSE(table.rowAt({10.0f, table.headerHeight() * 0.5f}).has_value());

    // A row is chosen by clicking it, and a disabled one is not.
    std::vector<std::optional<std::size_t>> picked;
    table.setOnSelect([&picked](std::optional<std::size_t> row) { picked.push_back(row); });
    const Rect second = table.rowRect(1);
    const Point onRow{table.sceneBounds().x + 20.0f, table.sceneBounds().y + second.center().y};
    rig.scene.pointer(at(PointerKind::Down, onRow));
    rig.scene.pointer(at(PointerKind::Up, onRow));
    KEEL_REQUIRE(table.selected().has_value());
    KEEL_CHECK_EQ(*table.selected(), std::size_t{1});
    KEEL_REQUIRE_EQ(picked.size(), std::size_t{1});
    table.setSelected(2);
    KEEL_CHECK_FALSE(table.selected().has_value()); // the third row is disabled

    // The keyboard walks the enabled rows and steps over the disabled one.
    rig.scene.setFocus(&table);
    table.setSelected(0);
    rig.scene.key(key(Key::Down));
    KEEL_CHECK_EQ(*table.selected(), std::size_t{1});
    rig.scene.key(key(Key::Down));
    KEEL_CHECK_EQ(*table.selected(), std::size_t{1}); // nothing enabled below it
    int activated = -1;
    table.setOnActivate([&activated](std::size_t row) { activated = static_cast<int>(row); });
    rig.scene.key(key(Key::Enter));
    KEEL_CHECK_EQ(activated, 1);

    // A screen reader hears the whole row, named by its columns, rather than the first cell alone.
    SemanticNode node;
    KEEL_REQUIRE(rig.scene.semanticSurface()->describe(table.semanticId(), node));
    KEEL_CHECK(node.role == SemanticRole::List);
    KEEL_CHECK_EQ(node.itemCount, std::uint32_t{3});
    SemanticItem item;
    KEEL_REQUIRE(rig.scene.semanticSurface()->item(table.semanticId(), 0, item));
    KEEL_CHECK(item.name == "Source LFO, Destination Cutoff, Depth +35 %");
    KEEL_CHECK(item.actions.has(SemanticAction::Select));
    KEEL_REQUIRE(rig.scene.semanticSurface()->item(table.semanticId(), 2, item));
    KEEL_CHECK_FALSE(item.enabled);
    KEEL_CHECK_FALSE(item.actions.has(SemanticAction::Select));

    // And it can choose one, through the same call a click makes.
    SemanticRequest select;
    select.action = SemanticAction::Select;
    select.item = 0;
    KEEL_REQUIRE(rig.scene.semanticSurface()->perform(table.semanticId(), select).ok());
    KEEL_CHECK_EQ(*table.selected(), std::size_t{0});
}

KEEL_TEST(ui_widgets_depth_is_a_theme_metric_the_controls_read) {
    // `metric.depth` is the switch for the dimensional style: zero, the default, paints exactly what
    // every editor painted before it existed, and above zero the controls add a cast shadow, a
    // bevelled rim and a bloom. The gallery references pin how that looks; this pins that the metric
    // is read at all, and that zero is untouched. Bad Memory asked for the style on the owner's
    // behalf (2026-09-19), so that every product gets it rather than one building its own.
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    Element& row = rig.scene.root().emplace<Element>();
    Knob& knob = row.emplace<Knob>("Drive");
    Toggle& toggle = row.emplace<Toggle>("Bypass", true);
    Meter& meter = row.emplace<Meter>(2);
    static_cast<void>(toggle);
    static_cast<void>(meter);
    knob.setValue(0.5f);
    rig.scene.setSize({240.0f, 120.0f});

    const auto paintWith = [&](float depth) {
        Theme t = Theme::defaultDark();
        t.setMetric(theme::kMetricDepth, depth);
        rig.scene.setTheme(t);
        rig.scene.layoutIfNeeded();
        static_cast<void>(rig.scene.frame(0.0));
        DisplayList list;
        static_cast<void>(rig.scene.paint(list));
        return list.size();
    };
    const std::size_t flat = paintWith(0.0f);
    const std::size_t deep = paintWith(1.0f);
    const std::size_t half = paintWith(0.5f);
    const std::size_t flatAgain = paintWith(0.0f);
    KEEL_CHECK(flat > 0u);
    KEEL_CHECK(deep > flat);            // the shadow, the bevel and the bloom are drawn
    KEEL_CHECK_EQ(half, deep);          // dialled, not switched: the same ink, weaker
    KEEL_CHECK_EQ(flatAgain, flat);     // and back to exactly what it was
    // Out of range is clamped rather than refused, so a theme file cannot paint something absurd.
    KEEL_CHECK_EQ(paintWith(4.0f), deep);
    KEEL_CHECK_EQ(paintWith(-1.0f), flat);
}

// A range control can draw its value from an origin other than the bottom of its range, for a
// bipolar value. The knob's value arc then runs from the origin to the value either way round, and
// at the origin there is no arc at all: a zero-length arc with round caps would still leave a dot.
KEEL_TEST(ui_widgets_a_knob_draws_its_arc_from_its_origin) {
    Rig rig;
    Knob& knob = rig.scene.root().emplace<Knob>("Pan");
    rig.scene.layoutIfNeeded();
    const Color accent = rig.scene.theme().color(theme::kColorAccent);
    // The accent-coloured strokes the knob paints, with where the last one starts and ends as unit
    // vectors from the face's centre.
    struct Arcs {
        int count = 0;
        Point start;
        Point end;
    };
    const Point centre = knob.children()[1]->sceneBounds().center(); // the face
    const auto unit = [&centre](Point p) {
        const float dx = p.x - centre.x;
        const float dy = p.y - centre.y;
        const float length = std::sqrt(dx * dx + dy * dy);
        return Point{dx / length, dy / length};
    };
    const auto arcs = [&] {
        DisplayList list;
        static_cast<void>(rig.scene.paint(list));
        Arcs out;
        for (const Command& c : list.commands()) {
            if (c.kind == CommandKind::StrokePath && list.paints()[c.paint].color == accent) {
                ++out.count;
                const PathView path = list.path(c.geometry);
                const Transform& t = list.transforms()[c.transform];
                out.start = unit(t.apply(path.points.front()));
                out.end = unit(t.apply(path.points.back()));
            }
        }
        return out;
    };
    // Where the value arc meets the dial at a normalized position: 7:30 at 0, round to 4:30 at 1.
    const auto dial = [](float normalized) {
        const float angle = 0.75f * 3.14159265f + 1.5f * 3.14159265f * normalized;
        return Point{std::cos(angle), std::sin(angle)};
    };
    const auto sameDirection = [](Point a, Point b) { return std::abs(a.x - b.x) < 1e-2f && std::abs(a.y - b.y) < 1e-2f; };
    KEEL_CHECK_NEAR(knob.origin(), 0.0f, 1e-6f); // the default: from the bottom, as always
    knob.setValue(0.0f);
    KEEL_CHECK_EQ(arcs().count, 0);
    knob.setValue(0.3f);
    const Arcs fromBottom = arcs();
    KEEL_CHECK_EQ(fromBottom.count, 1);
    KEEL_CHECK(sameDirection(fromBottom.start, dial(0.0f)));
    KEEL_CHECK(sameDirection(fromBottom.end, dial(0.3f)));

    knob.setOrigin(0.5f);
    knob.setValue(0.5f);
    KEEL_CHECK_EQ(arcs().count, 0); // at the origin: nothing, not a dot
    knob.setValue(0.25f);
    const Arcs below = arcs(); // below it: a negative sweep, from 12 o'clock back to the value
    KEEL_CHECK_EQ(below.count, 1);
    KEEL_CHECK(sameDirection(below.start, dial(0.5f)));
    KEEL_CHECK(sameDirection(below.end, dial(0.25f)));
    knob.setValue(0.9f);
    const Arcs above = arcs();
    KEEL_CHECK_EQ(above.count, 1);
    KEEL_CHECK(sameDirection(above.start, dial(0.5f)));
    KEEL_CHECK(sameDirection(above.end, dial(0.9f)));
    knob.setValue(0.0f);
    KEEL_CHECK_EQ(arcs().count, 1); // the bottom is no longer "nothing"

    // Clamped into the range.
    knob.setOrigin(2.0f);
    KEEL_CHECK_NEAR(knob.origin(), 1.0f, 1e-6f);
    knob.setOrigin(-1.0f);
    KEEL_CHECK_NEAR(knob.origin(), 0.0f, 1e-6f);
}

// The slider's fill runs from its origin to its value on both axes; a vertical slider measures up
// from the bottom of its track.
KEEL_TEST(ui_widgets_a_slider_fills_from_its_origin_on_both_axes) {
    Rig rig;
    Slider& across = rig.scene.root().emplace<Slider>(false);
    Slider& upright = rig.scene.root().emplace<Slider>(true);
    rig.scene.layoutIfNeeded();
    const Color accent = rig.scene.theme().color(theme::kColorAccent);
    // The accent fill inside `slider`, as fractions of its track along its axis (0 at the left, or
    // at the bottom for a vertical one); from > to means nothing was found.
    const auto fillOf = [&](const Slider& slider) {
        const Rect box = slider.sceneBounds();
        const bool vertical = slider.vertical();
        const float start = vertical ? box.bottom() - Slider::kThumbRadius : box.x + Slider::kThumbRadius;
        const float length = (vertical ? box.height : box.width) - 2.0f * Slider::kThumbRadius;
        DisplayList list;
        static_cast<void>(rig.scene.paint(list));
        std::pair<float, float> span{1.0f, 0.0f};
        for (const Command& c : list.commands()) {
            if (c.kind != CommandKind::FillRoundedRect || !(list.paints()[c.paint].color == accent)) {
                continue;
            }
            const Rect r = list.roundedRects()[c.geometry].rect;
            const Transform& t = list.transforms()[c.transform];
            const Point a = t.apply({r.x, r.y});
            const Point b = t.apply({r.right(), r.bottom()});
            if (!box.contains({(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f})) {
                continue;
            }
            span = vertical ? std::pair<float, float>{(start - b.y) / length, (start - a.y) / length}
                            : std::pair<float, float>{(a.x - start) / length, (b.x - start) / length};
        }
        return span;
    };
    for (Slider* slider : {&across, &upright}) {
        slider->setValue(0.3f);
        const auto fromBottom = fillOf(*slider);
        KEEL_CHECK_NEAR(fromBottom.first, 0.0f, 1e-3f);
        KEEL_CHECK_NEAR(fromBottom.second, 0.3f, 1e-3f);
        slider->setOrigin(0.5f);
        const auto below = fillOf(*slider);
        slider->setValue(0.8f);
        const auto above = fillOf(*slider);
        slider->setValue(0.5f);
        const auto at = fillOf(*slider);
        std::printf("%s slider, origin 0.5: 0.3 fills %.3f..%.3f, 0.8 fills %.3f..%.3f, 0.5 %s\n", slider->vertical() ? "vertical" : "horizontal",
                    static_cast<double>(below.first), static_cast<double>(below.second), static_cast<double>(above.first),
                    static_cast<double>(above.second), at.first > at.second ? "fills nothing" : "fills something");
        KEEL_CHECK_NEAR(below.first, 0.3f, 1e-3f);
        KEEL_CHECK_NEAR(below.second, 0.5f, 1e-3f);
        KEEL_CHECK_NEAR(above.first, 0.5f, 1e-3f);
        KEEL_CHECK_NEAR(above.second, 0.8f, 1e-3f);
        KEEL_CHECK(at.first > at.second);
    }
}

// The dimensional knob's pointer keeps at least 3:1 against the face beside it (the WCAG minimum for
// a graphical object that carries meaning), at every value, in the dark theme at full depth. Before
// 2026-09-24 it was drawn darker than the text with depth, and near 35 % - where the pointer lines up
// with the light and the face under it is lit and bloomed - this test measured it as low as 1.29:1,
// all but invisible. Rendered on the software backend at scale 2, as the gallery is, so the 2.5-dip pointer
// has a solid centre, at 48 dips (the default) and 76 (the diameter COLLISION ships). One fixed
// method: the pixel at the geometric centre of the pointer's line, against the face 5 dips either
// side of it, square to the line - clear of the lip, which sits 1.2 dips off the pointer.
KEEL_TEST(ui_widgets_the_dimensional_knob_s_pointer_keeps_3_to_1_against_its_face) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(rig.nrt, options);
    KEEL_REQUIRE(renderer.ok());
    renderer.value()->setGlyphRasterizer(&rig.fonts->rasterizer());
    Theme dark = Theme::defaultDark();
    dark.setMetric(theme::kMetricDepth, 1.0f);
    rig.scene.setTheme(dark);
    constexpr float kScale = 2.0f;
    const Size sceneSize{120.0f, 150.0f};
    rig.scene.setSize(sceneSize);
    Knob& knob = rig.scene.root().emplace<Knob>("Cutoff");

    const auto luminance = [](const std::uint8_t* rgba) {
        double sum = 0.0;
        const double weights[3] = {0.2126, 0.7152, 0.0722};
        for (int i = 0; i < 3; ++i) {
            const double c = rgba[i] / 255.0;
            sum += weights[i] * (c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4));
        }
        return sum;
    };
    const auto contrast = [](double a, double b) { return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05); };

    std::vector<float> values;
    for (int i = 0; i <= 20; ++i) {
        values.push_back(static_cast<float>(i) * 0.05f);
    }
    values.push_back(0.36f); // where the pointer lines up with the light
    double worst = 1e9;
    for (float diameter : {48.0f, 76.0f}) {
        knob.setDiameter(diameter);
        for (float v : values) {
            knob.setValue(v);
            rig.scene.layoutIfNeeded();
            static_cast<void>(rig.scene.frame(0.0));
            DisplayList list;
            static_cast<void>(rig.scene.paint(list));
            const auto width = static_cast<std::uint32_t>(sceneSize.width * kScale);
            const auto height = static_cast<std::uint32_t>(sceneSize.height * kScale);
            auto target = renderer.value()->createOffscreenTarget(width, height);
            KEEL_REQUIRE(target.ok());
            gpu::RenderParams params;
            params.scale = kScale;
            params.clearColor = rig.scene.theme().color(theme::kColorBackground);
            KEEL_REQUIRE(renderer.value()->render(list, *target.value(), params).ok());
            auto pixels = renderer.value()->readback(*target.value());
            KEEL_REQUIRE(pixels.ok());
            const image::Image& image = pixels.value();
            // The geometry Knob::paint draws: the face's centre and body radius, the pointer from
            // 0.45 of the body to 4 dips inside its edge.
            const Rect face = knob.children()[1]->sceneBounds();
            const Point centre = face.center();
            const float body = face.width * 0.5f - 8.0f;
            const float angle = 0.75f * 3.14159265f + 1.5f * 3.14159265f * knob.value();
            const Point along{std::cos(angle), std::sin(angle)};
            const Point across{-along.y, along.x};
            const float middle = (body * 0.45f + (body - 4.0f)) * 0.5f;
            const Point on = centre + along * middle;
            const auto at = [&](Point p) {
                return image.pixel(static_cast<std::uint32_t>(p.x * kScale), static_cast<std::uint32_t>(p.y * kScale));
            };
            const std::uint8_t* pointer = at(on);
            const std::uint8_t* left = at(on + across * 5.0f);
            const std::uint8_t* right = at(on - across * 5.0f);
            const double lp = luminance(pointer);
            const double a = contrast(lp, luminance(left));
            const double b = contrast(lp, luminance(right));
            worst = std::min({worst, a, b});
            if (a < 3.0 || b < 3.0 || v == 0.35f || v == 0.36f) {
                std::printf("%.0f dip, value %.2f: pointer #%02x%02x%02x, face #%02x%02x%02x and #%02x%02x%02x, contrast %.2f and %.2f\n",
                            static_cast<double>(diameter), static_cast<double>(v), pointer[0], pointer[1], pointer[2], left[0], left[1],
                            left[2], right[0], right[1], right[2], a, b);
            }
            KEEL_CHECK(a >= 3.0);
            KEEL_CHECK(b >= 3.0);
        }
    }
    std::printf("worst pointer contrast over %zu values at 48 and 76 dips: %.2f:1\n", values.size(), worst);
}

KEEL_TEST(ui_widgets_a_pointer_anywhere_on_a_control_reaches_the_control) {
    // A composite control's parts are the control. Before 2026-09-20 they were not: `Knob` lays a
    // title label, a face and a value readout across the whole of itself, every one of them an
    // ordinary element, so a hover in the middle of a knob landed on the FACE. The face has no
    // tooltip, so the help text never showed, and `hovered()` on the knob stayed false, so the hover
    // highlight at the foot of Knob::paint could not light either. EARTHQUAKE found the tooltip half
    // of this in their editor; the highlight was found by measuring it here. The fix is one flag:
    // what a widget owns and paints is ink, not a target (Element::setPointerTransparent).
    Rig rig;
    Knob& knob = rig.scene.root().emplace<Knob>("Nostalgia");
    knob.setTooltip("How far back the plug-in reaches");
    Button& button = rig.scene.root().emplace<Button>("Forget");
    Toggle& toggle = rig.scene.root().emplace<Toggle>("Help");
    rig.scene.layoutIfNeeded();
    const auto hoverAt = [&](Point p) {
        rig.scene.pointer(at(PointerKind::Move, p, PointerButton::None));
        return rig.scene.hovered();
    };
    const auto centreOf = [](const Element& e) {
        const Rect b = e.sceneBounds();
        return Point{b.x + b.width * 0.5f, b.y + b.height * 0.5f};
    };

    // Every one of the knob's three children, by its own centre: the knob is what the pointer finds.
    KEEL_REQUIRE_EQ(knob.children().size(), std::size_t{3});
    for (const std::unique_ptr<Element>& part : knob.children()) {
        KEEL_CHECK(hoverAt(centreOf(*part)) == &knob);
        KEEL_CHECK(knob.hovered()); // ... so the highlight lights
    }
    // And the tooltip is the knob's, from a rest in the middle of it.
    static_cast<void>(hoverAt(centreOf(knob)));
    static_cast<void>(rig.scene.frame(1.0));
    static_cast<void>(rig.scene.frame(2.0));
    KEEL_REQUIRE(rig.scene.tooltipVisible());
    KEEL_CHECK(rig.scene.tooltipText() == knob.tooltip());

    // The same for the two controls that carry a word: a pointer on the text is a pointer on the
    // control, which is what makes a click on the label work as one on the button.
    KEEL_CHECK(hoverAt(centreOf(button)) == &button);
    KEEL_CHECK(button.hovered());
    KEEL_CHECK(hoverAt(centreOf(toggle)) == &toggle);
    KEEL_CHECK(toggle.hovered());
    KEEL_REQUIRE_EQ(toggle.children().size(), std::size_t{1});
    KEEL_CHECK(hoverAt(centreOf(*toggle.children()[0])) == &toggle); // the word beside the switch

    // A dropdown is the small case of the same fault and it is worth pinning separately, because
    // EARTHQUAKE first reported it as the knob's - then measured four points and found the body had
    // always worked. Only the caption, the strip of small text above the box, was dead.
    Dropdown& drop = rig.scene.root().emplace<Dropdown>(std::vector<std::string>{"Protected", "Free", "Blended"});
    drop.setTitle("Sub Anchor");
    drop.setTooltip("Where the sub sits against the tone");
    rig.scene.layoutIfNeeded();
    const Rect db = drop.sceneBounds();
    KEEL_CHECK(hoverAt({db.x + db.width * 0.5f, db.y + 4.0f}) == &drop);                  // the caption
    KEEL_CHECK(hoverAt({db.x + db.width * 0.5f, db.bottom() - 6.0f}) == &drop);           // the body
    KEEL_CHECK(hoverAt({db.right() - 8.0f, db.bottom() - 6.0f}) == &drop);                // the chevron

    // The flag is what does it, and nothing else: put the face back and the defect returns.
    Element* face = knob.children()[1].get();
    face->setPointerTransparent(false);
    KEEL_CHECK(hoverAt(centreOf(*face)) == face);
    KEEL_CHECK(!knob.hovered());
    face->setPointerTransparent(true);
    KEEL_CHECK(hoverAt(centreOf(*face)) == &knob);

    // A product's own element is a target, as it always was: the flag is off by default, and the
    // widgets set it only on what they own and paint.
    Element& mine = rig.scene.root().emplace<Element>();
    mine.layoutStyle().width = 30.0f;
    mine.layoutStyle().height = 20.0f;
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(!mine.pointerTransparent());
    KEEL_CHECK(hoverAt(centreOf(mine)) == &mine);
}

KEEL_TEST(ui_widgets_a_scrolled_menu_draws_its_bar_where_its_view_is) {
    // The menu scroll of 2026-09-27, drawn by the software backend as a window would draw it: the bar at
    // the right sits at the bottom of its track when the list is scrolled to its end and at the top when it
    // is back at the start. The image is written beside the test run, to be looked at.
    Rig rig; // 400 x 300: 27 rows need more than twice that
    KEEL_REQUIRE(rig.fonts != nullptr);
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(rig.nrt, options);
    KEEL_REQUIRE(renderer.ok());
    renderer.value()->setGlyphRasterizer(&rig.fonts->rasterizer());
    std::vector<std::string> roles;
    for (int i = 1; i <= 27; ++i) {
        roles.push_back("Role " + std::to_string(i));
    }
    Dropdown& dropdown = rig.scene.root().emplace<Dropdown>(roles, 0);
    rig.scene.layoutIfNeeded();
    rig.scene.setFocus(&dropdown);
    rig.scene.key(key(Key::Space));
    rig.scene.layoutIfNeeded();
    KEEL_REQUIRE(dropdown.isOpen() && dropdown.menu() != nullptr);
    Menu& menu = *dropdown.menu();
    KEEL_REQUIRE(menu.scrollable());

    // How much of the bar's column, in the menu's top and bottom quarters, the bar covers at 2x.
    const auto barIn = [&](const image::Image& shot, float fromFraction, float toFraction) {
        const Rect box = menu.sceneBounds();
        const auto x = static_cast<std::uint32_t>((box.right() - 3.5f) * 2.0f); // the bar's column
        std::size_t covered = 0;
        std::size_t rows = 0;
        for (float y = box.y + box.height * fromFraction; y < box.y + box.height * toFraction; y += 0.5f) {
            const auto py = static_cast<std::uint32_t>(y * 2.0f);
            const std::uint8_t* bar = shot.pixel(x, py);
            const std::uint8_t* beside = shot.pixel(x - 12, py); // the row's own colour, just left of the bar
            covered += std::memcmp(bar, beside, 3) != 0 ? 1u : 0u;
            ++rows;
        }
        return rows == 0 ? 0.0 : static_cast<double>(covered) / static_cast<double>(rows);
    };

    rig.scene.key(key(Key::End));
    const image::Image end = renderScene(rig.scene, *renderer.value(), 2.0f);
    KEEL_REQUIRE(!end.empty());
    static_cast<void>(image::savePng(rig.nrt, "keel_ui_widgets_actual_menu_scrolled_to_end_2x.png", end));
    rig.scene.key(key(Key::Home));
    const image::Image start = renderScene(rig.scene, *renderer.value(), 2.0f);
    KEEL_REQUIRE(!start.empty());
    static_cast<void>(image::savePng(rig.nrt, "keel_ui_widgets_actual_menu_scrolled_to_start_2x.png", start));
    const double endTop = barIn(end, 0.05f, 0.25f);
    const double endBottom = barIn(end, 0.75f, 0.95f);
    const double startTop = barIn(start, 0.05f, 0.25f);
    const double startBottom = barIn(start, 0.75f, 0.95f);
    std::printf("    the bar covers, top quarter / bottom quarter: scrolled to the end %.2f / %.2f, at the start %.2f / "
                "%.2f\n",
                endTop, endBottom, startTop, startBottom);
    KEEL_CHECK(endBottom > 0.5 && endTop < 0.1);
    KEEL_CHECK(startTop > 0.5 && startBottom < 0.1);
    rig.scene.key(key(Key::Escape));
}

// A theme that outlines tracks outlines a meter's range too (docs/VISUAL_SYSTEM.md §15): high
// contrast makes the empty part a ground as deep as the panel, and only the level showed. The edge
// lies inside each bar, so the gap between two channels and the margin round the meter stay bare.
KEEL_TEST(ui_widgets_a_theme_can_outline_a_meter_s_range) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    rig.scene.setSize({60.0f, 140.0f});
    rig.scene.root().layoutStyle().padding = Edges::uniform(10.0f);
    Meter& meter = rig.scene.root().emplace<Meter>(2u, true);
    meter.layoutStyle().width = 22.0f;
    meter.layoutStyle().height = 100.0f;
    meter.setLevels(std::array<float, 2>{0.01f, 0.01f}); // -40 dB: the lower three tenths lit
    rig.scene.layoutIfNeeded();
    const auto edges = [&rig] {
        DisplayList list;
        static_cast<void>(rig.scene.paint(list));
        const Color border = rig.scene.theme().color(theme::kColorBorder);
        const std::span<const Command> commands = list.commands();
        return std::count_if(commands.begin(), commands.end(), [&](const Command& c) {
            return c.kind == CommandKind::StrokeRoundedRect && list.paints()[c.paint].color == border;
        });
    };
    const auto plain = edges();
    Theme outlined = rig.scene.theme();
    outlined.setMetric(theme::kMetricTrackOutline, 2.0f);
    rig.scene.setTheme(outlined);
    KEEL_CHECK_EQ(edges(), plain + 2); // one round each channel

    // In high contrast, on its pixels at 200 %.
    rig.scene.setTheme(visual::highContrast(Theme::defaultDark()));
    rig.scene.layoutIfNeeded();
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(rig.nrt, options);
    KEEL_REQUIRE(renderer.ok());
    renderer.value()->setGlyphRasterizer(&rig.fonts->rasterizer());
    const image::Image shot = renderScene(rig.scene, *renderer.value(), 2.0f);
    KEEL_REQUIRE(!shot.empty());
    static_cast<void>(image::savePng(rig.nrt, "keel_ui_widgets_actual_meter_high_contrast_2x.png", shot));
    const auto at = [&shot](float x, float y) {
        const std::uint8_t* p = shot.pixel(static_cast<std::uint32_t>(x * 2.0f), static_cast<std::uint32_t>(y * 2.0f));
        return Color{static_cast<float>(p[0]) / 255.0f, static_cast<float>(p[1]) / 255.0f, static_cast<float>(p[2]) / 255.0f, 1.0f};
    };
    const Theme& t = rig.scene.theme();
    const Color window = t.color(theme::kColorBackground);
    const float outline = t.metric(theme::kMetricTrackOutline, 0.0f);
    KEEL_REQUIRE(outline >= 1.5f);
    const Rect box = meter.bounds();
    KEEL_REQUIRE(box.x >= 2.0f && box.right() + 2.0f <= rig.scene.size().width && box.width >= 21.9f);
    const float y = box.y + box.height * 0.25f; // in the empty range
    double least = 99.0;
    for (const float left : {box.x, box.x + 12.0f}) { // two bars ten dips wide, two apart
        const Color inside = at(left + 5.0f, y);
        for (const Color edge : {at(left + outline * 0.5f, y), at(left + 10.0f - outline * 0.5f, y)}) {
            least = std::min({least, visual::contrast(edge, window), visual::contrast(edge, inside)});
        }
    }
    std::printf("    a meter's edge in high contrast stands %.2f:1 from the window and its empty track at least\n", least);
    KEEL_CHECK(least >= 3.0);
    const auto bare = [&window](Color c) {
        return std::abs(c.r - window.r) < 1.5f / 255.0f && std::abs(c.g - window.g) < 1.5f / 255.0f && std::abs(c.b - window.b) < 1.5f / 255.0f;
    };
    KEEL_CHECK(bare(at(box.x + 11.0f, y)));      // between the channels
    KEEL_CHECK(bare(at(box.x - 1.0f, y)));       // left of the meter
    KEEL_CHECK(bare(at(box.right() + 1.0f, y))); // right of it
}

// A knob's title can be wider than its face, so that a long name reads whole under a small knob (High Wired Nerves'
// ask, 2026-10-03: 124 dip under a 28 dip knob, for an 18-character macro name). Until then the title was the
// diameter and 16 more, and the product widened the label by reaching into the knob's children.
KEEL_TEST(ui_a_knob_s_title_can_be_wider_than_its_face) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    Knob& knob = rig.scene.root().emplace<Knob>("Long name of macro");
    knob.setDiameter(28.0f);
    const auto titleWidth = [&] {
        rig.scene.layoutIfNeeded();
        return knob.children()[0]->bounds().width;
    };
    KEEL_CHECK_EQ(knob.titleWidth(), 0.0f);
    KEEL_CHECK_NEAR(titleWidth(), 44.0f, 1e-3f); // the default: the diameter and 16 more
    knob.setTitleWidth(124.0f);
    KEEL_CHECK_NEAR(titleWidth(), 124.0f, 1e-3f);
    KEEL_CHECK(knob.bounds().width >= 124.0f); // the knob is as wide as its title
    KEEL_CHECK_NEAR(knob.children()[2]->bounds().width, 44.0f, 1e-3f); // the value text keeps its width
    knob.setDiameter(40.0f);
    KEEL_CHECK_NEAR(titleWidth(), 124.0f, 1e-3f); // a new diameter keeps the width asked for
    knob.setTitleWidth(0.0f);
    KEEL_CHECK_NEAR(titleWidth(), 56.0f, 1e-3f); // and 0 gives the default back
}

KEEL_TEST(ui_a_knob_s_title_fits_its_words_when_asked) {
    // A visual system's capitals, tracked wide, ran a knob's title into the next one (Virtual Theremin,
    // 2026-10-07: "TIMBREODD / EVEN" in Minimal Luxury). Asked to, the title takes its own width where its
    // words are wider than the diameter and 16 more, and the default where they are not; the value text
    // keeps the default, and turning the knob relayouts nothing.
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    rig.scene.setTheme(visual::systemTheme(visual::System::Luxury));
    Element& row = rig.scene.root().emplace<Element>();
    Knob& longer = row.emplace<Knob>("Harmonic odd / even");
    Knob& shorter = row.emplace<Knob>("Q");
    for (Knob* k : {&longer, &shorter}) {
        k->setDiameter(40.0f);
    }
    const auto title = [](Knob& k) -> Label& { return static_cast<Label&>(*k.children()[0]); };
    rig.scene.layoutIfNeeded();
    KEEL_REQUIRE(title(longer).text() == longer.title()); // the title, not the value text
    // The words' own width: a free label of the same text and role, laid out with nothing fixed.
    Label& free = rig.scene.root().emplace<Label>(longer.title(), theme::kFontSmall, theme::kColorTextMuted);
    rig.scene.layoutIfNeeded();
    const float words = free.measure(BoxConstraints::loose({1.0e6f, 1.0e6f})).width;
    static_cast<void>(rig.scene.root().remove(free));
    KEEL_REQUIRE(words > 56.0f); // the words outgrow the default in this system
    KEEL_CHECK_NEAR(title(longer).bounds().width, 56.0f, 1e-3f); // not asked: the default, as before
    KEEL_CHECK(!longer.titleFits());
    for (Knob* k : {&longer, &shorter}) {
        k->setTitleFits(true);
    }
    rig.scene.layoutIfNeeded();
    KEEL_CHECK_NEAR(title(longer).bounds().width, words, 0.5f);
    KEEL_CHECK(longer.bounds().width >= words);
    KEEL_CHECK_NEAR(title(shorter).bounds().width, 56.0f, 1e-3f); // short words keep the default
    KEEL_CHECK_NEAR(longer.children()[2]->bounds().width, 56.0f, 1e-3f); // the value text keeps its width
    KEEL_CHECK(title(shorter).sceneBounds().x >= title(longer).sceneBounds().right() - 0.5f); // no title runs into the next
    longer.setValue(0.9f);
    KEEL_CHECK(!rig.scene.needsLayout());
    longer.setTitleWidth(120.0f); // a width asked for wins
    rig.scene.layoutIfNeeded();
    KEEL_CHECK_NEAR(title(longer).bounds().width, 120.0f, 1e-3f);
}

// The review of 2026-11-12, widgets F2: a range control touched itself after its product's onChange, on every
// route a person edits it by, so a knob or slider whose onChange rebuilds the panel it sits in wrote through
// freed memory. Now the product's callback is its last act on every route, and the gesture it opened is closed
// once, by the control leaving (onDetached), and not again. Every leg checks the order and the counts; the
// sanitizer leg is the one that sees a touch of freed memory.
KEEL_TEST(ui_widgets_a_range_control_may_be_removed_by_its_own_onchange_on_every_route) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    enum class Route { Key, Wheel, DoubleClick, Drag, SliderPress, Perform };
    for (const Route route : {Route::Key, Route::Wheel, Route::DoubleClick, Route::Drag, Route::SliderPress, Route::Perform}) {
        Element& panel = rig.scene.root().emplace<Element>();
        panel.layoutStyle().width = 120.0f;
        panel.layoutStyle().height = 120.0f;
        RangeControl* control = nullptr;
        if (route == Route::SliderPress) {
            control = &panel.emplace<Slider>();
        } else {
            control = &panel.emplace<Knob>("Level");
        }
        control->layoutStyle().width = 100.0f;
        control->layoutStyle().height = 100.0f;
        control->setValue(0.5f);
        control->setDefaultValue(0.2f);
        int changed = 0;
        int begun = 0;
        int ended = 0;
        control->setOnGestureBegin([&] { ++begun; });
        control->setOnGestureEnd([&] { ++ended; });
        control->setOnChange([&](float) {
            ++changed;
            panel.clearChildren(); // the product rebuilds the panel: the control is gone
            control = nullptr;
        });
        rig.scene.layoutIfNeeded();
        RangeControl* const target = control;
        const Point centre = target->bounds().center();
        switch (route) {
        case Route::Key:
            rig.scene.setFocus(target);
            rig.scene.key(key(Key::Right));
            break;
        case Route::Wheel: {
            PointerEvent wheel = at(PointerKind::Wheel, centre);
            wheel.wheelY = 1.0f;
            rig.scene.pointer(wheel);
            break;
        }
        case Route::DoubleClick: {
            PointerEvent press = at(PointerKind::Down, centre);
            press.clickCount = 2;
            rig.scene.pointer(press);
            break;
        }
        case Route::Drag: {
            PointerEvent press = at(PointerKind::Down, centre);
            press.clickCount = 1;
            rig.scene.pointer(press);
            rig.scene.pointer(at(PointerKind::Move, {centre.x + 40.0f, centre.y - 40.0f}));
            rig.scene.pointer(at(PointerKind::Up, {centre.x + 40.0f, centre.y - 40.0f}));
            break;
        }
        case Route::SliderPress: {
            const Point onTrack{target->bounds().x + 90.0f, centre.y}; // read before the press: the press removes it
            PointerEvent press = at(PointerKind::Down, onTrack);
            press.clickCount = 1;
            rig.scene.pointer(press);
            rig.scene.pointer(at(PointerKind::Up, onTrack));
            break;
        }
        case Route::Perform: {
            SemanticRequest request;
            request.action = SemanticAction::SetValue;
            request.value = 0.9f;
            KEEL_CHECK(target->perform(request).ok());
            break;
        }
        }
        std::printf("    route %d: changed %d, gesture begun %d and ended %d, control %s\n", static_cast<int>(route), changed,
                    begun, ended, control == nullptr ? "gone" : "still there");
        KEEL_CHECK_EQ(changed, 1);
        KEEL_CHECK(control == nullptr);
        KEEL_CHECK(panel.children().empty());
        KEEL_CHECK_EQ(begun, 1);
        KEEL_CHECK_EQ(ended, 1); // by the control leaving, once
        rig.scene.root().clearChildren();
    }
}

// The review of 2026-11-12, widgets F6: the path a tree hands its product was an element of the rows it is
// about to rebuild. "Double click opens the folder and keeps it selected" read it after the rebuild had freed it.
KEEL_TEST(ui_widgets_a_trees_callbacks_get_a_path_that_outlives_a_rebuild) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    TreeView& tree = rig.scene.root().emplace<TreeView>();
    tree.layoutStyle().width = 200.0f;
    tree.layoutStyle().height = 200.0f;
    TreeNode basses;
    basses.text = "Basses";
    basses.children.push_back(TreeNode{"Sub", "2", {}, false, false, 0});
    TreeNode pads;
    pads.text = "Pads";
    for (int i = 0; i < 40; ++i) { // opening it makes the rows far longer, so their storage moves
        pads.children.push_back(TreeNode{"Pad " + std::to_string(i), "", {}, false, false, 0});
    }
    tree.setNodes({std::move(basses), std::move(pads)});
    std::vector<TreePath> told;
    tree.setOnActivate([&](const TreePath& path) {
        tree.setExpanded(path, true); // rebuilds the rows
        tree.setSelected(path);       // the path must still be the one it was
        told.push_back(path);
    });
    rig.scene.layoutIfNeeded();
    tree.setSelected({1});
    KEEL_REQUIRE(!tree.children().empty());
    rig.scene.setFocus(tree.children().front().get()); // the tree's rows are its list, which takes the keys
    rig.scene.key(key(Key::Enter));
    KEEL_REQUIRE_EQ(told.size(), std::size_t{1});
    KEEL_CHECK(told[0] == TreePath{1});
    KEEL_CHECK(tree.selected() == TreePath{1});
    KEEL_CHECK(tree.at({1}) != nullptr && tree.at({1})->expanded);

    // A lazy branch whose product replaces the whole tree while filling it: the node is looked up again.
    TreeNode lazy;
    lazy.text = "Lazy";
    lazy.expandsLazily = true;
    tree.setNodes({lazy});
    tree.setOnExpand([&](const TreePath& path, TreeNode&) {
        TreeNode filled;
        filled.text = "Lazy";
        filled.expandsLazily = true;
        filled.children.push_back(TreeNode{"Child", "", {}, false, false, 0});
        tree.setNodes({filled}); // the node this callback was given is gone now
        return path == TreePath{0};
    });
    tree.setExpanded({0}, true);
    KEEL_REQUIRE(tree.at({0}) != nullptr);
    KEEL_CHECK(tree.at({0})->expanded);
}

// The review of 2026-11-12, widgets F13: a path field built before a window hosts the scene - which is how
// every editor is built - kept its Browse button disabled. It asks again at every layout.
KEEL_TEST(ui_widgets_a_path_field_built_before_its_window_enables_browse_once_hosted) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    PathField& field = rig.scene.root().emplace<PathField>();
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(!field.browseButton().enabled()); // nothing hosts the scene yet
    DialogHost host;
    rig.scene.setHost(&host);
    rig.scene.root().requestLayout();
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(field.browseButton().enabled());
    rig.scene.setHost(nullptr);
    rig.scene.root().requestLayout();
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(!field.browseButton().enabled());
}

// The review of 2026-11-12, widgets F11: with the caret in a field, the key-down of every character typed went
// unconsumed to the product's shortcut handler. A product that auditions on Space auditioned once per space typed.
KEEL_TEST(ui_widgets_a_focused_field_owns_the_keys_that_type) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    int shortcuts = 0;
    rig.scene.setShortcutHandler([&](const KeyEvent&) {
        ++shortcuts;
        return true;
    });
    TextField& field = rig.scene.root().emplace<TextField>();
    TextArea& area = rig.scene.root().emplace<TextArea>();
    rig.scene.layoutIfNeeded();
    const auto type = [&](Key k, const char* character) {
        rig.scene.key(key(k));
        KeyEvent text;
        text.kind = KeyKind::Text;
        text.text[0] = character[0];
        rig.scene.key(text);
    };
    for (Element* target : {static_cast<Element*>(&field), static_cast<Element*>(&area)}) {
        rig.scene.setFocus(target);
        shortcuts = 0;
        type(Key::A, "a");
        type(Key::Space, " ");
        type(Key::Digit7, "7");
        KEEL_CHECK_EQ(shortcuts, 0);
        rig.scene.key(key(Key::F5)); // not a typing key: it still reaches the product
        KEEL_CHECK_EQ(shortcuts, 1);
    }
    KEEL_CHECK(field.text() == "a 7");
    // A read-only area types nothing, so it keeps nothing from the product either.
    area.setReadOnly(true);
    rig.scene.setFocus(&area);
    shortcuts = 0;
    rig.scene.key(key(Key::Space));
    KEEL_CHECK_EQ(shortcuts, 1);
}
