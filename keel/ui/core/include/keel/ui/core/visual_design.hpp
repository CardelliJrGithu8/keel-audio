#pragma once
#include <keel/ui/core/theme.hpp>

#include <array>
#include <string>
#include <string_view>

namespace keel::ui::visual {

/// Semantic ink roles. Values and names are stable in design JSON version 1.
enum class Ink : std::uint8_t {
    Background,
    Panel,
    Raised,
    Text,
    Muted,
    Accent,
    Secondary,
    Tertiary,
    Border,
    Track,
    Focus,
    Warning,
    Error,
    Success,
    Selection,
    Disabled,
    Modulation,
    Automation,
    MeterLow,
    MeterMid,
    MeterHigh,
    Shadow,
    Highlight,
    Count
};
constexpr std::size_t kInkCount = static_cast<std::size_t>(Ink::Count);
struct Palette {
    std::array<Color, kInkCount> inks{};
    Color& operator[](Ink role) noexcept { return inks[static_cast<std::size_t>(role)]; }
    const Color& operator[](Ink role) const noexcept { return inks[static_cast<std::size_t>(role)]; }
};
enum class Material : std::uint8_t { Classic, Matte, Emission, Glass, Metal, Ink };
enum class Dial : std::uint8_t { Disc, Ring, Polygon, Sketch };
enum class Motif : std::uint8_t { None, Grid, Grain, Hatch, Orbits, Scanlines };
enum class PalettePreset : std::uint8_t {
    Dark,
    Studio,
    Violet,
    Phosphor,
    Ice,
    Cream,
    Paper,
    Spectral,
    Count
};
enum class StylePreset : std::uint8_t {
    Classic,
    Studio,
    Neon,
    Phosphor,
    Glass,
    Laboratory,
    ArtBrut,
    Orbital,
    Count
};

struct Geometry {
    float radius = 6.0f;
    float border = 1.0f;
    float spacing = 8.0f;
    float padding = 12.0f;
    float dialStroke = 3.0f;
    Dial dial = Dial::Disc;
};
struct Lighting {
    float glow = 0.0f;
    float glowRadius = 8.0f;
    float shadow = 0.2f;
    float highlight = 0.3f;
};
struct Surface {
    Material material = Material::Matte;
    Motif motif = Motif::None;
    float texture = 0.0f;
    float opacity = 1.0f;
    float depth = 0.0f;
};
struct Typography {
    ThemeFont label{13.0f, 400.0f, {}};
    ThemeFont value{12.0f, 500.0f, {}};
    ThemeFont title{17.0f, 600.0f, {}};
};
struct Motion {
    float toggleSeconds = 0.12f;
    bool reduced = false;
};
struct Style {
    Geometry geometry;
    Lighting lighting;
    Surface surface;
    Typography typography;
    Motion motion;
};
/// UI-thread value. Build/parse/compose off the audio thread. No borrowed resources.
struct Design {
    Palette palette;
    Style style;
};

namespace token {
constexpr ThemeKey enabled = themeKey("metric.visual.enabled");
constexpr ThemeKey material = themeKey("metric.visual.material");
constexpr ThemeKey dial = themeKey("metric.visual.dial");
constexpr ThemeKey motif = themeKey("metric.visual.motif");
constexpr ThemeKey texture = themeKey("metric.visual.texture");
constexpr ThemeKey opacity = themeKey("metric.visual.opacity");
constexpr ThemeKey glow = themeKey("metric.visual.glow");
constexpr ThemeKey glowRadius = themeKey("metric.visual.glowRadius");
constexpr ThemeKey shadow = themeKey("metric.visual.shadow");
constexpr ThemeKey highlight = themeKey("metric.visual.highlight");
constexpr ThemeKey padding = themeKey("metric.visual.padding");
constexpr ThemeKey dialStroke = themeKey("metric.visual.dialStroke");
constexpr ThemeKey toggleSeconds = themeKey("metric.visual.toggleSeconds");
constexpr ThemeKey reducedMotion = themeKey("metric.visual.reducedMotion");
constexpr ThemeKey secondary = themeKey("color.accentSecondary");
constexpr ThemeKey tertiary = themeKey("color.accentTertiary");
constexpr ThemeKey disabled = themeKey("color.textDisabled");
constexpr ThemeKey modulation = themeKey("color.modulation");
constexpr ThemeKey automation = themeKey("color.automation");
constexpr ThemeKey warning = themeKey("color.warning");
constexpr ThemeKey error = themeKey("color.error");
constexpr ThemeKey success = themeKey("color.success");
constexpr ThemeKey meterMid = themeKey("color.meterMid");
} // namespace token

[[nodiscard]] std::string_view name(Ink role) noexcept;
[[nodiscard]] std::string_view name(PalettePreset preset) noexcept;
[[nodiscard]] std::string_view name(StylePreset preset) noexcept;
[[nodiscard]] Palette palette(PalettePreset preset);
[[nodiscard]] Style style(StylePreset preset);
[[nodiscard]] Design recipe(StylePreset preset);
/// Deterministic combinations; adjusts text/focus accents for contrast against opaque base colors.
/// This is a palette check, not certification of arbitrary layered artwork.
[[nodiscard]] Design generate(std::uint32_t seed);
[[nodiscard]] base::Status validate(const Design& design) noexcept;
/// Invalid caller-supplied values return the unchanged default-dark theme. Use validate for errors.
[[nodiscard]] Theme compose(const Design& design);
[[nodiscard]] double contrast(Color foreground, Color background) noexcept;
/// Assesses nominal opaque surfaces; actual rendered effects need pixel checks too.
struct ContrastReport {
    double text = 0;
    double muted = 0;
    double focus = 0;
};
[[nodiscard]] ContrastReport assess(const Palette& palette) noexcept;
/// Original, versioned recipe format; no font files or executable painting callbacks are serialized.
[[nodiscard]] std::string toJson(const Design& design);
[[nodiscard]] base::Result<Design> fromJson(std::string_view json);

} // namespace keel::ui::visual
