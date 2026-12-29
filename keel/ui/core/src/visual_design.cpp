#include <keel/ui/core/visual_design.hpp>

#include <algorithm>
#include <cmath>

namespace keel::ui::visual {
namespace {
constexpr std::array<std::string_view, kInkCount> kNames{
    "background", "panel",      "raised",   "text",     "muted",     "accent",  "secondary", "tertiary",
    "border",     "track",      "focus",    "warning",  "error",     "success", "selection", "disabled",
    "modulation", "automation", "meterLow", "meterMid", "meterHigh", "shadow",  "highlight"};
constexpr std::array<ThemeKey, kInkCount> kKeys{theme::kColorBackground,
                                                theme::kColorSurface,
                                                theme::kColorSurfaceRaised,
                                                theme::kColorText,
                                                theme::kColorTextMuted,
                                                theme::kColorAccent,
                                                token::secondary,
                                                token::tertiary,
                                                theme::kColorBorder,
                                                theme::kColorTrack,
                                                theme::kColorFocus,
                                                token::warning,
                                                token::error,
                                                token::success,
                                                theme::kColorSelection,
                                                token::disabled,
                                                token::modulation,
                                                token::automation,
                                                theme::kColorMeterLow,
                                                token::meterMid,
                                                theme::kColorMeterHigh,
                                                theme::kColorShadow,
                                                theme::kColorSpecular};
constexpr std::array<std::string_view, 8> kPalettes{"Dark", "Studio", "Electric Violet", "Phosphor",
                                                    "Ice",  "Cream",  "Paper",           "Spectral"};
constexpr std::array<std::string_view, 8> kStyles{"Classic Dark",     "Bright Studio", "Neon",
                                                  "Glow in the Dark", "Glass",         "Retro Laboratory",
                                                  "Art Brut",         "Orbital"};
bool between(float v, float a, float b) noexcept {
    return std::isfinite(v) && v >= a && v <= b;
}
} // namespace
std::string_view name(Ink r) noexcept {
    const auto i = static_cast<std::size_t>(r);
    return i < kNames.size() ? kNames[i] : "";
}
std::string_view name(PalettePreset p) noexcept {
    const auto i = static_cast<std::size_t>(p);
    return i < kPalettes.size() ? kPalettes[i] : "";
}
std::string_view name(StylePreset p) noexcept {
    const auto i = static_cast<std::size_t>(p);
    return i < kStyles.size() ? kStyles[i] : "";
}
Palette palette(PalettePreset preset) {
    const Theme dark = Theme::defaultDark();
    Palette p;
    for (std::size_t i = 0; i < kKeys.size(); ++i)
        p.inks[i] = dark.color(kKeys[i], Color::hexRgb(0x61cccb));
    p[Ink::MeterMid] = p[Ink::MeterHigh];
    p[Ink::Disabled] = p[Ink::Muted];
    p[Ink::Warning] = Color::hexRgb(0xffb348);
    p[Ink::Error] = dark.color(theme::kColorMeterPeak);
    p[Ink::Success] = Color::hexRgb(0x35b86a);
    // Compact palette data only: no component painting or layout in a palette.
    constexpr std::uint32_t rows[8][9] = {
        {0x1b1e24, 0x23272f, 0x2c313a, 0xe6e8eb, 0x9aa3ad, 0xf59e0b, 0x61cccb, 0xcba6f7, 0x3a4049},
        {0xf0f3f9, 0xffffff, 0xe5eaf4, 0x162348, 0x53617c, 0x2949cf, 0xc23864, 0x147867, 0x8491ab},
        {0x100d23, 0x18112f, 0x261c46, 0xf6eefe, 0xbab0cf, 0xed67fa, 0x58efff, 0xb7f874, 0x74548e},
        {0x101917, 0x14231e, 0x1b3127, 0xecffd9, 0xb1c9a8, 0xc6ff70, 0x72eac6, 0xffb15f, 0x59745b},
        {0x102a3f, 0x1d4059, 0x305a72, 0xf4fbff, 0xbfdae9, 0x8fe5ff, 0xc8a1ff, 0xffc586, 0x7094a8},
        {0xdad4bf, 0xf4eedc, 0xe4dbc2, 0x272f29, 0x5f6354, 0x9b351d, 0x246778, 0x7e5019, 0x817f6b},
        {0xe4dfce, 0xfff9e5, 0xf0e6cf, 0x1f242d, 0x635849, 0xb62936, 0x1e5981, 0x65519a, 0x333333},
        {0x121b34, 0x1c2748, 0x30345a, 0xf7edf7, 0xc1b7d5, 0xff94b3, 0x7ce6d0, 0xcebdff, 0x6b719a}};
    auto n = static_cast<std::size_t>(preset);
    if (n >= 8)
        n = 0;
    constexpr Ink roles[]{Ink::Background, Ink::Panel,     Ink::Raised,   Ink::Text,  Ink::Muted,
                          Ink::Accent,     Ink::Secondary, Ink::Tertiary, Ink::Border};
    for (std::size_t i = 0; i < 9; ++i)
        p[roles[i]] = Color::hexRgb(rows[n][i]);
    if (n != 0) {
        p[Ink::Track] = Color::lerp(p[Ink::Background], p[Ink::Text], 0.12f);
        p[Ink::Focus] = p[Ink::Accent];
        p[Ink::Selection] = p[Ink::Accent].withAlpha(0.25f);
        p[Ink::Disabled] = p[Ink::Muted];
        p[Ink::Modulation] = p[Ink::Secondary];
        p[Ink::Automation] = p[Ink::Tertiary];
        p[Ink::MeterLow] = p[Ink::Secondary];
        p[Ink::MeterMid] = p[Ink::Accent];
        p[Ink::MeterHigh] = p[Ink::Tertiary];
    }
    return p;
}
Style style(StylePreset preset) {
    Style s;
    switch (preset) {
    case StylePreset::Classic:
        s.surface.material = Material::Classic;
        break;
    case StylePreset::Studio:
        s.geometry.radius = 14;
        s.geometry.dial = Dial::Ring;
        s.geometry.dialStroke = 5;
        break;
    case StylePreset::Neon:
        s.surface.material = Material::Emission;
        s.geometry.dial = Dial::Ring;
        s.lighting.glow = 0.75f;
        s.lighting.glowRadius = 10;
        s.surface.motif = Motif::Grid;
        s.surface.texture = 0.25f;
        s.geometry.radius = 8;
        break;
    case StylePreset::Phosphor:
        s.surface.material = Material::Emission;
        s.geometry.dial = Dial::Disc;
        s.lighting.glow = 0.5f;
        s.surface.motif = Motif::Grain;
        s.surface.texture = 0.4f;
        s.geometry.border = 1.5f;
        s.typography.value.family = "numeric";
        break;
    case StylePreset::Glass:
        s.surface.material = Material::Glass;
        s.surface.opacity = 0.78f;
        s.surface.depth = 0.7f;
        s.lighting.highlight = 0.75f;
        s.geometry.radius = 20;
        s.lighting.glow = 0.2f;
        break;
    case StylePreset::Laboratory:
        s.surface.material = Material::Metal;
        s.geometry.radius = 2;
        s.surface.motif = Motif::Hatch;
        s.surface.texture = 0.14f;
        s.surface.depth = 0.55f;
        s.typography.value.family = "numeric";
        s.geometry.dial = Dial::Polygon;
        break;
    case StylePreset::ArtBrut:
        s.surface.material = Material::Ink;
        s.geometry.dial = Dial::Sketch;
        s.geometry.radius = 1;
        s.geometry.border = 2;
        s.geometry.dialStroke = 4;
        s.surface.motif = Motif::Grain;
        s.surface.texture = 0.65f;
        s.typography.title.sizePx = 21;
        break;
    case StylePreset::Orbital:
        s.surface.material = Material::Glass;
        s.geometry.dial = Dial::Polygon;
        s.surface.motif = Motif::Orbits;
        s.surface.texture = 0.6f;
        s.geometry.radius = 28;
        s.lighting.glow = 0.35f;
        s.lighting.highlight = 0.7f;
        s.surface.opacity = 0.85f;
        break;
    default:
        break;
    }
    return s;
}
Design recipe(StylePreset p) {
    return {palette(static_cast<PalettePreset>(p)), style(p)};
}

double contrast(Color fg, Color bg) noexcept {
    fg = Color::lerp(bg, fg, fg.a);
    const auto luminance = [](Color c) {
        const auto linear = [](double v) {
            return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * linear(c.r) + 0.7152 * linear(c.g) + 0.0722 * linear(c.b);
    };
    const double a = luminance(fg), b = luminance(bg);
    return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}
ContrastReport assess(const Palette& p) noexcept {
    return {std::min(contrast(p[Ink::Text], p[Ink::Panel]), contrast(p[Ink::Text], p[Ink::Raised])),
            std::min(contrast(p[Ink::Muted], p[Ink::Panel]), contrast(p[Ink::Muted], p[Ink::Raised])),
            std::min(contrast(p[Ink::Focus], p[Ink::Panel]), contrast(p[Ink::Focus], p[Ink::Background]))};
}
Design generate(std::uint32_t seed) {
    const auto next = [&seed]() {
        seed = seed * 1664525u + 1013904223u;
        return seed;
    };
    Design d{palette(static_cast<PalettePreset>((next() >> 16) % 8)),
             style(static_cast<StylePreset>(1 + (next() >> 16) % 7))};
    d.style.geometry.radius = static_cast<float>(next() % 7) * 4.0f;
    const auto correct = [&](Ink role, double minimum) {
        const auto score = [&](Color c) {
            return std::min({contrast(c, d.palette[Ink::Panel]), contrast(c, d.palette[Ink::Raised]),
                             contrast(c, d.palette[Ink::Background])});
        };
        if (score(d.palette[role]) < minimum)
            d.palette[role] = score(Color::white()) > score(Color::black()) ? Color::white() : Color::black();
    };
    correct(Ink::Text, 4.5);
    correct(Ink::Muted, 4.5);
    correct(Ink::Focus, 3.0);
    return d;
}
base::Status validate(const Design& d) noexcept {
    const auto bad = [] {
        return base::baseError(base::BaseError::InvalidArgument, "visual design value is out of range");
    };
    for (Color c : d.palette.inks)
        if (!between(c.r, 0, 1) || !between(c.g, 0, 1) || !between(c.b, 0, 1) || !between(c.a, 0, 1))
            return bad();
    const auto& g = d.style.geometry;
    const auto& l = d.style.lighting;
    const auto& s = d.style.surface;
    if (s.material > Material::Ink || g.dial > Dial::Sketch || s.motif > Motif::Scanlines ||
        !between(g.radius, 0, 40) || !between(g.border, 0, 4) || !between(g.spacing, 0, 40) ||
        !between(g.padding, 0, 40) || !between(g.dialStroke, 1, 8) || !between(l.glow, 0, 1) ||
        !between(l.glowRadius, 0, 20) || !between(l.shadow, 0, 1) || !between(l.highlight, 0, 1) ||
        !between(s.texture, 0, 1) || !between(s.opacity, 0.2f, 1) || !between(s.depth, 0, 1) ||
        !between(d.style.motion.toggleSeconds, 0, 0.5f))
        return bad();
    for (const ThemeFont* f :
         {&d.style.typography.label, &d.style.typography.value, &d.style.typography.title})
        if (!between(f->sizePx, 8, 48) || !between(f->weight, 100, 900) || f->family.size() > 128)
            return bad();
    return {};
}
Theme compose(const Design& d) {
    Theme t = Theme::defaultDark();
    if (!validate(d).ok())
        return t;
    for (std::size_t i = 0; i < kKeys.size(); ++i)
        t.setColor(kKeys[i], d.palette.inks[i]);
    t.setColor(theme::kColorMeterPeak, d.palette[Ink::Error]);
    const auto& s = d.style;
    t.setMetric(token::enabled, s.surface.material == Material::Classic ? 0.0f : 1.0f);
    t.setMetric(token::material, static_cast<float>(s.surface.material));
    t.setMetric(token::dial, static_cast<float>(s.geometry.dial));
    t.setMetric(token::motif, static_cast<float>(s.surface.motif));
    t.setMetric(token::texture, s.surface.texture);
    t.setMetric(token::opacity, s.surface.opacity);
    t.setMetric(token::glow, s.lighting.glow);
    t.setMetric(token::glowRadius, s.lighting.glowRadius);
    t.setMetric(token::shadow, s.lighting.shadow);
    t.setMetric(token::highlight, s.lighting.highlight);
    t.setMetric(token::padding, s.geometry.padding);
    t.setMetric(token::dialStroke, s.geometry.dialStroke);
    t.setMetric(token::toggleSeconds, s.motion.toggleSeconds);
    t.setMetric(token::reducedMotion, s.motion.reduced ? 1.0f : 0.0f);
    t.setMetric(theme::kMetricRadius, s.geometry.radius);
    t.setMetric(theme::kMetricBorder, s.geometry.border);
    t.setMetric(theme::kMetricSpacing, s.geometry.spacing);
    t.setMetric(theme::kMetricDepth, s.surface.depth);
    if (s.surface.material != Material::Classic) {
        t.setFont(theme::kFontLabel, s.typography.label);
        t.setFont(theme::kFontValue, s.typography.value);
        t.setFont(theme::kFontTitle, s.typography.title);
        ThemeFont small = s.typography.label;
        small.sizePx = std::max(9.0f, small.sizePx - 2);
        t.setFont(theme::kFontSmall, small);
    }
    return t;
}
} // namespace keel::ui::visual
