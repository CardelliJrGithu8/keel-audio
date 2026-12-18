#include <keel/ui/core/theme.hpp>

#include <keel/state/json_codec.hpp>
#include <keel/state/tree.hpp>

#include <algorithm>
#include <cstdlib>
#include <string>

namespace keel::ui {

namespace {

/// Parses `#rrggbb` or `#rrggbbaa`; returns false for anything else.
bool parseHexColor(std::string_view text, Color& out) noexcept {
    if (text.size() != 7 && text.size() != 9) {
        return false;
    }
    if (text[0] != '#') {
        return false;
    }
    std::uint32_t value = 0;
    for (std::size_t i = 1; i < text.size(); ++i) {
        const char c = text[i];
        std::uint32_t digit = 0;
        if (c >= '0' && c <= '9') {
            digit = static_cast<std::uint32_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<std::uint32_t>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<std::uint32_t>(c - 'A' + 10);
        } else {
            return false;
        }
        value = (value << 4) | digit;
    }
    if (text.size() == 7) {
        value = (value << 8) | 0xffu;
    }
    out = Color::hex(value);
    return true;
}

bool numberOf(const state::Value& value, float& out) noexcept {
    if (const double* d = value.asDouble()) {
        out = static_cast<float>(*d);
        return true;
    }
    if (const std::int64_t* i = value.asInt()) {
        out = static_cast<float>(*i);
        return true;
    }
    return false;
}

} // namespace

template <class T>
const T* Theme::find(const std::vector<Entry<T>>& entries, ThemeKey key) noexcept {
    for (const Entry<T>& e : entries) {
        if (e.key == key) {
            return &e.value;
        }
    }
    return nullptr;
}

template <class T>
void Theme::store(std::vector<Entry<T>>& entries, ThemeKey key, const T& value) {
    for (Entry<T>& e : entries) {
        if (e.key == key) {
            e.value = value;
            return;
        }
    }
    entries.push_back(Entry<T>{key, value});
}

Color Theme::color(ThemeKey key, Color fallback) const noexcept {
    const Color* c = find(colors_, key);
    return c != nullptr ? *c : fallback;
}

float Theme::metric(ThemeKey key, float fallback) const noexcept {
    const float* m = find(metrics_, key);
    return m != nullptr ? *m : fallback;
}

const ThemeFont& Theme::font(ThemeKey key) const noexcept {
    static const ThemeFont fallback{};
    const ThemeFont* f = find(fonts_, key);
    return f != nullptr ? *f : fallback;
}

std::string_view Theme::name(ThemeKey key) const noexcept {
    const NameValue* n = find(names_, key);
    return n != nullptr ? std::string_view(n->text) : std::string_view();
}

ThemeKey Theme::nameKey(ThemeKey key) const noexcept {
    const NameValue* n = find(names_, key);
    return n != nullptr ? n->key : 0;
}

bool Theme::has(ThemeKey key) const noexcept {
    return find(colors_, key) != nullptr || find(metrics_, key) != nullptr || find(fonts_, key) != nullptr ||
           find(names_, key) != nullptr;
}

void Theme::setName(ThemeKey key, std::string_view value) {
    if (value.empty()) {
        const auto it = std::find_if(names_.begin(), names_.end(), [key](const Entry<NameValue>& e) { return e.key == key; });
        if (it != names_.end()) {
            names_.erase(it);
            ++generation_;
        }
        return;
    }
    store(names_, key, NameValue{std::string(value), themeKey(value)});
    ++generation_;
}

void Theme::setColor(ThemeKey key, Color value) {
    store(colors_, key, value);
    ++generation_;
}

void Theme::setMetric(ThemeKey key, float value) {
    store(metrics_, key, value);
    ++generation_;
}

void Theme::setFont(ThemeKey key, const ThemeFont& value) {
    store(fonts_, key, value);
    ++generation_;
}

void Theme::fillFrom(const Theme& other) { fillFrom(other, nullptr); }

void Theme::fillFrom(const Theme& other, bool (*carry)(ThemeKey key) noexcept) {
    const auto fill = [carry](auto& mine, const auto& theirs) {
        bool added = false;
        for (const auto& e : theirs) {
            if ((carry == nullptr || carry(e.key)) && find(mine, e.key) == nullptr) {
                mine.push_back(e);
                added = true;
            }
        }
        return added;
    };
    const bool colors = fill(colors_, other.colors_);
    const bool metrics = fill(metrics_, other.metrics_);
    const bool fonts = fill(fonts_, other.fonts_);
    const bool names = fill(names_, other.names_);
    if (colors || metrics || fonts || names) {
        ++generation_;
    }
}

base::Status Theme::mergeJson(std::string_view json) {
    auto decoded = state::json::decode(json);
    KEEL_TRY(decoded);
    const state::Tree& tree = decoded.value();
    // Validate everything first so that a bad file changes nothing.
    std::vector<Entry<Color>> colors;
    std::vector<Entry<float>> metrics;
    std::vector<Entry<ThemeFont>> fonts;
    bool ok = true;
    if (const state::Tree* section = tree.findChild("colors")) {
        section->forEach([&](std::string_view name, const state::Value& value) {
            Color c;
            const std::string* text = value.asString();
            if (text == nullptr || !parseHexColor(*text, c)) {
                ok = false;
                return;
            }
            colors.push_back(Entry<Color>{themeKey("color." + std::string(name)), c});
        });
    }
    if (const state::Tree* section = tree.findChild("metrics")) {
        section->forEach([&](std::string_view name, const state::Value& value) {
            float m = 0.0f;
            if (!numberOf(value, m)) {
                ok = false;
                return;
            }
            metrics.push_back(Entry<float>{themeKey("metric." + std::string(name)), m});
        });
    }
    if (const state::Tree* section = tree.findChild("fonts")) {
        section->forEach([&](std::string_view name, const state::Value& value) {
            const state::Tree* spec = value.asTree();
            if (spec == nullptr) {
                ok = false;
                return;
            }
            ThemeFont f = font(themeKey("font." + std::string(name)));
            if (const state::Value* size = spec->find("size")) {
                if (!numberOf(*size, f.sizePx)) {
                    ok = false;
                }
            }
            if (const state::Value* weight = spec->find("weight")) {
                if (!numberOf(*weight, f.weight)) {
                    ok = false;
                }
            }
            if (const state::Value* family = spec->find("family")) {
                if (const std::string* text = family->asString()) {
                    f.family = *text;
                } else {
                    ok = false;
                }
            }
            if (const state::Value* tracking = spec->find("tracking")) {
                if (!numberOf(*tracking, f.tracking)) {
                    ok = false;
                }
            }
            if (const state::Value* glow = spec->find("glow")) {
                if (!numberOf(*glow, f.glow)) {
                    ok = false;
                }
            }
            if (const state::Value* letters = spec->find("case")) {
                const std::string* text = letters->asString();
                if (text != nullptr && (*text == "upper" || *text == "none")) {
                    f.upper = *text == "upper";
                } else {
                    ok = false;
                }
            }
            fonts.push_back(Entry<ThemeFont>{themeKey("font." + std::string(name)), f});
        });
    }
    std::vector<Entry<NameValue>> names;
    if (const state::Tree* section = tree.findChild("names")) {
        section->forEach([&](std::string_view name, const state::Value& value) {
            const std::string* text = value.asString();
            if (text == nullptr) {
                ok = false;
                return;
            }
            names.push_back(Entry<NameValue>{themeKey(name), NameValue{*text, themeKey(*text)}});
        });
    }
    if (!ok) {
        return base::baseError(base::BaseError::Corrupt, "theme file has a malformed token");
    }
    for (const Entry<NameValue>& e : names) {
        if (e.value.text.empty()) {
            setName(e.key, {});
        } else {
            store(names_, e.key, e.value);
        }
    }
    for (const Entry<Color>& e : colors) {
        store(colors_, e.key, e.value);
    }
    for (const Entry<float>& e : metrics) {
        store(metrics_, e.key, e.value);
    }
    for (const Entry<ThemeFont>& e : fonts) {
        store(fonts_, e.key, e.value);
    }
    ++generation_;
    return {};
}

Theme Theme::defaultDark() {
    Theme t;
    t.setColor(theme::kColorBackground, Color::hexRgb(0x1b1e24));
    t.setColor(theme::kColorSurface, Color::hexRgb(0x23272f));
    t.setColor(theme::kColorSurfaceRaised, Color::hexRgb(0x2c313a));
    t.setColor(theme::kColorBorder, Color::hexRgb(0x3a4049));
    t.setColor(theme::kColorText, Color::hexRgb(0xe6e8eb));
    t.setColor(theme::kColorTextMuted, Color::hexRgb(0x9aa3ad));
    t.setColor(theme::kColorAccent, Color::hexRgb(0xf59e0b));
    t.setColor(theme::kColorAccentText, Color::hexRgb(0x1b1e24));
    t.setColor(theme::kColorHover, Color(1.0f, 1.0f, 1.0f, 0.06f));
    t.setColor(theme::kColorPressed, Color(1.0f, 1.0f, 1.0f, 0.12f));
    t.setColor(theme::kColorFocus, Color::hexRgb(0x60a5fa));
    t.setColor(theme::kColorTrack, Color::hexRgb(0x151719));
    t.setColor(theme::kColorMeterLow, Color::hexRgb(0x22c55e));
    t.setColor(theme::kColorMeterHigh, Color::hexRgb(0xf59e0b));
    t.setColor(theme::kColorMeterPeak, Color::hexRgb(0xef4444));
    t.setColor(theme::kColorSelection, Color::hexRgb(0xf59e0b, 0.35f));
    t.setColor(theme::kColorScrim, Color(0.0f, 0.0f, 0.0f, 0.4f));
    t.setColor(theme::kColorShadow, Color(0.0f, 0.0f, 0.0f, 0.55f));
    t.setColor(theme::kColorBevelLight, Color(1.0f, 1.0f, 1.0f, 0.45f));
    t.setColor(theme::kColorBevelDark, Color(0.0f, 0.0f, 0.0f, 0.65f));
    t.setColor(theme::kColorSpecular, Color(1.0f, 1.0f, 1.0f, 0.32f));
    t.setMetric(theme::kMetricRadius, 6.0f);
    t.setMetric(theme::kMetricBorder, 1.0f);
    t.setMetric(theme::kMetricSpacing, 8.0f);
    t.setMetric(theme::kMetricControlHeight, 24.0f);
    t.setMetric(theme::kMetricFocusRing, 2.0f);
    t.setMetric(theme::kMetricDepth, 0.0f);
    t.setMetric(theme::kMetricTooltipWidth, 300.0f);
    t.setFont(theme::kFontLabel, ThemeFont{13.0f, 400.0f, {}});
    t.setFont(theme::kFontValue, ThemeFont{12.0f, 500.0f, {}});
    t.setFont(theme::kFontTitle, ThemeFont{15.0f, 600.0f, {}});
    t.setFont(theme::kFontSmall, ThemeFont{11.0f, 400.0f, {}});
    t.generation_ = 1;
    return t;
}

Theme Theme::defaultLight() {
    Theme t = defaultDark();
    t.setColor(theme::kColorBackground, Color::hexRgb(0xf3f4f6));
    t.setColor(theme::kColorSurface, Color::hexRgb(0xffffff));
    t.setColor(theme::kColorSurfaceRaised, Color::hexRgb(0xf9fafb));
    t.setColor(theme::kColorBorder, Color::hexRgb(0xd1d5db));
    t.setColor(theme::kColorText, Color::hexRgb(0x111827));
    t.setColor(theme::kColorTextMuted, Color::hexRgb(0x6b7280));
    t.setColor(theme::kColorAccent, Color::hexRgb(0x2563eb));
    t.setColor(theme::kColorAccentText, Color::hexRgb(0xffffff));
    t.setColor(theme::kColorHover, Color(0.0f, 0.0f, 0.0f, 0.04f));
    t.setColor(theme::kColorPressed, Color(0.0f, 0.0f, 0.0f, 0.08f));
    t.setColor(theme::kColorFocus, Color::hexRgb(0x2563eb));
    t.setColor(theme::kColorTrack, Color::hexRgb(0xe5e7eb));
    t.setColor(theme::kColorSelection, Color::hexRgb(0x2563eb, 0.25f));
    t.setColor(theme::kColorScrim, Color(0.0f, 0.0f, 0.0f, 0.25f));
    t.setColor(theme::kColorShadow, Color(0.0f, 0.0f, 0.0f, 0.28f));
    t.setColor(theme::kColorBevelLight, Color(1.0f, 1.0f, 1.0f, 0.95f));
    t.setColor(theme::kColorBevelDark, Color(0.0f, 0.0f, 0.0f, 0.32f));
    t.setColor(theme::kColorSpecular, Color(1.0f, 1.0f, 1.0f, 0.72f));
    t.generation_ = 2;
    return t;
}

} // namespace keel::ui
