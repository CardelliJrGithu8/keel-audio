// Costs of the text stack: shaping a label, rasterising a glyph, laying out a line
// (docs/UI_DESIGN.md §8).

#include <keel/bench/bench.hpp>
#include <keel/ui/text/font.hpp>

#include <memory>
#include <vector>

using namespace keel;
using namespace keel::ui;
using namespace keel::ui::text;

namespace {

struct Fonts {
    base::NonRealtime nrt;
    std::unique_ptr<FontLibrary> library;
    FontId inter = kNoFont;

    Fonts() {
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

} // namespace

KEEL_BENCH(ui_text_shape_label_36_chars) {
    Fonts fonts;
    if (fonts.inter == kNoFont) {
        return;
    }
    std::vector<ShapedGlyph> glyphs;
    glyphs.reserve(64);
    float advance = 0.0f;
    const FontSpec spec{fonts.inter, 13.0f, 400.0f};
    state.setItems(36);
    state.measure([&]() noexcept {
        glyphs.clear();
        static_cast<void>(fonts.library->shaper().shape(spec, "Oversample 4x Cutoff 12.5 kHz Drive", glyphs, advance));
        bench::doNotOptimize(advance);
    });
}

KEEL_BENCH(ui_text_rasterize_glyph_13px) {
    Fonts fonts;
    if (fonts.inter == kNoFont) {
        return;
    }
    GlyphBitmap bitmap;
    GlyphKey key;
    key.font = fonts.inter;
    key.glyph = fonts.library->glyphIndex(fonts.inter, 'g');
    key.sizePx = 13.0f;
    key.weight = 400.0f;
    state.measure([&]() noexcept {
        static_cast<void>(fonts.library->rasterizer().rasterize(key, bitmap));
        bench::doNotOptimize(bitmap.coverage.data());
    });
}

KEEL_BENCH(ui_text_layout_line_36_chars) {
    Fonts fonts;
    if (fonts.inter == kNoFont) {
        return;
    }
    GlyphRun run;
    run.glyphs.reserve(64);
    const FontSpec spec{fonts.inter, 13.0f, 400.0f};
    state.setItems(36);
    state.measure([&]() noexcept {
        const float advance = layoutLine(*fonts.library, spec, "Oversample 4x Cutoff 12.5 kHz Drive", {0.0f, 0.0f}, run);
        bench::doNotOptimize(advance);
    });
}
