#pragma once

// How a visual system is written (docs/VISUAL_SYSTEM.md §7): nine palette anchors for
// visual::compose, then the parametric look's parts, metrics and inks on top. Shared by the
// eighteen systems and the generator. Private to the widgets module.

#include <keel/ui/core/visual_design.hpp>
#include <keel/ui/widgets/looks.hpp>

#include <string_view>
#include <utility>

namespace keel::ui::visual::build {

inline Color hex(std::uint32_t rgb, float alpha = 1.0f) { return Color::hexRgb(rgb, alpha); }

/// The nine colours a palette is anchored on; the rest derive from them as the design layer's palettes do.
struct Anchors {
    Color background, panel, raised, text, muted, accent, secondary, tertiary, border;
};

inline Palette paletteOf(const Anchors& a) {
    Palette p = palette(PalettePreset::Dark);
    p[Ink::Background] = a.background;
    p[Ink::Panel] = a.panel;
    p[Ink::Raised] = a.raised;
    p[Ink::Text] = a.text;
    p[Ink::Muted] = a.muted;
    p[Ink::Accent] = a.accent;
    p[Ink::Secondary] = a.secondary;
    p[Ink::Tertiary] = a.tertiary;
    p[Ink::Border] = a.border;
    p[Ink::Track] = Color::lerp(a.background.withAlpha(1.0f), a.text.withAlpha(1.0f), 0.14f);
    p[Ink::Focus] = a.accent.withAlpha(1.0f);
    p[Ink::Selection] = a.accent.withAlpha(0.28f);
    p[Ink::Disabled] = a.muted;
    p[Ink::Modulation] = a.secondary;
    p[Ink::Automation] = a.tertiary;
    p[Ink::MeterLow] = a.secondary.withAlpha(1.0f);
    p[Ink::MeterMid] = a.accent.withAlpha(1.0f);
    p[Ink::MeterHigh] = a.tertiary.withAlpha(1.0f);
    return p;
}

inline ThemeFont font(float size, float weight, float tracking = 0.0f, bool upper = false, float glow = 0.0f) {
    ThemeFont f;
    f.sizePx = size;
    f.weight = weight;
    f.tracking = tracking;
    f.upper = upper;
    f.glow = glow;
    return f;
}

/// A system under construction: the visual design, then the look on top.
struct Builder {
    Design design;
    Theme theme;

    Builder(const Anchors& anchors, float radius, float border, ThemeFont title, ThemeFont label, ThemeFont value) {
        design.palette = paletteOf(anchors);
        design.style.surface.material = Material::Matte; // not Classic: the typography applies
        design.style.geometry.radius = radius;
        design.style.geometry.border = border;
        design.style.typography.title = std::move(title);
        design.style.typography.label = std::move(label);
        design.style.typography.value = std::move(value);
        theme = compose(design);
        theme.setName(look::kAll, look::kParametric);
    }
    Builder& part(ThemeKey token, std::string_view choice) {
        theme.setName(token, choice);
        return *this;
    }
    Builder& metric(ThemeKey token, float value) {
        theme.setMetric(token, value);
        return *this;
    }
    Builder& ink(ThemeKey token, Color value) {
        theme.setColor(token, value);
        return *this;
    }
};

} // namespace keel::ui::visual::build
