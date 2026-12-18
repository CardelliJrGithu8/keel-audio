#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/ui/paint/display_list.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

// Fonts, glyph rasterisation and shaping behind Keel interfaces (docs/adr/0011, docs/UI_DESIGN.md
// §8). The first implementation is FreeType and HarfBuzz; a platform text stack could replace
// the whole FontLibrary later. Threads: Control (UI thread); a library and everything it hands
// out belong to one thread.

namespace keel::ui::text {

using FontId = std::uint32_t;
constexpr FontId kNoFont = 0;

/// Metrics of a face at a pixel size, positive values, y down: the baseline sits `ascent` below
/// a line's top and `descent` above its bottom.
struct FontMetrics {
    float ascent = 0.0f;
    float descent = 0.0f;
    float lineGap = 0.0f;
    float capHeight = 0.0f;
    float xHeight = 0.0f;
    [[nodiscard]] float lineHeight() const noexcept { return ascent + descent + lineGap; }
};

/// What text is laid out and rasterised with: a face, a pixel size and a weight (the 'wght'
/// variation axis when the face has one; ignored otherwise).
struct FontSpec {
    FontId font = kNoFont;
    float sizePx = 14.0f;
    float weight = 400.0f;

    friend constexpr bool operator==(const FontSpec&, const FontSpec&) noexcept = default;
};

enum class Hinting : std::uint8_t {
    None,  ///< outlines as designed; subpixel positioning does the rest
    Light, ///< vertical snapping only (FreeType's light auto-hinter): crisper stems, same advances
};

/// One glyph to rasterise: the face, glyph index, size, weight and the quarter-pixel horizontal
/// offset (0..3) it is rendered at.
struct GlyphKey {
    FontId font = kNoFont;
    std::uint32_t glyph = 0;
    float sizePx = 0.0f;
    float weight = 400.0f;
    std::uint8_t subpixel = 0;

    friend constexpr bool operator==(const GlyphKey&, const GlyphKey&) noexcept = default;
};

/// 8-bit coverage of one glyph. `bounds` is relative to the glyph origin on the baseline, y down
/// (a capital letter has a negative `bounds.y`).
struct GlyphBitmap {
    IntRect bounds;
    std::vector<std::uint8_t> coverage; ///< bounds.width x bounds.height
    float advance = 0.0f;               ///< horizontal advance in pixels (unhinted)

    void clear() noexcept {
        bounds = {};
        coverage.clear();
        advance = 0.0f;
    }
};

class GlyphRasterizer {
public:
    virtual ~GlyphRasterizer() = default;
    /// Renders `key` into `out`; returns false (with `out` cleared) when the glyph has no ink or
    /// the key is invalid. Empty glyphs (spaces) still report their advance.
    [[nodiscard]] virtual bool rasterize(const GlyphKey& key, GlyphBitmap& out) = 0;
};

/// A glyph placed by the shaper, relative to the run origin on the baseline.
struct ShapedGlyph {
    std::uint32_t glyph = 0;
    float x = 0.0f;
    float y = 0.0f;
    float advance = 0.0f;
    std::uint32_t cluster = 0; ///< byte offset of the source character in the UTF-8 text
};

class TextShaper {
public:
    virtual ~TextShaper() = default;
    /// Shapes one run of text in one font (script and direction detected from the text).
    /// `advance` receives the run's total advance. Appends to `out`.
    [[nodiscard]] virtual base::Status shape(const FontSpec& spec, std::string_view utf8, std::vector<ShapedGlyph>& out,
                                             float& advance) = 0;
};

class FontLibrary {
public:
    [[nodiscard]] static base::Result<std::unique_ptr<FontLibrary>> create(const base::NonRealtime& nrt);
    virtual ~FontLibrary() = default;

    /// Loads a TrueType or OpenType face (static or variable) from `data`, which is copied.
    [[nodiscard]] virtual base::Result<FontId> load(std::span<const std::byte> data, std::uint32_t faceIndex = 0) = 0;
    [[nodiscard]] virtual base::Result<FontId> loadFile(const base::NonRealtime& nrt, const char* path,
                                                        std::uint32_t faceIndex = 0) = 0;
    /// The framework's default face (Inter, variable weight), loaded on first use.
    [[nodiscard]] virtual base::Result<FontId> defaultFont() = 0;

    [[nodiscard]] virtual const char* familyName(FontId font) const noexcept = 0;
    [[nodiscard]] virtual bool hasWeightAxis(FontId font) const noexcept = 0;
    [[nodiscard]] virtual FontMetrics metrics(const FontSpec& spec) const = 0;
    [[nodiscard]] virtual std::uint32_t glyphIndex(FontId font, std::uint32_t codepoint) const = 0;

    virtual void setHinting(Hinting hinting) noexcept = 0;
    [[nodiscard]] virtual Hinting hinting() const noexcept = 0;

    [[nodiscard]] virtual GlyphRasterizer& rasterizer() noexcept = 0;
    [[nodiscard]] virtual TextShaper& shaper() noexcept = 0;
};

/// Shapes `utf8` with `spec` and writes a GlyphRun whose glyph origins start at `origin` (the
/// baseline's left end). Returns the run's advance; `run` is reset first. `scratch` keeps the
/// shaper's output between calls so that repeated layouts allocate nothing.
float layoutLine(FontLibrary& library, const FontSpec& spec, std::string_view utf8, Point origin, GlyphRun& run,
                 std::vector<ShapedGlyph>& scratch);
float layoutLine(FontLibrary& library, const FontSpec& spec, std::string_view utf8, Point origin, GlyphRun& run);

/// The bytes of the embedded default face (Inter, SIL OFL 1.1).
[[nodiscard]] std::span<const std::byte> defaultFontData() noexcept;

} // namespace keel::ui::text
