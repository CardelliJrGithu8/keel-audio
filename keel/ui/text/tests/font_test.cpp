// The font library on the embedded Inter face: metrics, glyph lookup, rasterisation with weights
// and subpixel offsets, shaping with kerning, and line layout into a GlyphRun.

#include <keel/testing/test.hpp>
#include <keel/ui/text/font.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>

using namespace keel;
using namespace keel::ui;
using namespace keel::ui::text;

namespace {

struct Rig {
    base::NonRealtime nrt;
    std::unique_ptr<FontLibrary> library;
    FontId inter = kNoFont;

    Rig() {
        auto created = FontLibrary::create(nrt);
        if (created.ok()) {
            library = std::move(created.value());
            auto font = library->defaultFont();
            if (font.ok()) {
                inter = font.value();
            }
        }
    }
};

double inkSum(const GlyphBitmap& b) { return std::accumulate(b.coverage.begin(), b.coverage.end(), 0.0); }

} // namespace

KEEL_TEST(text_default_font_loads_with_metrics) {
    Rig rig;
    KEEL_REQUIRE(rig.library != nullptr);
    KEEL_REQUIRE(rig.inter != kNoFont);
    KEEL_CHECK(std::string_view(rig.library->familyName(rig.inter)).find("Inter") != std::string_view::npos);
    KEEL_CHECK(rig.library->hasWeightAxis(rig.inter));
    KEEL_CHECK(rig.library->glyphIndex(rig.inter, 'A') != 0);
    KEEL_CHECK(rig.library->glyphIndex(rig.inter, 0x1F600) == 0); // no emoji in Inter
    const FontMetrics m = rig.library->metrics({rig.inter, 16.0f, 400.0f});
    KEEL_CHECK(m.ascent > 13.0f && m.ascent < 17.0f);
    KEEL_CHECK(m.descent > 2.5f && m.descent < 5.0f);
    KEEL_CHECK(m.capHeight > 10.0f && m.capHeight < 13.0f);
    KEEL_CHECK(m.xHeight > 7.5f && m.xHeight < 10.0f);
    KEEL_CHECK(m.lineHeight() >= m.ascent + m.descent);
    // Garbage is rejected, as is an unknown id.
    const std::byte junk[16] = {};
    KEEL_CHECK(!rig.library->load(junk).ok());
    KEEL_CHECK(rig.library->glyphIndex(99, 'A') == 0);
    KEEL_CHECK(std::string_view(rig.library->familyName(99)).empty());
    // A second load of the same bytes is a separate face.
    auto again = rig.library->load(defaultFontData());
    KEEL_REQUIRE(again.ok());
    KEEL_CHECK(again.value() != rig.inter);
}

KEEL_TEST(text_rasterizes_glyphs_with_weight_and_subpixel) {
    Rig rig;
    KEEL_REQUIRE(rig.inter != kNoFont);
    GlyphRasterizer& r = rig.library->rasterizer();
    const std::uint32_t a = rig.library->glyphIndex(rig.inter, 'A');
    GlyphBitmap regular;
    KEEL_REQUIRE(r.rasterize({rig.inter, a, 16.0f, 400.0f, 0}, regular));
    KEEL_CHECK(regular.bounds.width >= 8 && regular.bounds.width <= 14);
    KEEL_CHECK(regular.bounds.height >= 11 && regular.bounds.height <= 13);
    KEEL_CHECK(regular.bounds.y <= -11); // ink above the baseline
    KEEL_CHECK(regular.bounds.y + regular.bounds.height <= 1);
    KEEL_CHECK(regular.advance > 8.0f && regular.advance < 13.0f);
    KEEL_CHECK_EQ(regular.coverage.size(), static_cast<std::size_t>(regular.bounds.width) * static_cast<std::size_t>(regular.bounds.height));
    KEEL_CHECK_EQ(static_cast<int>(*std::max_element(regular.coverage.begin(), regular.coverage.end())), 255);

    GlyphBitmap bold;
    KEEL_REQUIRE(r.rasterize({rig.inter, a, 16.0f, 700.0f, 0}, bold));
    KEEL_CHECK(inkSum(bold) > inkSum(regular) * 1.15); // heavier

    GlyphBitmap shifted;
    KEEL_REQUIRE(r.rasterize({rig.inter, a, 16.0f, 400.0f, 2}, shifted));
    // Half a pixel to the right: about the same ink, spread differently.
    KEEL_CHECK(std::abs(inkSum(shifted) - inkSum(regular)) < inkSum(regular) * 0.05);
    KEEL_CHECK(shifted.coverage != regular.coverage || shifted.bounds != regular.bounds);

    GlyphBitmap space;
    KEEL_CHECK(!r.rasterize({rig.inter, rig.library->glyphIndex(rig.inter, ' '), 16.0f, 400.0f, 0}, space));
    KEEL_CHECK(space.coverage.empty());
    KEEL_CHECK(space.advance > 2.0f);
    KEEL_CHECK(!r.rasterize({rig.inter, a, 0.0f, 400.0f, 0}, space));
    KEEL_CHECK(!r.rasterize({99, a, 16.0f, 400.0f, 0}, space));

    // Unhinted output differs from light hinting but keeps the same advance.
    rig.library->setHinting(Hinting::None);
    GlyphBitmap unhinted;
    KEEL_REQUIRE(r.rasterize({rig.inter, a, 16.0f, 400.0f, 0}, unhinted));
    KEEL_CHECK_NEAR(unhinted.advance, regular.advance, 1e-3f);
    KEEL_CHECK(std::abs(static_cast<int>(unhinted.bounds.height) - static_cast<int>(regular.bounds.height)) <= 1);
}

KEEL_TEST(text_shapes_with_kerning_and_weights) {
    Rig rig;
    KEEL_REQUIRE(rig.inter != kNoFont);
    TextShaper& s = rig.library->shaper();
    std::vector<ShapedGlyph> glyphs;
    float advance = 0.0f;
    KEEL_REQUIRE(s.shape({rig.inter, 16.0f, 400.0f}, "Hello", glyphs, advance).ok());
    KEEL_REQUIRE_EQ(glyphs.size(), std::size_t{5});
    for (std::size_t i = 0; i < glyphs.size(); ++i) {
        KEEL_CHECK(glyphs[i].glyph != 0);
        KEEL_CHECK(glyphs[i].advance > 0.0f);
        KEEL_CHECK_EQ(glyphs[i].cluster, static_cast<std::uint32_t>(i));
        if (i > 0) {
            KEEL_CHECK(glyphs[i].x > glyphs[i - 1].x);
        }
    }
    KEEL_CHECK_NEAR(advance, glyphs.back().x + glyphs.back().advance, 1e-3f);
    KEEL_CHECK_EQ(glyphs[2].glyph, glyphs[3].glyph); // the two l's

    // Kerning: "AV" is tighter than the sum of the two advances.
    const auto width = [&](const char* text, float weight) {
        std::vector<ShapedGlyph> g;
        float a = 0.0f;
        KEEL_CHECK(s.shape({rig.inter, 16.0f, weight}, text, g, a).ok());
        return a;
    };
    KEEL_CHECK(width("AV", 400.0f) < width("A", 400.0f) + width("V", 400.0f) - 0.2f);
    KEEL_CHECK(width("Hello", 700.0f) > width("Hello", 400.0f));
    KEEL_CHECK_NEAR(width("", 400.0f), 0.0f, 1e-6f);
    std::vector<ShapedGlyph> none;
    KEEL_CHECK(!s.shape({99, 16.0f, 400.0f}, "x", none, advance).ok());
    // Unknown characters shape to the .notdef glyph rather than vanishing.
    std::vector<ShapedGlyph> notdef;
    KEEL_REQUIRE(s.shape({rig.inter, 16.0f, 400.0f}, "\xF0\x9F\x98\x80", notdef, advance).ok());
    KEEL_REQUIRE_EQ(notdef.size(), std::size_t{1});
    KEEL_CHECK_EQ(notdef[0].glyph, 0u);
}

KEEL_TEST(text_layout_line_builds_a_run) {
    Rig rig;
    KEEL_REQUIRE(rig.inter != kNoFont);
    GlyphRun run;
    const float advance = layoutLine(*rig.library, {rig.inter, 14.0f, 500.0f}, "Keel", {10.0f, 30.0f}, run);
    KEEL_CHECK(advance > 20.0f && advance < 40.0f);
    KEEL_REQUIRE_EQ(run.glyphs.size(), std::size_t{4});
    KEEL_CHECK_NEAR(run.glyphs[0].position.x, 10.0f, 1e-4f);
    KEEL_CHECK_NEAR(run.glyphs[0].position.y, 30.0f, 1e-4f);
    KEEL_CHECK(run.glyphs[3].position.x > run.glyphs[0].position.x);
    KEEL_CHECK_EQ(run.font, rig.inter);
    KEEL_CHECK_NEAR(run.sizePx, 14.0f, 1e-6f);
    KEEL_CHECK(run.bounds.contains(Point{15.0f, 25.0f}));
    KEEL_CHECK(run.bounds.y < 30.0f - 12.0f);
    KEEL_CHECK(run.bounds.bottom() > 30.0f + 2.0f);
    KEEL_CHECK(run.bounds.right() > 10.0f + advance);
    // Re-laying out reuses the run.
    const float again = layoutLine(*rig.library, {rig.inter, 14.0f, 500.0f}, "K", {0.0f, 0.0f}, run);
    KEEL_CHECK(again < advance);
    KEEL_CHECK_EQ(run.glyphs.size(), std::size_t{1});
}
