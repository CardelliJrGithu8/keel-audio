#pragma once

#include <keel/base/result.hpp>
#include <keel/ui/paint/color.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Theme tokens (docs/UI_DESIGN.md §9): colours, metrics and font roles looked up by hashed keys,
// so widgets never hard-code appearance and a theme file can restyle them (hot reload rebuilds the
// tokens and repaints). Threads: Control (UI thread); a Theme is a value.

namespace keel::ui {

using ThemeKey = std::uint64_t;

/// FNV-1a of the token name, usable at compile time: `constexpr ThemeKey kSurface = themeKey("color.surface")`.
[[nodiscard]] constexpr ThemeKey themeKey(std::string_view name) noexcept {
    ThemeKey h = 0xcbf29ce484222325ull;
    for (const char c : name) {
        h ^= static_cast<unsigned char>(c);
        h *= 0x100000001b3ull;
    }
    return h;
}

/// A font role: Scene resolves family through its registry, falling back to its default face.
struct ThemeFont {
    float sizePx = 13.0f;
    float weight = 400.0f;
    std::string family; ///< empty: the default face
    /// Extra space after each letter, in ems: 0.08 opens a title as engraved lettering does, a
    /// negative value tightens display type (docs/VISUAL_SYSTEM.md §6).
    float tracking = 0.0f;
    /// Set in capitals (the ASCII letters; other text is left as written).
    bool upper = false;
    /// A glow around the letters in their own colour, its sigma in dips; 0 for none. Drawn as a
    /// layer effect, so meant for titles and readouts rather than every label.
    float glow = 0.0f;

    friend bool operator==(const ThemeFont&, const ThemeFont&) noexcept = default;
};

namespace theme {
// Token names used by the framework's own widgets. Products add their own.
constexpr ThemeKey kColorBackground = themeKey("color.background");
constexpr ThemeKey kColorSurface = themeKey("color.surface");
constexpr ThemeKey kColorSurfaceRaised = themeKey("color.surfaceRaised");
constexpr ThemeKey kColorBorder = themeKey("color.border");
constexpr ThemeKey kColorText = themeKey("color.text");
constexpr ThemeKey kColorTextMuted = themeKey("color.textMuted");
constexpr ThemeKey kColorAccent = themeKey("color.accent");
constexpr ThemeKey kColorAccentText = themeKey("color.accentText");
constexpr ThemeKey kColorHover = themeKey("color.hover");
constexpr ThemeKey kColorPressed = themeKey("color.pressed");
constexpr ThemeKey kColorFocus = themeKey("color.focus");
constexpr ThemeKey kColorTrack = themeKey("color.track");
constexpr ThemeKey kColorMeterLow = themeKey("color.meterLow");
constexpr ThemeKey kColorMeterHigh = themeKey("color.meterHigh");
constexpr ThemeKey kColorMeterPeak = themeKey("color.meterPeak");
constexpr ThemeKey kColorSelection = themeKey("color.selection"); ///< selected text and list rows
constexpr ThemeKey kColorScrim = themeKey("color.scrim");         ///< dims what lies under a popup
// Depth (metric.depth above zero): the light comes from the top left, so a raised control is lit
// there, shaded opposite, and casts below. Alpha carries the strength; the metric scales it.
constexpr ThemeKey kColorShadow = themeKey("color.shadow");           ///< what a raised control casts
constexpr ThemeKey kColorBevelLight = themeKey("color.bevelLight");   ///< an edge facing the light
constexpr ThemeKey kColorBevelDark = themeKey("color.bevelDark");     ///< an edge facing away from it
constexpr ThemeKey kColorSpecular = themeKey("color.specular");       ///< the bloom on a lit face
constexpr ThemeKey kMetricRadius = themeKey("metric.radius");
constexpr ThemeKey kMetricBorder = themeKey("metric.border");
constexpr ThemeKey kMetricSpacing = themeKey("metric.spacing");
constexpr ThemeKey kMetricControlHeight = themeKey("metric.controlHeight");
constexpr ThemeKey kMetricFocusRing = themeKey("metric.focusRing");
/// How much depth the controls that know how draw: 0 flat, which is the default and what every
/// editor looked like before this existed, to 1 fully dimensional. Values between scale the shadow,
/// the bevel and the bloom together, so a theme file dials the look rather than only switching it
/// (docs/UI_DESIGN.md §11). Read by `Knob`, `Toggle` and `Meter`.
constexpr ThemeKey kMetricDepth = themeKey("metric.depth");
/// The widest line of text a tooltip wraps at, in device-independent pixels; the box adds its
/// padding around that, and a scene too narrow for the metric wraps at what it can hold instead.
/// Two sentences of help is an ordinary tooltip, so a long one becomes several lines rather than
/// one line running off the window (docs/UI_DESIGN.md §9). Bad Memory asked for the wrapping and
/// suggested the metric (2026-09-20).
constexpr ThemeKey kMetricTooltipWidth = themeKey("metric.tooltipWidth");
/// The width of a line drawn in the border colour around the track of a knob's arc and a slider,
/// in device-independent pixels; 0, the default, draws none. For a theme whose tracks cannot stand
/// apart from their panel: a high-contrast one holds both deep, under words (docs/VISUAL_SYSTEM.md
/// §11). Read by `Knob` and `Slider` when no look draws them.
constexpr ThemeKey kMetricTrackOutline = themeKey("metric.trackOutline");
constexpr ThemeKey kFontLabel = themeKey("font.label");
constexpr ThemeKey kFontValue = themeKey("font.value");
constexpr ThemeKey kFontTitle = themeKey("font.title");
constexpr ThemeKey kFontSmall = themeKey("font.small");
} // namespace theme

class Theme {
public:
    Theme() = default;
    /// The framework's dark theme with every token the built-in widgets use.
    [[nodiscard]] static Theme defaultDark();
    [[nodiscard]] static Theme defaultLight();

    [[nodiscard]] Color color(ThemeKey key, Color fallback = Color(1.0f, 0.0f, 1.0f)) const noexcept;
    [[nodiscard]] float metric(ThemeKey key, float fallback = 0.0f) const noexcept;
    [[nodiscard]] const ThemeFont& font(ThemeKey key) const noexcept;
    /// A name token: which look draws a family of controls, and the named parts of a look
    /// (docs/VISUAL_SYSTEM.md §5). Empty when unset.
    [[nodiscard]] std::string_view name(ThemeKey key) const noexcept;
    /// themeKey() of a name token's value, 0 when unset: what a look compares its choices against.
    [[nodiscard]] ThemeKey nameKey(ThemeKey key) const noexcept;
    [[nodiscard]] bool has(ThemeKey key) const noexcept;

    void setColor(ThemeKey key, Color value);
    void setMetric(ThemeKey key, float value);
    void setFont(ThemeKey key, const ThemeFont& value);
    /// An empty value removes the token.
    void setName(ThemeKey key, std::string_view value);
    void setColor(std::string_view name, Color value) { setColor(themeKey(name), value); }
    void setMetric(std::string_view name, float value) { setMetric(themeKey(name), value); }
    void setFont(std::string_view name, const ThemeFont& value) { setFont(themeKey(name), value); }
    void setName(std::string_view key, std::string_view value) { setName(themeKey(key), value); }
    /// Adds every token `other` holds that this theme does not; what this theme holds stays as it is.
    /// How a whole theme made elsewhere - a visual system - takes on the tokens a product paints its
    /// own parts with (docs/VISUAL_SYSTEM.md §16).
    void fillFrom(const Theme& other);
    /// The same, adding only the tokens `carry` accepts; a null `carry` accepts every one.
    void fillFrom(const Theme& other, bool (*carry)(ThemeKey key) noexcept);

    /// Merges tokens from a JSON document of the form
    /// `{"colors": {"surface": "#1e2229"}, "metrics": {"radius": 6}, "fonts": {"label": {"size": 13, "weight": 400}},
    ///   "names": {"look.knob": "keel.parametric"}}`;
    /// colours are `#rrggbb` or `#rrggbbaa`; a name's key is written whole. Unknown sections are
    /// ignored; malformed input leaves the theme untouched and reports the error.
    [[nodiscard]] base::Status mergeJson(std::string_view json);
    /// A generation counter that changes with every mutation, for caches keyed by theme.
    [[nodiscard]] std::uint64_t generation() const noexcept { return generation_; }
    [[nodiscard]] std::size_t size() const noexcept { return colors_.size() + metrics_.size() + fonts_.size() + names_.size(); }

private:
    template <class T>
    struct Entry {
        ThemeKey key;
        T value;
    };
    template <class T>
    static const T* find(const std::vector<Entry<T>>& entries, ThemeKey key) noexcept;
    template <class T>
    static void store(std::vector<Entry<T>>& entries, ThemeKey key, const T& value);

    struct NameValue {
        std::string text;
        ThemeKey key = 0; ///< themeKey(text)
    };

    std::vector<Entry<Color>> colors_;
    std::vector<Entry<float>> metrics_;
    std::vector<Entry<ThemeFont>> fonts_;
    std::vector<Entry<NameValue>> names_;
    std::uint64_t generation_ = 0;
};

} // namespace keel::ui
