// Theme tokens: defaults, lookups, JSON merging with validation, generations.

#include <keel/testing/test.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/core/theme.hpp>

using namespace keel;
using namespace keel::ui;

KEEL_TEST(ui_theme_defaults_and_lookups) {
    const Theme dark = Theme::defaultDark();
    KEEL_CHECK(dark.has(theme::kColorSurface));
    KEEL_CHECK(dark.has(theme::kMetricRadius));
    KEEL_CHECK(dark.has(theme::kFontLabel));
    KEEL_CHECK(!dark.has(themeKey("color.nonexistent")));
    KEEL_CHECK(dark.color(theme::kColorText) == Color::hexRgb(0xe6e8eb));
    KEEL_CHECK(dark.color(themeKey("color.nonexistent"), Color::black()) == Color::black());
    KEEL_CHECK_NEAR(dark.metric(theme::kMetricRadius), 6.0f, 1e-6f);
    KEEL_CHECK_NEAR(dark.metric(themeKey("metric.nonexistent"), 42.0f), 42.0f, 1e-6f);
    KEEL_CHECK_NEAR(dark.font(theme::kFontTitle).weight, 600.0f, 1e-6f);
    KEEL_CHECK_NEAR(dark.font(themeKey("font.nonexistent")).sizePx, 13.0f, 1e-6f); // the fallback font
    const Theme light = Theme::defaultLight();
    KEEL_CHECK(light.color(theme::kColorText) != dark.color(theme::kColorText));
    KEEL_CHECK(light.generation() != dark.generation());
    KEEL_CHECK(themeKey("color.surface") == theme::kColorSurface);
    KEEL_CHECK(themeKey("a") != themeKey("b"));
}

KEEL_TEST(ui_theme_merges_json_and_rejects_bad_files) {
    Theme t = Theme::defaultDark();
    const std::uint64_t before = t.generation();
    const char* json = R"({
        "colors": {"surface": "#112233", "custom": "#ff000080"},
        "metrics": {"radius": 9, "spacing": 10.5},
        "fonts": {"label": {"size": 14}, "hero": {"size": 28, "weight": 700, "family": "Custom Sans"}},
        "ignored": {"x": 1}
    })";
    KEEL_REQUIRE(t.mergeJson(json).ok());
    KEEL_CHECK(t.generation() > before);
    KEEL_CHECK(t.color(theme::kColorSurface) == Color::hex(0x112233ffu));
    KEEL_CHECK(t.color(themeKey("color.custom")) == Color::hex(0xff000080u));
    KEEL_CHECK_NEAR(t.metric(theme::kMetricRadius), 9.0f, 1e-6f);
    KEEL_CHECK_NEAR(t.metric(theme::kMetricSpacing), 10.5f, 1e-6f);
    KEEL_CHECK_NEAR(t.font(theme::kFontLabel).sizePx, 14.0f, 1e-6f);
    KEEL_CHECK_NEAR(t.font(theme::kFontLabel).weight, 400.0f, 1e-6f); // untouched field kept
    KEEL_CHECK_NEAR(t.font(themeKey("font.hero")).weight, 700.0f, 1e-6f);
    KEEL_CHECK(t.font(themeKey("font.hero")).family == "Custom Sans");
    KEEL_CHECK(t.color(theme::kColorText) == Color::hexRgb(0xe6e8eb)); // untouched token kept

    // A malformed token leaves the theme untouched; so does malformed JSON.
    const std::uint64_t generation = t.generation();
    KEEL_CHECK(!t.mergeJson(R"({"colors": {"surface": "red"}})").ok());
    KEEL_CHECK(!t.mergeJson(R"({"metrics": {"radius": "big"}})").ok());
    KEEL_CHECK(!t.mergeJson(R"({"fonts": {"label": 12}})").ok());
    KEEL_CHECK(!t.mergeJson("{not json").ok());
    KEEL_CHECK_EQ(t.generation(), generation);
    KEEL_CHECK(t.color(theme::kColorSurface) == Color::hex(0x112233ffu));
}

KEEL_TEST(ui_theme_applies_to_scene) {
    class Themed final : public Element {
    public:
        void onThemeChanged() override { ++changes; }
        int changes = 0;
    };
    Scene scene;
    scene.setSize({50.0f, 50.0f});
    Themed& e = scene.root().emplace<Themed>();
    Themed& nested = e.emplace<Themed>();
    KEEL_CHECK(e.theme().color(theme::kColorText) == Color::hexRgb(0xe6e8eb));
    scene.setTheme(Theme::defaultLight());
    KEEL_CHECK_EQ(e.changes, 1);
    KEEL_CHECK_EQ(nested.changes, 1);
    KEEL_CHECK(e.theme().color(theme::kColorText) == Color::hexRgb(0x111827));
    KEEL_CHECK(scene.needsPaint());
    // A detached element falls back to the default theme.
    Themed orphan;
    KEEL_CHECK(orphan.theme().has(theme::kColorSurface));
}

KEEL_TEST(ui_theme_fills_in_what_it_lacks_from_another) {
    // How a visual system takes on a product's own tokens (docs/VISUAL_SYSTEM.md §16): every kind
    // of token it lacks is added, and nothing it holds is touched.
    Theme system;
    system.setColor(theme::kColorAccent, Color::hexRgb(0x2bd2ff));
    system.setMetric(theme::kMetricRadius, 20.0f);
    system.setName("look.all", "keel.parametric");
    Theme product = Theme::defaultDark();
    product.setColor(theme::kColorAccent, Color::hexRgb(0xff9f1c));
    product.setColor("color.product.tint", Color::hexRgb(0x12ab34));
    product.setMetric("metric.product.width", 7.0f);
    ThemeFont display; // set field by field: clang-cl asks every field of a designated initializer
    display.sizePx = 30.0f;
    display.weight = 700.0f;
    product.setFont("font.product.display", display);
    product.setName("look.knob", "product.knob");
    const std::uint64_t before = system.generation();
    system.fillFrom(product);
    KEEL_CHECK(system.generation() != before);
    KEEL_CHECK(system.color(theme::kColorAccent) == Color::hexRgb(0x2bd2ff)); // the system's own stays
    KEEL_CHECK_EQ(system.metric(theme::kMetricRadius), 20.0f);
    KEEL_CHECK(system.name(themeKey("look.all")) == "keel.parametric");
    KEEL_CHECK(system.color(themeKey("color.product.tint")) == Color::hexRgb(0x12ab34));
    KEEL_CHECK_EQ(system.metric(themeKey("metric.product.width")), 7.0f);
    KEEL_CHECK_EQ(system.font(themeKey("font.product.display")).sizePx, 30.0f);
    KEEL_CHECK(system.name(themeKey("look.knob")) == "product.knob");
    KEEL_CHECK(system.nameKey(themeKey("look.knob")) == themeKey("product.knob"));
    KEEL_CHECK(system.color(theme::kColorText) == product.color(theme::kColorText)); // Keel's tokens it lacked
    // Exactly the union: every key of the product's, and "look.all", the one of its own the product lacks.
    KEEL_REQUIRE(product.has(theme::kMetricRadius));
    KEEL_CHECK_EQ(system.size(), product.size() + 1);
    // Filled again, nothing is missing, so nothing changes.
    const std::uint64_t filled = system.generation();
    system.fillFrom(product);
    KEEL_CHECK_EQ(system.generation(), filled);

    // Filled through a filter, only what it carries: here one colour of the product's.
    Theme picky;
    picky.setColor(theme::kColorAccent, Color::hexRgb(0x2bd2ff));
    const std::uint64_t empty = picky.generation();
    picky.fillFrom(product, [](ThemeKey key) noexcept { return key == themeKey("color.product.tint"); });
    KEEL_CHECK(picky.generation() != empty);
    KEEL_CHECK_EQ(picky.size(), std::size_t{2});
    KEEL_CHECK(picky.color(themeKey("color.product.tint")) == Color::hexRgb(0x12ab34));
    KEEL_CHECK(!picky.has(theme::kColorText));
    KEEL_CHECK(!picky.has(themeKey("look.knob")));
    KEEL_CHECK(picky.color(theme::kColorAccent) == Color::hexRgb(0x2bd2ff));
    // A filter that carries nothing changes nothing; a null one carries everything.
    const std::uint64_t carried = picky.generation();
    picky.fillFrom(product, [](ThemeKey) noexcept { return false; });
    KEEL_CHECK_EQ(picky.generation(), carried);
    picky.fillFrom(product, nullptr);
    KEEL_CHECK_EQ(picky.size(), product.size()); // both keys it held are the product's too
}
