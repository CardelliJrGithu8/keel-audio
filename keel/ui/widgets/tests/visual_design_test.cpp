#include <keel/testing/test.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/dropdown.hpp>
#include <keel/ui/widgets/surface_paint.hpp>

#include <limits>
using namespace keel;
using namespace keel::ui;
namespace v = keel::ui::visual;

KEEL_TEST(ui_visual_knob_keyboard_and_semantics_do_not_depend_on_style) {
    for (int i = 0; i < 8; ++i) {
        Scene scene;
        scene.setSize({240, 160});
        scene.setTheme(v::compose(v::recipe(static_cast<v::StylePreset>(i))));
        auto& knob = scene.root().emplace<Knob>("Cutoff");
        knob.setValue(0.5f);
        knob.setDiameter(72);
        int edits = 0;
        knob.setOnChange([&](float) { ++edits; });
        scene.layoutIfNeeded();
        scene.setFocus(&knob);
        KeyEvent key;
        key.kind = KeyKind::Down;
        key.key = Key::Up;
        scene.key(key);
        KEEL_CHECK(knob.value() > 0.5f);
        KEEL_CHECK_EQ(edits, 1);
        SemanticNode node;
        knob.describe(node);
        KEEL_CHECK(node.role == SemanticRole::Knob);
        KEEL_CHECK_EQ(node.name, std::string("Cutoff"));
        DisplayList list;
        static_cast<void>(scene.paint(list));
        KEEL_CHECK(list.size() > 0);
        KEEL_CHECK(list.size() < 180);
        const auto value = knob.value();
        scene.setTheme(Theme::defaultLight());
        KEEL_CHECK_EQ(knob.value(), value);
        KEEL_CHECK_EQ(edits, 1);
    }
}
KEEL_TEST(ui_visual_surface_work_is_bounded_and_invalid_metrics_are_inert) {
    DisplayList list;
    Path scratch;
    for (int i = 0; i < 8; ++i) {
        const Theme t = v::compose(v::recipe(static_cast<v::StylePreset>(i)));
        list.clear();
        Painter p(list, {0, 0, 16000, 16000});
        v::paintSurface(p, {0, 0, 16000, 16000}, t, t.color(theme::kColorSurface), scratch);
        KEEL_CHECK(list.size() <= 75);
    }
    auto t = v::compose(v::recipe(v::StylePreset::Neon));
    t.setMetric(v::token::material, std::numeric_limits<float>::quiet_NaN());
    t.setMetric(v::token::motif, std::numeric_limits<float>::infinity());
    t.setMetric(v::token::glowRadius, -1e30f);
    list.clear();
    Painter p(list, {0, 0, 100, 100});
    v::paintDial(p, {0, 0, 8, 8}, t, 0.5f, 0, false, true, scratch);
    KEEL_CHECK(list.size() < 50);
}
KEEL_TEST(ui_visual_reduced_motion_toggle_settles_without_animation) {
    Scene scene;
    auto d = v::recipe(v::StylePreset::Glass);
    d.style.motion.reduced = true;
    scene.setTheme(v::compose(d));
    auto& toggle = scene.root().emplace<Toggle>("Power");
    toggle.setChecked(true);
    KEEL_CHECK(toggle.checked());
    KEEL_CHECK_FALSE(toggle.animating());
    d.style.motion.reduced = false;
    scene.setTheme(v::compose(d));
    toggle.setChecked(false);
    KEEL_CHECK(toggle.animating());
    d.style.motion.reduced = true;
    scene.setTheme(v::compose(d));
    KEEL_CHECK_FALSE(toggle.animating());
}

KEEL_TEST(ui_visual_dropdown_popup_keeps_its_scoped_theme_when_open_and_switched) {
    Scene scene;
    scene.setSize({400, 300});
    auto& group = scene.root().emplace<Panel>();
    group.setThemeOverride(Theme::defaultLight());
    auto& dropdown = group.emplace<Dropdown>(std::vector<std::string>{"One", "Two"}, 0);
    scene.layoutIfNeeded();
    dropdown.open();
    KEEL_REQUIRE(dropdown.isOpen());
    auto* menu = scene.focused();
    KEEL_REQUIRE(menu != nullptr);
    KEEL_CHECK(menu->theme().color(theme::kColorSurface) ==
               Theme::defaultLight().color(theme::kColorSurface));
    group.setThemeOverride(v::compose(v::recipe(v::StylePreset::Neon)));
    KEEL_CHECK(menu->theme().color(theme::kColorSurface) == dropdown.theme().color(theme::kColorSurface));
    dropdown.close();
    group.clearThemeOverride();
    dropdown.open();
    KEEL_CHECK(scene.focused()->theme().color(theme::kColorSurface) ==
               scene.theme().color(theme::kColorSurface));
}
