// Looks as core holds them (docs/VISUAL_SYSTEM.md §5, §10):
// - the table of Keel's own looks, which core reaches without knowing the widgets module;
// - the order a theme's names resolve in;
// - the tooltip, which the scene draws itself and hands to the look its theme names, repainting as
//   far as that look reaches.

#include <keel/base/rt_guard.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/core/look.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/text/font.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>

using namespace keel;
using namespace keel::ui;

namespace {

class Host final : public SceneHost {
public:
    void requestFrame() override {}
    void cursorChanged(Cursor) override {}
};

/// A look for one part that fills as far as it says it reaches, and records what it was handed.
class Recorder final : public Look {
public:
    Recorder(LookPart part, float reach) : part_(part), reach_(reach) {}
    [[nodiscard]] bool paints(LookPart part) const noexcept override { return part == part_; }
    void paint(Painter& painter, LookPart, const Rect& box, const LookState& state, const Theme&, LookScratch&) const override {
        ++calls;
        lastBox = box;
        lastSeed = state.seed;
        painter.fillRect(box.outset(reach_, reach_), Color::white());
    }
    [[nodiscard]] float reach(LookPart, const Rect&, const Theme&) const noexcept override { return reach_; }

    mutable int calls = 0;
    mutable Rect lastBox;
    mutable std::uint32_t lastSeed = 0;

private:
    LookPart part_;
    float reach_;
};

/// Something with a tooltip to rest the pointer on.
class Spot final : public Element {};

PointerEvent moveTo(float x, float y) {
    PointerEvent e;
    e.kind = PointerKind::Move;
    e.scenePosition = {x, y};
    return e;
}

/// The index of the first command of `kind` in `list`, or the list's size when there is none.
std::size_t firstOf(const DisplayList& list, CommandKind kind) {
    const auto& commands = list.commands();
    return static_cast<std::size_t>(std::find_if(commands.begin(), commands.end(), [kind](const Command& c) { return c.kind == kind; }) -
                                    commands.begin());
}

/// The index of the rectangle fill covering exactly `r`, or the list's size when there is none.
std::size_t fillOf(const DisplayList& list, const Rect& r) {
    const auto& commands = list.commands();
    return static_cast<std::size_t>(std::find_if(commands.begin(), commands.end(),
                                                 [&](const Command& c) { return c.kind == CommandKind::FillRect && list.rects()[c.geometry] == r; }) -
                                    commands.begin());
}

} // namespace

KEEL_TEST(ui_look_builtins_come_after_the_scene_s_own_and_a_part_s_name_before_all) {
    static const Recorder first(LookPart::Tooltip, 0.0f);
    static const Recorder second(LookPart::Tooltip, 0.0f);
    const ThemeKey name = themeKey("test.builtin");
    // A name nobody registered answers nothing; registered, it answers; registered again, the newer.
    KEEL_CHECK(look::builtin(name) == nullptr);
    KEEL_CHECK(look::builtin(0) == nullptr);
    look::registerBuiltin(name, &first);
    KEEL_CHECK(look::builtin(name) == &first);
    look::registerBuiltin(name, &second);
    KEEL_CHECK(look::builtin(name) == &second);

    LookLibrary library;
    Theme theme = Theme::defaultDark();
    KEEL_CHECK(look::resolve(theme, library, LookPart::Tooltip) == nullptr); // a theme that names none
    theme.setName(look::kAll, "test.builtin");
    KEEL_CHECK(look::resolve(theme, library, LookPart::Tooltip) == &second);
    KEEL_CHECK(look::resolve(theme, library, LookPart::Knob) == nullptr); // it paints tooltips alone
    // The scene's own look of the same name comes before the built-in.
    auto own = std::make_shared<Recorder>(LookPart::Tooltip, 0.0f);
    library.add("test.builtin", own);
    KEEL_CHECK(look::resolve(theme, library, LookPart::Tooltip) == own.get());
    // The part's own name comes before "look.all"...
    auto specific = std::make_shared<Recorder>(LookPart::Tooltip, 0.0f);
    library.add("test.tooltip", specific);
    theme.setName(look::kTooltip, "test.tooltip");
    KEEL_CHECK(look::resolve(theme, library, LookPart::Tooltip) == specific.get());
    // ...unless what it names does not paint the part, or nothing answers to it: then "look.all".
    auto knobs = std::make_shared<Recorder>(LookPart::Knob, 0.0f);
    library.add("test.knobs", knobs);
    theme.setName(look::kTooltip, "test.knobs");
    KEEL_CHECK(look::resolve(theme, library, LookPart::Tooltip) == own.get());
    theme.setName(look::kTooltip, "no.such.look");
    KEEL_CHECK(look::resolve(theme, library, LookPart::Tooltip) == own.get());
    // Taking the scene's own away leaves the built-in.
    library.add("test.builtin", nullptr);
    KEEL_CHECK(look::resolve(theme, library, LookPart::Tooltip) == &second);

    // An editor's ground is painted only by the look named for grounds (docs/VISUAL_SYSTEM.md §16):
    // a look on "look.all" that answers for grounds too is not asked, since one may predate them.
    auto grounds = std::make_shared<Recorder>(LookPart::Ground, 0.0f);
    library.add("test.grounds", grounds);
    theme.setName(look::kAll, "test.grounds");
    KEEL_CHECK(look::resolve(theme, library, LookPart::Ground) == nullptr);
    theme.setName(look::kGround, "test.grounds");
    KEEL_CHECK(look::resolve(theme, library, LookPart::Ground) == grounds.get());
    KEEL_CHECK(look::tokenFor(LookPart::Ground) == look::kGround);
}

KEEL_TEST(ui_look_draws_the_scene_s_tooltip_under_its_text_and_is_repainted_as_far_as_it_reaches) {
    base::NonRealtime nrt;
    auto created = text::FontLibrary::create(nrt);
    KEEL_REQUIRE(created.ok());
    const std::unique_ptr<text::FontLibrary> fonts = std::move(created.value());
    Host host;
    Scene scene(fonts.get(), &host);
    scene.setSize({400.0f, 240.0f});
    constexpr float kReach = 9.0f;
    auto tip = std::make_shared<Recorder>(LookPart::Tooltip, kReach);
    scene.addLook("test.tip", tip);
    Theme theme = Theme::defaultDark();
    theme.setName(look::kTooltip, "test.tip");
    scene.setTheme(theme);
    Spot& spot = scene.root().emplace<Spot>();
    LayoutStyle& l = spot.layoutStyle();
    l.position = Positioning::Absolute;
    l.offset = {40.0f, 40.0f};
    l.width = 100.0f;
    l.height = 40.0f;
    spot.setTooltip("Plays the loop");
    scene.layoutIfNeeded();
    static_cast<void>(scene.frame(0.0));
    DisplayList list;
    static_cast<void>(scene.paint(list));
    KEEL_CHECK(!scene.needsPaint());

    // Rested on past the delay: shown, and damaged out to the slack and the look's reach.
    scene.pointer(moveTo(90.0f, 60.0f));
    static_cast<void>(scene.frame(1.0));
    KEEL_REQUIRE(scene.tooltipVisible());
    const Rect box = scene.tooltipRect();
    const float out = scene.damageSlack() + kReach;
    KEEL_CHECK(scene.damage().contains(box.outset(out, out)));
    static_cast<void>(scene.paint(list));
    KEEL_CHECK_EQ(tip->calls, 1);
    KEEL_CHECK(tip->lastBox == box); // in the scene's coordinates
    // Under its text: the look's fill, out to its reach, first; the glyphs after it.
    const std::size_t fill = fillOf(list, box.outset(kReach, kReach));
    KEEL_CHECK(fill < list.commands().size());
    KEEL_CHECK(fill < firstOf(list, CommandKind::DrawGlyphs));
    KEEL_CHECK(firstOf(list, CommandKind::DrawGlyphs) < list.commands().size());
    // The same text, the same seed, every frame: a box drawn by hand holds still.
    const std::uint32_t seed = tip->lastSeed;
    static_cast<void>(scene.paint(list));
    KEEL_CHECK_EQ(tip->calls, 2);
    KEEL_CHECK_EQ(tip->lastSeed, seed);

    // Moving off hides it, damaging as far as the look reached.
    scene.pointer(moveTo(300.0f, 200.0f));
    KEEL_CHECK(!scene.tooltipVisible());
    KEEL_CHECK(scene.damage().contains(box.outset(out, out)));

    // A theme that names no tooltip look: the scene's own plain box.
    theme.setName(look::kTooltip, {});
    scene.setTheme(theme);
    static_cast<void>(scene.paint(list));
    scene.pointer(moveTo(90.0f, 60.0f));
    static_cast<void>(scene.frame(3.0));
    KEEL_REQUIRE(scene.tooltipVisible());
    static_cast<void>(scene.paint(list));
    KEEL_CHECK_EQ(tip->calls, 2);
    KEEL_CHECK(firstOf(list, CommandKind::FillRoundedRect) < firstOf(list, CommandKind::DrawGlyphs));
    KEEL_CHECK(firstOf(list, CommandKind::StrokeRoundedRect) < list.commands().size());
}
