#include <keel/state/json_codec.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/core/visual_design.hpp>

#include <limits>
using namespace keel;
using namespace keel::ui;
namespace v = keel::ui::visual;

KEEL_TEST(ui_visual_recipes_roundtrip_and_compose_independent_layers) {
    for (int i = 0; i < 8; ++i) {
        auto d = v::recipe(static_cast<v::StylePreset>(i));
        KEEL_REQUIRE(v::validate(d).ok());
        const auto json = v::toJson(d);
        auto loaded = v::fromJson(json);
        KEEL_REQUIRE(loaded.ok());
        KEEL_CHECK_EQ(v::toJson(loaded.value()), json);
        const Theme before = v::compose(d);
        d.palette = v::palette(v::PalettePreset::Paper);
        const Theme after = v::compose(d);
        KEEL_CHECK_EQ(before.metric(v::token::material), after.metric(v::token::material));
        KEEL_CHECK_EQ(before.metric(v::token::dial), after.metric(v::token::dial));
        KEEL_CHECK(after.color(theme::kColorSurface) == d.palette[v::Ink::Panel]);
    }
}
KEEL_TEST(ui_visual_rejects_invalid_values_and_unknown_versions) {
    auto d = v::recipe(v::StylePreset::Neon);
    const auto saved = v::toJson(d);
    d.style.lighting.glowRadius = std::numeric_limits<float>::infinity();
    KEEL_CHECK_FALSE(v::validate(d).ok());
    KEEL_CHECK(v::toJson(d).empty());
    auto t = state::json::decode(saved);
    KEEL_REQUIRE(t.ok());
    t.value().set("version", 2);
    KEEL_CHECK_FALSE(v::fromJson(state::json::encode(t.value(), false)).ok());
    t.value().set("version", 1);
    t.value().child("style").set("material", 999);
    KEEL_CHECK_FALSE(v::fromJson(state::json::encode(t.value(), false)).ok());
    t.value().child("style").set("material", 2);
    t.value().child("style").set("glowRadius", -1);
    KEEL_CHECK_FALSE(v::fromJson(state::json::encode(t.value(), false)).ok());
    KEEL_CHECK_FALSE(v::fromJson("{}").ok());
    KEEL_CHECK_FALSE(v::fromJson(std::string(65537, ' ')).ok());
    // Failure cannot mutate an existing design: loading returns a distinct candidate.
    KEEL_CHECK_EQ(v::toJson(v::fromJson(saved).value()), saved);
}
KEEL_TEST(ui_visual_generator_is_reproducible_and_nominal_ink_is_readable) {
    KEEL_CHECK_NEAR(v::contrast(Color::black(), Color::white()), 21.0, 1e-12);
    for (std::uint32_t i = 0; i < 128; ++i) {
        const auto a = v::generate(i), b = v::generate(i);
        KEEL_REQUIRE(v::validate(a).ok());
        KEEL_CHECK_EQ(v::toJson(a), v::toJson(b));
        const auto contrast = v::assess(a.palette);
        KEEL_CHECK(contrast.text >= 4.5);
        KEEL_CHECK(contrast.muted >= 4.5);
        KEEL_CHECK(contrast.focus >= 3);
    }
}
namespace {
struct Observer : Element {
    int changes = 0;
    void onThemeChanged() override { ++changes; }
};
} // namespace
KEEL_TEST(ui_visual_scopes_own_their_theme_and_nearest_scope_wins) {
    Scene scene;
    auto& parent = scene.root().emplace<Observer>();
    auto& child = parent.emplace<Observer>();
    auto& sibling = scene.root().emplace<Observer>();
    Theme local = Theme::defaultLight();
    const auto light = local.color(theme::kColorSurface);
    parent.setThemeOverride(local);
    local.setColor(theme::kColorSurface, Color::hexRgb(0xff0000));
    KEEL_CHECK(child.theme().color(theme::kColorSurface) == light);
    KEEL_CHECK(sibling.theme().color(theme::kColorSurface) != light);
    KEEL_CHECK(child.changes > 0);
    child.setThemeOverride(Theme::defaultDark());
    scene.setTheme(Theme::defaultLight());
    KEEL_CHECK(child.theme().color(theme::kColorSurface) != light);
    child.clearThemeOverride();
    KEEL_CHECK(child.theme().color(theme::kColorSurface) == light);
    parent.clearThemeOverride();
    scene.setTheme(Theme::defaultDark());
    KEEL_CHECK(child.theme().color(theme::kColorSurface) == scene.theme().color(theme::kColorSurface));
    auto detached = parent.remove(child);
    sibling.add(std::move(detached));
    KEEL_CHECK(child.theme().color(theme::kColorSurface) == sibling.theme().color(theme::kColorSurface));
}
KEEL_TEST(ui_visual_registered_font_role_resolves_and_unknown_family_falls_back) {
    base::NonRealtime nrt;
    auto fonts = text::FontLibrary::create(nrt);
    KEEL_REQUIRE(fonts.ok());
    auto a = fonts.value()->defaultFont();
    auto b = fonts.value()->load(text::defaultFontData());
    KEEL_REQUIRE(a.ok());
    KEEL_REQUIRE(b.ok());
    Scene scene(fonts.value().get());
    ThemeFont role{13, 400, "numbers"};
    scene.setFontFamily("numbers", b.value());
    KEEL_CHECK_EQ(scene.resolveFont(role).font, b.value());
    role.family = "unknown";
    KEEL_CHECK_EQ(scene.resolveFont(role).font, a.value());
    scene.setFonts(nullptr);
    KEEL_CHECK_EQ(scene.resolveFont(role).font, text::kNoFont);
}
