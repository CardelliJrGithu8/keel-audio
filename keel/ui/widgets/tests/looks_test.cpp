// Looks (docs/VISUAL_SYSTEM.md §5-§7):
// - how a widget finds its look, and what it hands the look;
// - that a look changes the picture and never the behaviour, for the controls and for the fields,
//   dropdowns, menus and tabs;
// - that every choice of every part of the parametric look draws geometry of its own, not a
//   recolouring of another, and that its vocabulary is the tokens it reads, under their JSON names;
// - that the systems are complete and their text readable;
// - that typography's treatment works;
// - that a fully lit editor records without allocating.

#include <keel/base/rt_guard.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/core/visual_design.hpp>
#include <keel/ui/text/font.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/dropdown.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/list_view.hpp>
#include <keel/ui/widgets/looks.hpp>
#include <keel/ui/widgets/menu.hpp>
#include <keel/ui/widgets/meter.hpp>
#include <keel/ui/widgets/popup.hpp>
#include <keel/ui/widgets/scroll_view.hpp>
#include <keel/ui/widgets/table_view.hpp>
#include <keel/ui/widgets/tabs.hpp>
#include <keel/ui/widgets/text_area.hpp>
#include <keel/ui/widgets/text_field.hpp>
#include <keel/ui/widgets/visual_systems.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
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

void place(Element& e, Rect b) {
    LayoutStyle& l = e.layoutStyle();
    l.position = Positioning::Absolute;
    l.offset = {b.x, b.y};
    l.width = b.width;
    l.height = b.height;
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

KeyEvent typed(const char* utf8) {
    KeyEvent e;
    e.kind = KeyKind::Text;
    std::strncpy(e.text, utf8, sizeof(e.text) - 1);
    return e;
}

/// A product's own look: records what it is handed and draws one rectangle.
class Recorder final : public Look {
public:
    explicit Recorder(LookPart part) : part_(part) {}
    [[nodiscard]] bool paints(LookPart part) const noexcept override { return part == part_; }
    void paint(Painter& painter, LookPart part, const Rect& box, const LookState& state, const Theme&, LookScratch&) const override {
        ++calls;
        lastPart = part;
        lastBox = box;
        lastValue = state.value;
        lastOrigin = state.origin;
        lastEnabled = state.enabled;
        lastSeed = state.seed;
        painter.fillRect(box, Color::white());
    }
    [[nodiscard]] float reach(LookPart, const Rect&, const Theme&) const noexcept override { return 7.0f; }

    mutable int calls = 0;
    mutable LookPart lastPart = LookPart::Panel;
    mutable Rect lastBox;
    mutable float lastValue = -1.0f;
    mutable float lastOrigin = -1.0f;
    mutable bool lastEnabled = false;
    mutable std::uint32_t lastSeed = 0;

private:
    LookPart part_;
};

/// A product's look for every family, which records each call it is handed and draws nothing; its
/// reach differs by family, so a widget that paints several must keep the largest.
class Everything final : public Look {
public:
    struct Call {
        LookPart part;
        Rect box;
        LookState state;
    };
    [[nodiscard]] bool paints(LookPart part) const noexcept override { return !refused.has_value() || part != *refused; }
    void paint(Painter&, LookPart part, const Rect& box, const LookState& state, const Theme&, LookScratch&) const override {
        calls.push_back({part, box, state});
    }
    [[nodiscard]] float reach(LookPart part, const Rect&, const Theme&) const noexcept override {
        return part == LookPart::Scrollbar ? 9.0f : part == LookPart::Row ? 4.0f : 2.0f;
    }
    [[nodiscard]] std::vector<Call> of(LookPart part) const {
        std::vector<Call> out;
        std::copy_if(calls.begin(), calls.end(), std::back_inserter(out), [part](const Call& c) { return c.part == part; });
        return out;
    }

    mutable std::vector<Call> calls;
    std::optional<LookPart> refused; ///< a family it does not paint
};

std::size_t countOf(const DisplayList& list, CommandKind kind) {
    return static_cast<std::size_t>(std::count_if(list.commands().begin(), list.commands().end(), [kind](const Command& c) { return c.kind == kind; }));
}

// What a recording draws, colour left out: the kinds of its commands, their paints' kinds and the
// shape of their geometry. Two recordings that differ only in colour have the same signature.
std::uint64_t shapeSignature(const DisplayList& list) {
    std::uint64_t h = 1469598103934665603ull;
    const auto mix = [&h](std::uint64_t v) {
        h ^= v;
        h *= 1099511628211ull;
    };
    const auto mixFloat = [&mix](float v) { mix(static_cast<std::uint64_t>(std::lround(v * 4.0f))); };
    for (const Command& c : list.commands()) {
        mix(static_cast<std::uint64_t>(c.kind));
        switch (c.kind) {
        case CommandKind::FillRect:
            mixFloat(list.rects()[c.geometry].width);
            mixFloat(list.rects()[c.geometry].height);
            break;
        case CommandKind::FillRoundedRect:
        case CommandKind::StrokeRoundedRect: {
            const RoundedRect& r = list.roundedRects()[c.geometry];
            mixFloat(r.rect.width);
            mixFloat(r.rect.height);
            mixFloat(r.radii.topLeft);
            break;
        }
        case CommandKind::FillPath:
        case CommandKind::StrokePath:
            mix(list.path(c.geometry).points.size());
            break;
        case CommandKind::FillSoftRoundedRect: {
            const SoftShapeDraw& d = list.softShapes()[c.geometry];
            mixFloat(d.shape.rect.width);
            mixFloat(d.soft.sigma);
            mix(d.soft.inset ? 1u : 0u);
            break;
        }
        case CommandKind::FillSoftStroke: {
            const SoftStrokeDraw& d = list.softStrokes()[c.geometry];
            mix(d.arc ? 1u : 0u);
            mixFloat(d.radius);
            mixFloat(d.sweep);
            mixFloat(d.stroke.width);
            break;
        }
        default:
            break;
        }
        if (c.kind != CommandKind::PushLayer && c.kind != CommandKind::PopLayer && c.kind != CommandKind::DrawImage &&
            c.kind != CommandKind::Backdrop) {
            const Paint& paint = list.paints()[c.paint];
            mix(static_cast<std::uint64_t>(paint.kind));
            if (paint.kind == PaintKind::Pattern) {
                // A texture is structure, not colour: which pattern, at what period and angle.
                mix(static_cast<std::uint64_t>(paint.pattern.kind));
                mixFloat(paint.pattern.period);
                mixFloat(paint.pattern.angle);
            }
        }
    }
    return h;
}

} // namespace

// A knob or a slider seeds its generated look from its id when it has one, and from its title otherwise (High Wired
// Nerves' ask, 2026-10-03). Its macro knobs take a new name with every patch. Under Keel's parametric look a new name
// was a new face: 381 of the face's 3,136 pixels at 200 %, by its measurement.
KEEL_TEST(ui_a_control_with_an_id_keeps_its_generated_look_when_its_title_changes) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    auto knobs = std::make_shared<Recorder>(LookPart::Knob);
    auto sliders = std::make_shared<Recorder>(LookPart::Slider);
    rig.scene.addLook("test.knobs", knobs);
    rig.scene.addLook("test.sliders", sliders);
    Theme theme = Theme::defaultDark();
    theme.setName(look::kKnob, "test.knobs");
    theme.setName(look::kSlider, "test.sliders");
    rig.scene.setTheme(theme);
    Knob& knob = rig.scene.root().emplace<Knob>("Macro 1");
    place(knob, {10.0f, 10.0f, 80.0f, 110.0f});
    Slider& slider = rig.scene.root().emplace<Slider>();
    slider.setTitle("Macro 2");
    place(slider, {10.0f, 140.0f, 200.0f, 24.0f});
    DisplayList list;
    const auto seeds = [&] {
        static_cast<void>(rig.scene.paint(list)); // the whole tree, every time
        return std::pair<std::uint32_t, std::uint32_t>{knobs->lastSeed, sliders->lastSeed};
    };

    // No id: the title seeds the look, as it always did, so a new name is a new seed.
    const auto titled = seeds();
    knob.setTitle("Filter Cutoff");
    slider.setTitle("Tremolo Depth");
    const auto renamed = seeds();
    KEEL_CHECK(renamed.first != titled.first);
    KEEL_CHECK(renamed.second != titled.second);

    // With an id, the id seeds it, and a new name leaves the face as it was.
    knob.setId("highwirednerves.macro1");
    slider.setId("highwirednerves.macro2");
    const auto identified = seeds();
    knob.setTitle("A name the person gave");
    slider.setTitle("Another");
    const auto renamedAgain = seeds();
    KEEL_CHECK_EQ(renamedAgain.first, identified.first);
    KEEL_CHECK_EQ(renamedAgain.second, identified.second);
    KEEL_CHECK(identified.first != identified.second); // two ids, two looks
}

KEEL_TEST(ui_looks_resolve_the_element_s_own_then_its_family_then_all) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    auto recorder = std::make_shared<Recorder>(LookPart::Knob);
    rig.scene.addLook("test.recorder", recorder);
    Theme theme = Theme::defaultDark();
    theme.setName(look::kKnob, "test.recorder");
    rig.scene.setTheme(theme);
    Knob& drawn = rig.scene.root().emplace<Knob>("Drive");
    drawn.setOrigin(0.5f);
    drawn.setValue(0.8f);
    place(drawn, {10.0f, 10.0f, 80.0f, 110.0f});
    Knob& own = rig.scene.root().emplace<Knob>("Own");
    own.setLook(look::kParametric); // its own name wins over its family's
    place(own, {100.0f, 10.0f, 80.0f, 110.0f});
    Slider& slider = rig.scene.root().emplace<Slider>();
    place(slider, {10.0f, 140.0f, 200.0f, 24.0f});
    DisplayList list;
    static_cast<void>(rig.scene.paint(list));

    // The product's look drew the first knob, handed its face and its state.
    KEEL_CHECK_EQ(recorder->calls, 1);
    KEEL_CHECK(recorder->lastPart == LookPart::Knob);
    KEEL_CHECK(recorder->lastBox == drawn.children()[1]->bounds()); // the face element's rectangle
    KEEL_CHECK_NEAR(recorder->lastValue, 0.8f, 1e-6f);
    KEEL_CHECK_NEAR(recorder->lastOrigin, 0.5f, 1e-6f);
    KEEL_CHECK(recorder->lastEnabled);
    KEEL_CHECK_EQ(drawn.inkOutset(), 7.0f); // its reach, so what it paints is repainted with it
    KEEL_CHECK(resolveLook(own, LookPart::Knob) == builtinLook(themeKey(look::kParametric)));
    // The slider's family names nothing: it paints itself, with no outset.
    KEEL_CHECK(resolveLook(slider, LookPart::Slider) == nullptr);
    KEEL_CHECK_EQ(slider.inkOutset(), 0.0f);
    // "look.all" covers a family only through a look that paints it: the recorder paints knobs alone.
    theme.setName(look::kAll, "test.recorder");
    rig.scene.setTheme(theme);
    KEEL_CHECK(resolveLook(slider, LookPart::Slider) == nullptr);
    // A name nothing answers to falls back to the widget's own painting.
    theme.setName(look::kKnob, "no.such.look");
    theme.setName(look::kAll, {});
    rig.scene.setTheme(theme);
    KEEL_CHECK(resolveLook(drawn, LookPart::Knob) == nullptr);
    static_cast<void>(rig.scene.paint(list));
    KEEL_CHECK(countOf(list, CommandKind::StrokePath) >= 2); // the classic knob's arcs are back
    KEEL_CHECK_EQ(recorder->calls, 1);
}

KEEL_TEST(ui_looks_change_the_picture_and_never_the_behaviour) {
    // Two knobs, one drawn by the parametric look with every light on, one by itself, take the same
    // drag, wheel and keys: their values and their semantics stay identical throughout.
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    Knob& plain = rig.scene.root().emplace<Knob>("Drive");
    Knob& looked = rig.scene.root().emplace<Knob>("Drive");
    looked.setThemeOverride(visual::systemTheme(visual::System::Neon));
    for (Knob* k : {&plain, &looked}) {
        k->setDefaultValue(0.25f);
        k->setValue(0.25f);
        k->setFormatter([](float v) { return std::to_string(static_cast<int>(std::lround(v * 100.0f))) + " %"; });
    }
    place(plain, {10.0f, 10.0f, 90.0f, 120.0f});
    place(looked, {200.0f, 10.0f, 90.0f, 120.0f});
    rig.scene.layoutIfNeeded();
    const auto act = [&](Knob& k) {
        const Point c = k.sceneBounds().center();
        rig.scene.pointer(at(PointerKind::Down, c));
        rig.scene.pointer(at(PointerKind::Move, {c.x, c.y - 40.0f}, PointerButton::None));
        rig.scene.pointer(at(PointerKind::Up, {c.x, c.y - 40.0f}));
        PointerEvent wheel = at(PointerKind::Wheel, c, PointerButton::None);
        wheel.wheelY = 1.0f;
        rig.scene.pointer(wheel);
        rig.scene.setFocus(&k);
        rig.scene.key(key(Key::Right));
        rig.scene.key(key(Key::Right));
    };
    act(plain);
    act(looked);
    KEEL_CHECK_NEAR(plain.value(), 0.25f + 0.25f + 0.01f + 0.02f, 1e-4f);
    KEEL_CHECK_EQ(plain.value(), looked.value());
    KEEL_CHECK(plain.bounds().size() == looked.bounds().size()); // the look moved nothing either
    SemanticTree tree;
    rig.scene.semantics(tree);
    std::vector<const SemanticNode*> knobs;
    for (const SemanticNode& n : tree.nodes) {
        if (n.role == SemanticRole::Knob) {
            knobs.push_back(&n);
        }
    }
    KEEL_REQUIRE_EQ(knobs.size(), std::size_t{2});
    KEEL_CHECK(knobs[0]->name == knobs[1]->name);
    KEEL_CHECK(knobs[0]->value == knobs[1]->value);
    KEEL_CHECK(knobs[0]->value == "53 %");
    // And the pictures differ: the looked knob lit its arc with light.
    DisplayList list;
    static_cast<void>(rig.scene.paint(list));
    KEEL_CHECK(countOf(list, CommandKind::FillSoftStroke) >= 2);
    KEEL_CHECK(looked.inkOutset() > 0.0f);
    KEEL_CHECK_EQ(plain.inkOutset(), 0.0f);
}

KEEL_TEST(ui_looks_leave_fields_dropdowns_tabs_and_menus_working_as_they_were) {
    // A field, a dropdown with its menu and a strip of tabs, twice: one set drawn by Neon's look, the
    // other by the widgets themselves in the same theme with the look taken out, so their type and
    // metrics match. Each step goes to both sets; their text, caret, choices, sizes and semantics must
    // agree after every one, and only the pictures differ.
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    rig.scene.setSize({640.0f, 360.0f});
    constexpr float kApart = 320.0f;
    const Theme neon = visual::systemTheme(visual::System::Neon);
    Theme bare = neon;
    bare.setName(look::kAll, {});
    struct Set {
        TextField* field;
        Dropdown* dropdown;
        Tabs* tabs;
    };
    const auto build = [&rig](float x, const Theme& theme) {
        TextField& field = rig.scene.root().emplace<TextField>("Warm pad");
        Dropdown& dropdown = rig.scene.root().emplace<Dropdown>(std::vector<std::string>{"Warm", "Bright", "Dark", "Hollow"}, 0);
        Tabs& tabs = rig.scene.root().emplace<Tabs>();
        for (const char* page : {"Tone", "Space", "Output"}) {
            static_cast<void>(tabs.addTab(page));
        }
        place(field, {x, 10.0f, 220.0f, 26.0f});
        place(dropdown, {x, 50.0f, 180.0f, 26.0f});
        place(tabs, {x, 220.0f, 280.0f, 120.0f});
        field.setThemeOverride(theme);
        dropdown.setThemeOverride(theme);
        tabs.setThemeOverride(theme);
        return Set{&field, &dropdown, &tabs};
    };
    const std::array<Set, 2> sets{build(10.0f, bare), build(10.0f + kApart, neon)};
    const Set& plain = sets[0];
    const Set& looked = sets[1];
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(resolveLook(*plain.field, LookPart::Field) == nullptr);
    KEEL_CHECK(resolveLook(*looked.field, LookPart::Field) != nullptr);
    KEEL_CHECK(resolveLook(looked.tabs->tabButton(0), LookPart::Tab) != nullptr);

    // What each set showed while its menu was open.
    struct Open {
        bool open = false;
        bool drawnByLook = false;
        Size menu;
        std::optional<std::size_t> highlighted;
    };
    std::array<Open, 2> opened;
    const auto press = [&rig](Point p) {
        rig.scene.pointer(at(PointerKind::Down, p));
        rig.scene.pointer(at(PointerKind::Up, p));
    };
    const auto wheel = [&rig](Point p, float y) {
        PointerEvent e = at(PointerKind::Wheel, p, PointerButton::None);
        e.wheelY = y;
        rig.scene.pointer(e);
    };
    struct Step {
        const char* name;
        std::function<void(const Set&, Open&)> act;
    };
    const std::vector<Step> steps{
        {"a click in the field's text",
         [&](const Set& s, Open&) {
             const Rect f = s.field->sceneBounds();
             press({f.x + 34.0f, f.center().y});
         }},
        // Keys go where the focus is, and the last step left it in the other set: each keyboard step
        // gives it back to its own set first. Focus moves neither a field's caret nor its selection.
        {"typing",
         [&](const Set& s, Open&) {
             rig.scene.setFocus(s.field);
             rig.scene.key(typed("x"));
         }},
        {"Home and a selection",
         [&](const Set& s, Open&) {
             rig.scene.setFocus(s.field);
             rig.scene.key(key(Key::Home));
             for (int i = 0; i < 4; ++i) {
                 rig.scene.key(key(Key::Right, true));
             }
         }},
        {"typing over the selection",
         [&](const Set& s, Open&) {
             rig.scene.setFocus(s.field);
             for (const char* c : {"C", "o", "l", "d"}) {
                 rig.scene.key(typed(c));
             }
         }},
        {"End and Backspace",
         [&](const Set& s, Open&) {
             rig.scene.setFocus(s.field);
             rig.scene.key(key(Key::End));
             rig.scene.key(key(Key::Backspace));
         }},
        {"the wheel on the dropdown", [&](const Set& s, Open&) { wheel(s.dropdown->toScene(s.dropdown->boxRect().center()), -1.0f); }},
        {"keys on the dropdown",
         [&](const Set& s, Open&) {
             rig.scene.setFocus(s.dropdown);
             rig.scene.key(key(Key::End));
             rig.scene.key(key(Key::Up));
         }},
        {"its menu: a press to open, a key, a paint, a click to choose",
         [&](const Set& s, Open& o) {
             press(s.dropdown->toScene(s.dropdown->boxRect().center()));
             rig.scene.key(key(Key::Down));
             rig.scene.layoutIfNeeded();
             Menu* menu = s.dropdown->menu();
             o.open = s.dropdown->isOpen();
             if (menu == nullptr || !o.open) {
                 return;
             }
             o.drawnByLook = resolveLook(*menu, LookPart::MenuItem) != nullptr;
             o.menu = s.dropdown->popup()->content().bounds().size();
             o.highlighted = menu->highlighted();
             DisplayList list;
             static_cast<void>(rig.scene.paint(list));
             press(menu->toScene(menu->itemRect(1).center()));
         }},
        {"a click on a tab", [&](const Set& s, Open&) { press(s.tabs->tabButton(1).sceneBounds().center()); }},
        {"the arrows along the strip",
         [&](const Set& s, Open&) {
             rig.scene.setFocus(&s.tabs->tabButton(s.tabs->selected()));
             rig.scene.key(key(Key::Right));
             rig.scene.key(key(Key::Right));
             rig.scene.key(key(Key::Left));
         }},
    };
    for (const Step& step : steps) {
        for (std::size_t i = 0; i < sets.size(); ++i) {
            step.act(sets[i], opened[i]);
        }
        const bool same = plain.field->text() == looked.field->text() && plain.field->caret() == looked.field->caret() &&
                          plain.field->anchor() == looked.field->anchor() && plain.dropdown->selected() == looked.dropdown->selected() &&
                          plain.dropdown->isOpen() == looked.dropdown->isOpen() && plain.tabs->selected() == looked.tabs->selected();
        if (!same) {
            std::printf("    the sets part after %s: \"%s\" / \"%s\", caret %zu / %zu, choice %zu / %zu, tab %zu / %zu\n", step.name,
                        plain.field->text().c_str(), looked.field->text().c_str(), plain.field->caret(), looked.field->caret(),
                        plain.dropdown->selected(), looked.dropdown->selected(), plain.tabs->selected(), looked.tabs->selected());
        }
        KEEL_CHECK(same);
    }
    // Where the steps led: "Warm" replaced by "Cold", one letter typed where the click put the caret and
    // the last deleted; Bright chosen from the menu; the middle tab.
    KEEL_CHECK(plain.field->text().starts_with("Cold"));
    KEEL_CHECK_EQ(plain.field->text().size(), std::size_t{8});
    KEEL_CHECK_EQ(plain.dropdown->selected(), std::size_t{1});
    KEEL_CHECK(!plain.dropdown->isOpen());
    KEEL_CHECK_EQ(plain.tabs->selected(), std::size_t{1});
    // Both menus opened on the same highlight at the same size; only the looked one was drawn by the look.
    KEEL_CHECK(opened[0].open && opened[1].open);
    KEEL_CHECK(opened[0].highlighted == std::optional<std::size_t>{3});
    KEEL_CHECK(opened[0].highlighted == opened[1].highlighted);
    KEEL_CHECK(opened[0].menu == opened[1].menu);
    KEEL_CHECK(!opened[0].drawnByLook);
    KEEL_CHECK(opened[1].drawnByLook);
    // The look moved nothing: every element of the two sets stands at the same place, one set apart.
    KEEL_CHECK(plain.field->bounds().size() == looked.field->bounds().size());
    KEEL_CHECK(plain.dropdown->boxRect() == looked.dropdown->boxRect());
    for (std::size_t i = 0; i < plain.tabs->tabCount(); ++i) {
        const Rect a = plain.tabs->tabButton(i).sceneBounds();
        const Rect b = looked.tabs->tabButton(i).sceneBounds();
        KEEL_CHECK(a.size() == b.size());
        KEEL_CHECK_NEAR(a.x + kApart, b.x, 1e-3f);
    }
    // The semantics agree node for node: roles, names, values and states.
    rig.scene.setFocus(nullptr);
    SemanticTree tree;
    rig.scene.semantics(tree);
    std::array<std::vector<const SemanticNode*>, 2> sides;
    for (const SemanticNode& n : tree.nodes) {
        if (n.parent != SemanticNode::kNoParent) {
            sides[n.sceneBounds.x < 10.0f + kApart - 1.0f ? 0 : 1].push_back(&n);
        }
    }
    KEEL_REQUIRE_EQ(sides[0].size(), sides[1].size());
    KEEL_CHECK_EQ(sides[0].size(), std::size_t{6}); // the field, the dropdown, the strip and its three tabs
    for (std::size_t i = 0; i < sides[0].size(); ++i) {
        const SemanticNode& a = *sides[0][i];
        const SemanticNode& b = *sides[1][i];
        const bool agree = a.role == b.role && a.name == b.name && a.value == b.value && a.checked == b.checked && a.selected == b.selected &&
                           a.expanded == b.expanded && a.enabled == b.enabled && a.focusable == b.focusable && a.itemCount == b.itemCount &&
                           a.selectedItem == b.selectedItem && a.sceneBounds.size() == b.sceneBounds.size();
        if (!agree) {
            std::printf("    node %zu differs: \"%s\" = \"%s\" / \"%s\" = \"%s\"\n", i, a.name.c_str(), a.value.c_str(), b.name.c_str(), b.value.c_str());
        }
        KEEL_CHECK(agree);
    }
    // And the pictures differ: the looked strip reaches past its titles with its light, the other does not.
    KEEL_CHECK(looked.tabs->tabButton(1).inkOutset() > 0.0f);
    KEEL_CHECK_EQ(plain.tabs->tabButton(1).inkOutset(), 0.0f);
}

KEEL_TEST(ui_a_dropdown_s_mark_keeps_out_of_its_text_however_tall_the_box) {
    // A dropdown clips its text Dropdown::kChevronWidth + kPadX short of its box's right edge, and the
    // look's mark keeps to that strip: in a box of a control's height, and in one three times as tall,
    // where a mark that grew with its box would reach into the words.
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    for (const float height : {26.0f, 80.0f}) {
        for (const char* mark : {"chevron", "triangle", "arrows"}) {
            Scene scene;
            scene.setFonts(rig.fonts.get());
            scene.setSize({300.0f, 200.0f});
            Theme theme = visual::systemTheme(visual::System::Studio);
            theme.setName(look::part::kFieldShape, "box"); // a box draws no path: every path is the mark
            theme.setName(look::part::kDropdownMark, mark);
            scene.setTheme(theme);
            Dropdown& d = scene.root().emplace<Dropdown>(std::vector<std::string>{"A long name for a choice"}, 0);
            place(d, {20.0f, 20.0f, 200.0f, height});
            scene.layoutIfNeeded();
            DisplayList list;
            static_cast<void>(scene.paint(list));
            const Rect box = d.boxRect();
            const float strip = d.toScene({box.right(), box.y}).x - (Dropdown::kChevronWidth + Dropdown::kPadX);
            float leftmost = 1.0e9f;
            std::size_t paths = 0;
            for (const Command& c : list.commands()) {
                if (c.kind != CommandKind::StrokePath && c.kind != CommandKind::FillPath) {
                    continue;
                }
                ++paths;
                const Transform& t = list.transforms()[c.transform];
                for (const Point p : list.path(c.geometry).points) {
                    leftmost = std::min(leftmost, t.apply(p).x);
                }
            }
            KEEL_CHECK(paths >= 1u);
            // The widest half stroke a mark draws is 1.4 dips (0.03 of its largest square).
            const bool clear = leftmost - 1.4f >= strip;
            if (!clear) {
                std::printf("    the %s mark in a box %.0f tall reaches %.1f dips into the text's strip\n", mark, static_cast<double>(height),
                            static_cast<double>(strip - (leftmost - 1.4f)));
            }
            KEEL_CHECK(clear);
        }
    }
}

KEEL_TEST(ui_lists_tables_menus_and_scroll_views_hand_a_look_their_parts) {
    // A list's box, each row it shows and its bar; a table's titles and rows; a scroll view's and a
    // text area's bar; a popup's frame (docs/VISUAL_SYSTEM.md §14). The look is handed each where the
    // widget keeps it - a row's band short of the bar, a bar's track with the thumb on it from origin
    // to value, just where the widget takes hold of it - and the widget's ink outset is the largest
    // reach of what it painted, set once: set part by part it would change every paint and ask for
    // another, so a scene with lists in it would never be still.
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    rig.scene.setSize({640.0f, 400.0f});
    auto every = std::make_shared<Everything>();
    rig.scene.addLook("test.everything", every);
    Theme theme = Theme::defaultDark();
    theme.setName(look::kAll, "test.everything");
    rig.scene.setTheme(theme);

    ListView& list = rig.scene.root().emplace<ListView>();
    std::vector<ListRow> rows(30);
    rows[0].text = "Factory";
    rows[0].header = true;
    for (std::size_t i = 1; i < rows.size(); ++i) {
        rows[i].text = "Preset " + std::to_string(i);
    }
    list.setRows(std::move(rows));
    list.setSelected(2);
    place(list, {10.0f, 10.0f, 200.0f, 160.0f});
    TableView& table = rig.scene.root().emplace<TableView>();
    std::vector<TableColumn> columns(2);
    columns[0].title = "Source";
    columns[1].title = "Amount";
    table.setColumns(std::move(columns));
    std::vector<TableRow> cells(3);
    cells[0].cells = {"LFO", "35%"};
    cells[1].cells = {"Envelope", "12%"};
    cells[2].cells = {"Velocity", "60%"};
    table.setRows(std::move(cells));
    place(table, {230.0f, 10.0f, 240.0f, 100.0f});
    ScrollView& scroll = rig.scene.root().emplace<ScrollView>();
    Panel& tall = scroll.content().emplace<Panel>();
    tall.layoutStyle().height = 400.0f;
    place(scroll, {490.0f, 10.0f, 120.0f, 120.0f});
    TextArea& area = rig.scene.root().emplace<TextArea>(std::string(40, 'x') + std::string(30, '\n') + "end");
    place(area, {230.0f, 130.0f, 240.0f, 80.0f});
    ScrollView& wide = rig.scene.root().emplace<ScrollView>(); // scrolls across, and only across
    wide.setHorizontalScrolling(true);
    Panel& broad = wide.content().emplace<Panel>();
    broad.layoutStyle().width = 600.0f;
    broad.layoutStyle().height = 40.0f;
    place(wide, {490.0f, 150.0f, 120.0f, 80.0f});
    rig.scene.layoutIfNeeded();
    DisplayList drawn;
    static_cast<void>(rig.scene.paint(drawn));

    // The list: its box, the rows in view with their places and states, the title among them, and
    // its bar on its track.
    const std::vector<Everything::Call> boxes = every->of(LookPart::List);
    KEEL_REQUIRE_EQ(boxes.size(), std::size_t{2}); // the list's and the table's
    KEEL_CHECK(boxes[0].box == list.localBounds());
    const std::vector<Everything::Call> listRows = [&] {
        std::vector<Everything::Call> out;
        for (const Everything::Call& c : every->of(LookPart::Row)) {
            if (c.box.width < 190.0f && c.box.width > 150.0f) { // the list's bands, not the table's
                out.push_back(c);
            }
        }
        return out;
    }();
    KEEL_REQUIRE(listRows.size() >= 7u);
    KEEL_CHECK(listRows[0].state.header);
    KEEL_CHECK(!listRows[1].state.header && !listRows[1].state.checked);
    KEEL_CHECK(listRows[2].state.checked);
    KEEL_CHECK_EQ(listRows[3].state.index, 3u);
    // A band stops short of the bar: two dips in from the left, the bar and its gap at the right.
    KEEL_CHECK_NEAR(listRows[1].box.x, 2.0f, 1e-4f);
    KEEL_CHECK_NEAR(listRows[1].box.right(), 200.0f - 2.0f - ListView::kScrollbarWidth - 2.0f, 1e-4f);
    KEEL_CHECK_NEAR(listRows[1].box.y, list.rowRect(1).y, 1e-4f);
    const std::vector<Everything::Call> bars = every->of(LookPart::Scrollbar);
    KEEL_REQUIRE_EQ(bars.size(), std::size_t{4}); // the list's, the scroll view's, the text area's and the wide view's
    // The wide view's bar runs across, along the foot of the view, its thumb a share of the width.
    const auto across = std::find_if(bars.begin(), bars.end(), [](const Everything::Call& c) { return !c.state.vertical; });
    KEEL_REQUIRE(across != bars.end());
    KEEL_CHECK_NEAR(across->box.height, ScrollView::kScrollbarWidth, 1e-4f);
    KEEL_CHECK(across->box.width > 60.0f);
    KEEL_CHECK_NEAR(across->state.origin, 0.0f, 1e-5f);
    KEEL_CHECK(across->state.value > 0.1f && across->state.value < 0.5f); // 120 of 600 dips in view, less the gutter
    const Everything::Call& listBar = bars[0];
    KEEL_CHECK(listBar.state.vertical);
    KEEL_CHECK(listBar.box == (Rect{200.0f - ListView::kScrollbarWidth - 2.0f, 2.0f, ListView::kScrollbarWidth, 156.0f}));
    // At the top, the thumb starts where the track does, and its length is the share of the rows in
    // view, as the widget sizes the thumb it hit-tests.
    KEEL_CHECK_NEAR(listBar.state.origin, 0.0f, 1e-5f);
    KEEL_CHECK_NEAR(listBar.state.value * 156.0f, std::clamp(156.0f * 160.0f / list.contentHeight(), 20.0f, 156.0f), 1e-3f);
    // Scrolled to the end, the thumb ends where the track does.
    list.setScrollOffset(1.0e6f);
    every->calls.clear();
    static_cast<void>(rig.scene.paint(drawn));
    KEEL_REQUIRE(!every->of(LookPart::Scrollbar).empty());
    KEEL_CHECK_NEAR(every->of(LookPart::Scrollbar)[0].state.value, 1.0f, 1e-5f);

    // The table: its titles a row of their own above the rows, each row with its place.
    const std::vector<Everything::Call> tableRows = [&] {
        std::vector<Everything::Call> out;
        for (const Everything::Call& c : every->of(LookPart::Row)) {
            if (c.box.width > 200.0f) {
                out.push_back(c);
            }
        }
        return out;
    }();
    KEEL_REQUIRE_EQ(tableRows.size(), std::size_t{4});
    KEEL_CHECK(tableRows[0].state.header);
    KEEL_CHECK_NEAR(tableRows[0].box.y, 0.0f, 1e-4f);
    KEEL_CHECK(!tableRows[1].state.header);
    KEEL_CHECK_EQ(tableRows[2].state.index, 1u);

    // Each widget's outset is the largest reach it painted: a list and a table with a bar 9, a table
    // without one 4, a scroll view 9. A second paint changes none of them, and the scene is still.
    KEEL_CHECK_EQ(list.inkOutset(), 9.0f);
    KEEL_CHECK_EQ(table.inkOutset(), 4.0f);
    KEEL_CHECK_EQ(scroll.inkOutset(), 9.0f);
    KEEL_CHECK_EQ(area.inkOutset(), 9.0f);
    static_cast<void>(rig.scene.paint(drawn));
    KEEL_CHECK(!rig.scene.needsPaint());

    // A popup's frame is handed to the look that draws popups; where none does, it is a panel.
    Popup& popup = rig.scene.root().emplace<Popup>();
    popup.setContentSize({160.0f, 90.0f});
    popup.open();
    rig.scene.layoutIfNeeded();
    every->calls.clear();
    static_cast<void>(rig.scene.paint(drawn));
    KEEL_REQUIRE_EQ(every->of(LookPart::Popup).size(), std::size_t{1});
    KEEL_CHECK(every->of(LookPart::Popup)[0].box == popup.content().localBounds());
    every->refused = LookPart::Popup;
    popup.content().requestPaint();
    every->calls.clear();
    static_cast<void>(rig.scene.paint(drawn));
    KEEL_CHECK(every->of(LookPart::Popup).empty());
    const std::vector<Everything::Call> panels = every->of(LookPart::Panel);
    KEEL_CHECK(std::any_of(panels.begin(), panels.end(), [&](const Everything::Call& c) { return c.box == popup.content().localBounds(); }));
}

KEEL_TEST(ui_a_table_s_rows_never_paint_over_its_titles) {
    // A row scrolled partly up under the column titles is cut where they end, drawn by a look or by
    // the table itself. Until §14 its band and its words were drawn over the titles.
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    for (const bool looked : {false, true}) {
        Scene scene;
        scene.setFonts(rig.fonts.get());
        scene.setSize({400.0f, 300.0f});
        const Theme theme = looked ? visual::systemTheme(visual::System::Studio) : Theme::defaultDark();
        scene.setTheme(theme);
        TableView& table = scene.root().emplace<TableView>();
        std::vector<TableColumn> columns(2);
        columns[0].title = "Source";
        columns[1].title = "Amount";
        table.setColumns(std::move(columns));
        std::vector<TableRow> rows(20);
        for (std::size_t i = 0; i < rows.size(); ++i) {
            rows[i].cells = {"Row " + std::to_string(i), "35%"};
        }
        table.setRows(std::move(rows));
        table.setSelected(2); // in view either way: choosing a row scrolls it into view at the next paint
        place(table, {20.0f, 20.0f, 240.0f, 120.0f});
        scene.layoutIfNeeded();
        table.setScrollOffset(0.5f * table.rowHeight()); // the first row half under the titles
        DisplayList list;
        static_cast<void>(scene.paint(list));
        const float titlesFoot = table.sceneBounds().y + table.headerHeight();
        const Color words = theme.color(theme::kColorText);
        int rowsDrawn = 0;
        for (const Command& c : list.commands()) {
            if (c.kind != CommandKind::DrawGlyphs || list.paints()[c.paint].color != words) {
                continue; // the titles are secondary text
            }
            ++rowsDrawn;
            if (c.clip.y < titlesFoot - 0.01f) {
                std::printf("    %s: a row's words clipped from %.1f, above the titles' foot at %.1f\n", looked ? "looked" : "plain",
                            static_cast<double>(c.clip.y), static_cast<double>(titlesFoot));
            }
            KEEL_CHECK(c.clip.y >= titlesFoot - 0.01f);
        }
        KEEL_CHECK(rowsDrawn >= 4);
        KEEL_CHECK_NEAR(table.scrollOffset(), 0.5f * table.rowHeight(), 1e-4f); // the scroll held through the paint
    }
}

namespace {

struct Family {
    const char* token;
    ThemeKey key;
    std::vector<std::string_view> choices;
    LookPart part;
};

Element& widgetFor(Element& root, LookPart part) {
    switch (part) {
    case LookPart::Knob: {
        Knob& k = root.emplace<Knob>("K");
        k.setValue(0.62f);
        place(k, {40.0f, 20.0f, 90.0f, 110.0f});
        return k;
    }
    case LookPart::Slider: {
        Slider& s = root.emplace<Slider>();
        s.setValue(0.62f);
        place(s, {40.0f, 40.0f, 180.0f, 28.0f});
        return s;
    }
    case LookPart::Toggle: {
        Toggle& t = root.emplace<Toggle>("On", true);
        place(t, {40.0f, 40.0f, 90.0f, 28.0f});
        return t;
    }
    case LookPart::Button: {
        Button& b = root.emplace<Button>("Play");
        place(b, {40.0f, 40.0f, 90.0f, 30.0f});
        return b;
    }
    case LookPart::Panel: {
        Panel& p = root.emplace<Panel>();
        place(p, {40.0f, 30.0f, 140.0f, 100.0f});
        return p;
    }
    case LookPart::Meter: {
        Meter& m = root.emplace<Meter>(2, false);
        const std::array<float, 2> peaks{0.7f, 0.95f};
        m.setLevels(peaks);
        m.setAnimating(false);
        place(m, {40.0f, 40.0f, 180.0f, 16.0f});
        return m;
    }
    case LookPart::Field: {
        TextField& f = root.emplace<TextField>("Warm pad");
        place(f, {40.0f, 40.0f, 180.0f, 26.0f});
        return f;
    }
    case LookPart::Dropdown: {
        Dropdown& d = root.emplace<Dropdown>(std::vector<std::string>{"Warm", "Bright"}, 0);
        place(d, {40.0f, 40.0f, 150.0f, 26.0f});
        return d;
    }
    case LookPart::Tab: {
        Tabs& t = root.emplace<Tabs>();
        for (const char* page : {"Tone", "Space", "Output"}) {
            static_cast<void>(t.addTab(page));
        }
        place(t, {20.0f, 30.0f, 260.0f, 40.0f});
        return t;
    }
    case LookPart::MenuItem: {
        Menu& m = root.emplace<Menu>();
        std::vector<MenuItem> items(4);
        items[0].text = "Warm";
        items[0].checked = true;
        items[1].text = "Bright";
        items[2].separator = true;
        items[3].text = "Dark";
        m.setItems(std::move(items));
        m.setHighlighted(0);
        place(m, {40.0f, 20.0f, 180.0f, 120.0f});
        return m;
    }
    case LookPart::Tooltip: {
        // The scene draws the tooltip; the button is what it belongs to.
        Button& b = root.emplace<Button>("Play");
        b.setTooltip("Plays the loop");
        place(b, {40.0f, 40.0f, 90.0f, 30.0f});
        return b;
    }
    case LookPart::Popup: {
        // Open, its frame centred on the scene.
        Popup& p = root.emplace<Popup>();
        p.setContentSize({160.0f, 100.0f});
        p.open();
        return p;
    }
    case LookPart::List:
    case LookPart::Row: {
        // Titles, and rows enough for a stripe, the second chosen.
        TableView& t = root.emplace<TableView>();
        std::vector<TableColumn> columns(2);
        columns[0].title = "Name";
        columns[0].width = 120.0f;
        columns[1].title = "Value";
        t.setColumns(std::move(columns));
        std::vector<TableRow> rows;
        for (const char* name : {"Cutoff", "Drive", "Mix", "Width"}) {
            TableRow row;
            row.cells = {name, "35%"};
            rows.push_back(std::move(row));
        }
        t.setRows(std::move(rows));
        t.setSelected(1);
        place(t, {20.0f, 20.0f, 240.0f, 130.0f});
        return t;
    }
    case LookPart::Scrollbar: {
        // More rows than fit, so the bar shows.
        ListView& l = root.emplace<ListView>();
        std::vector<ListRow> rows(30);
        for (std::size_t i = 0; i < rows.size(); ++i) {
            rows[i].text = "Preset " + std::to_string(i + 1);
        }
        l.setRows(std::move(rows));
        place(l, {40.0f, 20.0f, 200.0f, 140.0f});
        return l;
    }
    case LookPart::Ground: {
        // The editor's ground, which no part of the parametric look paints (visual_ground_test.cpp).
        Panel& p = root.emplace<Panel>();
        p.setGround(true);
        place(p, {0.0f, 0.0f, 280.0f, 180.0f});
        return p;
    }
    }
    return root;
}

/// Everything `e` and what it holds can paint, in scene coordinates.
Rect inkOfTree(const Element& e) {
    Rect ink = e.inkBounds();
    for (const auto& child : e.children()) {
        if (child->visible()) {
            ink = ink.unionWith(inkOfTree(*child));
        }
    }
    return ink;
}

} // namespace

KEEL_TEST(ui_looks_every_part_draws_geometry_of_its_own_within_its_reach) {
    // Each choice of each part, alone on the same ground with every other token the same, draws a
    // different shape: none is a recolouring of another (the signature leaves colour out). And
    // whatever it draws stays inside the element's ink bounds, so it is repainted with it. Each part
    // is drawn in its fullest state: a checked and highlighted menu row, a selected tab, a shown
    // tooltip, a focused field.
    // The choices come from the look's own vocabulary (look::partVocabulary), which a person picks
    // from in the explorer: a choice listed there that the look did not parse would draw its
    // default here, the same as the first choice, and fail.
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    std::vector<Family> families;
    for (const look::PartVocabulary& part : look::partVocabulary()) {
        families.push_back({part.name.data(), part.token, std::vector<std::string_view>(part.choices.begin(), part.choices.end()), part.family});
    }
    KEEL_CHECK_EQ(families.size(), std::size_t{20});
    int drawn = 0;
    for (const Family& family : families) {
        std::vector<std::uint64_t> seen;
        for (const std::string_view choice : family.choices) {
            Scene scene;
            scene.setFonts(rig.fonts.get());
            scene.setSize({300.0f, 200.0f});
            Theme theme = visual::systemTheme(visual::System::Studio);
            theme.setName(family.key, choice);
            theme.setMetric(look::metric::kLight, 0.6f);
            theme.setMetric(look::metric::kShadow, 0.0f);
            scene.setTheme(theme);
            Element& widget = widgetFor(scene.root(), family.part);
            if (family.part == LookPart::Field) {
                scene.setFocus(&widget); // an active field draws its widest: a lit rule, a heavier edge
            }
            Rect tooltip;
            if (family.part == LookPart::Tooltip) {
                // Rest the pointer on the button past the delay: the scene shows the tooltip.
                scene.layoutIfNeeded();
                static_cast<void>(scene.frame(0.0));
                scene.pointer(at(PointerKind::Move, widget.sceneBounds().center()));
                static_cast<void>(scene.frame(1.0));
                KEEL_REQUIRE(scene.tooltipVisible());
                const Look* look = builtinLook(themeKey(look::kParametric));
                KEEL_REQUIRE(look != nullptr);
                const float reach = look->reach(LookPart::Tooltip, scene.tooltipRect(), theme);
                tooltip = scene.tooltipRect().outset(reach, reach);
            }
            DisplayList list;
            static_cast<void>(scene.paint(list));
            const std::uint64_t signature = shapeSignature(list);
            const bool fresh = std::find(seen.begin(), seen.end(), signature) == seen.end();
            if (!fresh) {
                std::printf("    %s \"%.*s\" draws what another choice draws\n", family.token, static_cast<int>(choice.size()), choice.data());
            }
            KEEL_CHECK(fresh);
            seen.push_back(signature);
            const Rect ink = tooltip.isEmpty() ? inkOfTree(widget) : inkOfTree(widget).unionWith(tooltip);
            const Rect content = list.contentBounds();
            const bool inside = content.x >= ink.x - 0.5f && content.y >= ink.y - 0.5f && content.right() <= ink.right() + 0.5f &&
                                content.bottom() <= ink.bottom() + 0.5f;
            if (!inside) {
                std::printf("    %s \"%.*s\" paints %.1f,%.1f %.1fx%.1f beyond its ink %.1f,%.1f %.1fx%.1f\n", family.token,
                            static_cast<int>(choice.size()), choice.data(), static_cast<double>(content.x), static_cast<double>(content.y),
                            static_cast<double>(content.width), static_cast<double>(content.height), static_cast<double>(ink.x),
                            static_cast<double>(ink.y), static_cast<double>(ink.width), static_cast<double>(ink.height));
            }
            KEEL_CHECK(inside);
            ++drawn;
        }
    }
    KEEL_CHECK_EQ(drawn, 106);
}

KEEL_TEST(ui_hand_drawn_outlines_stay_within_their_reach_unlit) {
    // A line drawn by hand overshoots its corners and bows out of its sides (sketchRect). Lit, a
    // part's glow reaches further than that, and the test above cannot tell the two apart: a panel's
    // rough edge went past the panel's reach for as long as nothing lit it, until §14 found it. So,
    // unlit and casting no shadow: every point that steers each hand-drawn stroke - a curve lies
    // inside its points - stands, with half the stroke's width, within the reach of the element that
    // drew it. (A recording's own bounds are no measure here: they widen a stroke for mitred joins
    // that a round-capped line never makes.)
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    struct Case {
        const char* what;
        ThemeKey token;
        const char* choice;
        LookPart part;
    };
    const std::array<Case, 6> cases{{{"a rough panel edge", look::part::kPanelEdge, "rough", LookPart::Panel},
                                     {"a hand-drawn popup", look::part::kPopupFrame, "sketch", LookPart::Popup},
                                     {"a hand-drawn field", look::part::kFieldShape, "sketch", LookPart::Field},
                                     {"a hand-drawn list", look::part::kFieldShape, "sketch", LookPart::List},
                                     {"a hand-drawn scroll thumb", look::part::kScrollbarStyle, "sketch", LookPart::Scrollbar},
                                     {"a hand-drawn tooltip", look::part::kTooltipShape, "sketch", LookPart::Tooltip}}};
    for (const float roughness : {0.0f, 0.5f, 1.0f}) {
        for (const Case& c : cases) {
            Scene scene;
            scene.setFonts(rig.fonts.get());
            scene.setSize({300.0f, 200.0f});
            Theme theme = visual::systemTheme(visual::System::Studio);
            theme.setName(c.token, c.choice);
            theme.setMetric(look::metric::kLight, 0.0f);
            theme.setMetric(look::metric::kShadow, 0.0f);
            theme.setMetric(look::metric::kRoughness, roughness);
            scene.setTheme(theme);
            Element& widget = widgetFor(scene.root(), c.part == LookPart::List ? LookPart::Scrollbar : c.part);
            if (c.part == LookPart::Field) {
                scene.setFocus(&widget); // an active field's outline is its heaviest
            }
            Rect tooltip;
            if (c.part == LookPart::Tooltip) {
                scene.layoutIfNeeded();
                static_cast<void>(scene.frame(0.0));
                scene.pointer(at(PointerKind::Move, widget.sceneBounds().center()));
                static_cast<void>(scene.frame(1.0));
                KEEL_REQUIRE(scene.tooltipVisible());
                const float reach = builtinLook(themeKey(look::kParametric))->reach(LookPart::Tooltip, scene.tooltipRect(), theme);
                tooltip = scene.tooltipRect().outset(reach, reach);
            }
            DisplayList list;
            static_cast<void>(scene.paint(list));
            // A popup covers the whole scene; what is drawn by hand is its frame, its panel.
            const Element& drew = c.part == LookPart::Popup ? static_cast<Element&>(static_cast<Popup&>(widget).content()) : widget;
            const Rect ink = tooltip.isEmpty() ? inkOfTree(drew) : tooltip;
            int strokes = 0;
            float worst = -1.0e9f; // how far past the ink the furthest point lands, stroke and all
            for (const Command& command : list.commands()) {
                if (command.kind != CommandKind::StrokePath) {
                    continue;
                }
                ++strokes;
                const Transform& t = list.transforms()[command.transform];
                const float half = 0.5f * list.strokes()[command.stroke].width;
                for (const Point p : list.path(command.geometry).points) {
                    const Point q = t.apply(p);
                    worst = std::max({worst, ink.x - (q.x - half), (q.x + half) - ink.right(), ink.y - (q.y - half), (q.y + half) - ink.bottom()});
                }
            }
            std::printf("    %s, roughness %.1f: %d strokes, the furthest point %.2f dips %s its ink\n", c.what, static_cast<double>(roughness),
                        strokes, static_cast<double>(std::abs(worst)), worst > 0.0f ? "past" : "inside");
            KEEL_CHECK(strokes >= 1);
            KEEL_CHECK(worst <= 0.0f);
        }
    }
}

KEEL_TEST(ui_look_vocabulary_names_every_token_as_the_look_and_its_json_read_it) {
    // The explorer offers a person exactly this vocabulary (docs/VISUAL_SYSTEM.md §12), so each
    // entry must be the token the look reads, under the name theme JSON writes it with, and every
    // one must survive a trip through that JSON: an edit the file dropped would be lost on export.
    Theme every = visual::systemTheme(visual::System::Studio);
    std::vector<ThemeKey> seen;
    for (const look::PartVocabulary& part : look::partVocabulary()) {
        KEEL_CHECK(themeKey(part.name) == part.token);
        KEEL_CHECK(!part.choices.empty());
        seen.push_back(part.token);
        every.setName(part.token, part.choices.back());
    }
    for (const look::MetricVocabulary& metric : look::metricVocabulary()) {
        KEEL_CHECK(themeKey("metric." + std::string(metric.name)) == metric.token);
        KEEL_CHECK(metric.minimum < metric.maximum);
        KEEL_CHECK(metric.fallback >= metric.minimum && metric.fallback <= metric.maximum);
        seen.push_back(metric.token);
        every.setMetric(metric.token, metric.whole ? std::round(0.5f * (metric.minimum + metric.maximum)) : 0.5f * (metric.minimum + metric.maximum));
    }
    std::uint32_t shade = 0x102030;
    for (const look::InkVocabulary& ink : look::inkVocabulary()) {
        KEEL_CHECK(themeKey("color." + std::string(ink.name)) == ink.token);
        seen.push_back(ink.token);
        every.setColor(ink.token, Color::hexRgb(shade));
        shade += 0x0b0705;
    }
    std::sort(seen.begin(), seen.end());
    KEEL_CHECK(std::adjacent_find(seen.begin(), seen.end()) == seen.end());
    KEEL_CHECK_EQ(seen.size(), std::size_t{20 + 16 + 14});
    Theme back;
    KEEL_REQUIRE(back.mergeJson(visual::themeJson(every)).ok());
    for (const look::PartVocabulary& part : look::partVocabulary()) {
        KEEL_CHECK(back.name(part.token) == every.name(part.token));
    }
    for (const look::MetricVocabulary& metric : look::metricVocabulary()) {
        KEEL_CHECK(back.has(metric.token) && back.metric(metric.token) == every.metric(metric.token));
    }
    for (const look::InkVocabulary& ink : look::inkVocabulary()) {
        KEEL_CHECK(back.has(ink.token) && back.color(ink.token) == every.color(ink.token));
        // An ink the theme sets is drawn in exactly that colour.
        KEEL_CHECK(look::effectiveInk(every, ink.token) == every.color(ink.token));
    }

    // An ink the theme does not set is drawn in what it falls back to: the general token, or the
    // ink named, as the look reads it. The pointer is a light for a dot or a glow and a mark for
    // the rest; the highlight is the selection.
    Theme bare = Theme::defaultDark();
    bare.setName(look::kAll, look::kParametric);
    for (const look::InkVocabulary& ink : look::inkVocabulary()) {
        if (ink.token == look::ink::kPointer) {
            continue;
        }
        const bool viaInk = std::any_of(look::inkVocabulary().begin(), look::inkVocabulary().end(),
                                        [&](const look::InkVocabulary& other) { return other.token == ink.fallsBackTo; });
        const Color expected = viaInk ? look::effectiveInk(bare, ink.fallsBackTo) : bare.color(ink.fallsBackTo);
        if (look::effectiveInk(bare, ink.token) != expected) {
            std::printf("    %.*s is not drawn in what it falls back to\n", static_cast<int>(ink.name.size()), ink.name.data());
        }
        KEEL_CHECK(look::effectiveInk(bare, ink.token) == expected);
    }
    bare.setName(look::part::kKnobIndicator, "line");
    KEEL_CHECK(look::effectiveInk(bare, look::ink::kPointer) == look::effectiveInk(bare, look::ink::kMark));
    bare.setName(look::part::kKnobIndicator, "dot");
    KEEL_CHECK(look::effectiveInk(bare, look::ink::kPointer) == look::effectiveInk(bare, look::ink::kLit));
}

KEEL_TEST(ui_visual_systems_are_complete_distinct_and_readable) {
    std::vector<std::uint64_t> choices;
    for (int i = 0; i < static_cast<int>(visual::System::Count); ++i) {
        const auto system = static_cast<visual::System>(i);
        const Theme t = visual::systemTheme(system);
        if (system != visual::System::Classic) {
            KEEL_CHECK(t.nameKey(look::kAll) == themeKey(look::kParametric));
        }
        // Nominal contrast: text on the panel as it composites over the background. A floor, not a
        // certification: artwork, glass over colour and glows need rendered checks.
        const Color bg = t.color(theme::kColorBackground).withAlpha(1.0f);
        const Color panel = t.color(theme::kColorSurface);
        const Color seen = Color::lerp(bg, panel.withAlpha(1.0f), std::clamp(panel.a, 0.0f, 1.0f));
        const double text = visual::contrast(t.color(theme::kColorText).withAlpha(1.0f), seen);
        const double muted = visual::contrast(t.color(theme::kColorTextMuted).withAlpha(1.0f), seen);
        std::printf("    %-18.*s text %4.1f:1  muted %4.1f:1\n", static_cast<int>(visual::systemName(system).size()),
                    visual::systemName(system).data(), text, muted);
        KEEL_CHECK(text >= 4.5);
        KEEL_CHECK(muted >= 3.0);
        // No two systems make the same choices of parts.
        std::uint64_t h = 1469598103934665603ull;
        for (const ThemeKey part : {look::part::kKnobCap, look::part::kKnobIndicator, look::part::kKnobScale, look::part::kSliderTrack,
                                    look::part::kSliderThumb, look::part::kToggleShape, look::part::kButtonShape,
                                    look::part::kPanelSurface, look::part::kPanelEdge, look::part::kMeterStyle}) {
            h = (h ^ t.nameKey(part)) * 1099511628211ull;
        }
        KEEL_CHECK(std::find(choices.begin(), choices.end(), h) == choices.end());
        choices.push_back(h);
    }
}

KEEL_TEST(ui_label_tracks_capitalises_and_glows_by_its_role) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    Theme t = Theme::defaultDark();
    ThemeFont base = t.font(theme::kFontLabel);
    base.sizePx = 20.0f;
    t.setFont(theme::kFontLabel, base);
    ThemeFont tracked = base;
    tracked.tracking = 0.1f;
    t.setFont("font.tracked", tracked);
    ThemeFont capitals = base;
    capitals.upper = true;
    t.setFont("font.capitals", capitals);
    ThemeFont glowing = base;
    glowing.glow = 3.0f;
    t.setFont("font.glowing", glowing);
    rig.scene.setTheme(t);
    Label& plain = rig.scene.root().emplace<Label>("AVIV", theme::kFontLabel);
    Label& wide = rig.scene.root().emplace<Label>("AVIV", themeKey("font.tracked"));
    Label& lower = rig.scene.root().emplace<Label>("aviv", themeKey("font.capitals"));
    Label& glow = rig.scene.root().emplace<Label>("AVIV", themeKey("font.glowing"));
    place(plain, {10.0f, 10.0f, 200.0f, 30.0f});
    place(wide, {10.0f, 50.0f, 200.0f, 30.0f});
    place(lower, {10.0f, 90.0f, 200.0f, 30.0f});
    place(glow, {10.0f, 130.0f, 200.0f, 30.0f});
    rig.scene.layoutIfNeeded();
    // Three gaps between four letters, a tenth of 20 px each; none after the last.
    KEEL_CHECK_NEAR(wide.textWidth() - plain.textWidth(), 6.0f, 0.01f);
    // Set in capitals, and shaped as capitals: kerned as AVIV is.
    KEEL_CHECK_NEAR(lower.textWidth(), plain.textWidth(), 1e-3f);
    DisplayList list;
    static_cast<void>(rig.scene.paint(list));
    std::size_t glows = 0;
    for (const Command& c : list.commands()) {
        glows += c.kind == CommandKind::PushLayer && list.layers()[c.geometry].effect.kind == LayerEffectKind::Glow ? 1 : 0;
    }
    KEEL_CHECK_EQ(glows, std::size_t{1});
    KEEL_CHECK_EQ(glow.inkOutset(), 10.0f); // three sigma and a pixel: its bloom is repainted with it
    KEEL_CHECK_EQ(plain.inkOutset(), 0.0f);
}

KEEL_TEST(ui_theme_json_carries_looks_and_typography) {
    Theme t = Theme::defaultDark();
    KEEL_REQUIRE(t.mergeJson(R"({"names": {"look.all": "keel.parametric", "look.knob.cap": "machined"},
                                 "fonts": {"title": {"size": 18, "tracking": 0.12, "case": "upper", "glow": 3}}})")
                     .ok());
    KEEL_CHECK(t.nameKey(look::kAll) == themeKey(look::kParametric));
    KEEL_CHECK(t.name(look::part::kKnobCap) == "machined");
    const ThemeFont& title = t.font(theme::kFontTitle);
    KEEL_CHECK_NEAR(title.tracking, 0.12f, 1e-6f);
    KEEL_CHECK(title.upper);
    KEEL_CHECK_EQ(title.glow, 3.0f);
    // A name that is not text, or a case nobody has, is refused and changes nothing.
    const std::size_t size = t.size();
    const std::uint64_t generation = t.generation();
    KEEL_CHECK(!t.mergeJson(R"({"names": {"look.all": 7}})").ok());
    KEEL_CHECK(!t.mergeJson(R"({"fonts": {"title": {"case": "sideways"}}})").ok());
    // A valid name beside a bad token is refused with it: a file is taken whole or not at all.
    KEEL_CHECK(!t.mergeJson(R"({"names": {"look.knob.cap": "flat"}, "colors": {"surface": "not a colour"}})").ok());
    KEEL_CHECK(t.name(look::part::kKnobCap) == "machined");
    KEEL_CHECK_EQ(t.size(), size);
    KEEL_CHECK_EQ(t.generation(), generation);
    // An empty name removes its token.
    KEEL_REQUIRE(t.mergeJson(R"({"names": {"look.knob.cap": ""}})").ok());
    KEEL_CHECK(t.name(look::part::kKnobCap).empty());
    KEEL_CHECK_EQ(t.size(), size - 1);
}

KEEL_TEST(ui_looks_record_a_lit_editor_without_allocating) {
    // Neon lights everything - glowing arcs, segments, a glowing title - and a steady-state frame
    // still records without a single allocation: the looks use the widgets' own scratch.
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    rig.scene.setSize({520.0f, 360.0f});
    rig.scene.setTheme(visual::systemTheme(visual::System::Neon));
    Panel& panel = rig.scene.root().emplace<Panel>();
    place(panel, {10.0f, 10.0f, 500.0f, 340.0f});
    Label& title = panel.emplace<Label>("Neon", theme::kFontTitle);
    place(title, {16.0f, 10.0f, 200.0f, 30.0f});
    for (int i = 0; i < 3; ++i) {
        Knob& k = panel.emplace<Knob>("K");
        k.setValue(0.3f * static_cast<float>(i + 1));
        place(k, {16.0f + 100.0f * static_cast<float>(i), 50.0f, 90.0f, 110.0f});
    }
    Slider& s = panel.emplace<Slider>();
    s.setValue(0.5f);
    place(s, {16.0f, 180.0f, 300.0f, 24.0f});
    Toggle& t = panel.emplace<Toggle>("On", true);
    place(t, {16.0f, 220.0f, 100.0f, 28.0f});
    Button& b = panel.emplace<Button>("Go");
    place(b, {140.0f, 220.0f, 90.0f, 30.0f});
    Meter& m = panel.emplace<Meter>(2, false);
    const std::array<float, 2> peaks{0.6f, 0.8f};
    m.setLevels(peaks);
    m.setAnimating(false);
    place(m, {16.0f, 270.0f, 300.0f, 16.0f});
    DisplayList list;
    static_cast<void>(rig.scene.paint(list));
    rig.scene.root().requestPaint();
    static_cast<void>(rig.scene.paint(list));
    rig.scene.root().requestPaint();
    const std::uint64_t before = base::guard::allocationCount();
    static_cast<void>(rig.scene.paint(list));
    KEEL_CHECK_EQ(base::guard::allocationCount() - before, std::uint64_t{0});
    KEEL_CHECK(countOf(list, CommandKind::FillSoftStroke) > 10);
}
