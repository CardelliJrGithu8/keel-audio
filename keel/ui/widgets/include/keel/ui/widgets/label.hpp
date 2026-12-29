#pragma once

#include <keel/ui/core/element.hpp>
#include <keel/ui/text/font.hpp>

#include <string>
#include <string_view>
#include <vector>

// Single-line text (docs/UI_DESIGN.md §11). The font is a theme role, the colour a theme
// token; the glyph run is shaped once per text, font, size or theme change and drawn from the
// cache afterwards. Threads: Control (UI thread).

namespace keel::ui {

enum class TextAlign : std::uint8_t { Start, Center, End };

class Label : public Element {
public:
    explicit Label(std::string text = {}, ThemeKey font = theme::kFontLabel, ThemeKey color = theme::kColorText);

    void setText(std::string_view text);
    [[nodiscard]] const std::string& text() const noexcept { return text_; }
    void setFont(ThemeKey role);
    void setColor(ThemeKey token);
    /// The theme token the text is drawn in.
    [[nodiscard]] ThemeKey colorToken() const noexcept { return colorToken_; }
    /// The text's line box in local coordinates, placed as paint() places it: its advance across,
    /// its ascent and descent down, aligned within the content box and centred in its height.
    [[nodiscard]] Rect textBounds();
    void setAlign(TextAlign align);
    [[nodiscard]] TextAlign align() const noexcept { return align_; }
    /// Width of the shaped text in device-independent pixels (0 until a font library exists).
    [[nodiscard]] float textWidth();
    [[nodiscard]] float lineHeight();

    Size measure(const BoxConstraints& constraints) override;
    void paint(Painter& painter) override;
    void onThemeChanged() override;
    void onAttached() override;
    void describe(SemanticNode& node) const override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "Label"; }

protected:
    /// The font specification resolved from the theme role and the scene's default face.
    [[nodiscard]] text::FontSpec fontSpec() const;
    void invalidateShape() noexcept { shaped_ = false; }
    void ensureShaped();

private:
    std::string text_;
    ThemeKey fontRole_;
    ThemeKey colorToken_;
    TextAlign align_ = TextAlign::Start;
    GlyphRun run_;
    std::vector<text::ShapedGlyph> shapeScratch_;
    std::string caseScratch_; ///< the text in capitals, when the role asks for them
    float advance_ = 0.0f;
    float glow_ = 0.0f;       ///< the role's glow, resolved with the shape
    text::FontMetrics metrics_;
    bool shaped_ = false;
};

} // namespace keel::ui
