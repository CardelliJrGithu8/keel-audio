#include "explorer.hpp"

#include "card.hpp"

#include <keel/base/file.hpp>
#include <keel/base/path.hpp>
#include <keel/base/roles.hpp>
#include <keel/image/image.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/core/visual_design.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/platform/window.hpp>
#include <keel/ui/text/font.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/dropdown.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/looks.hpp>
#include <keel/ui/widgets/scroll_view.hpp>
#include <keel/ui/widgets/tabs.hpp>
#include <keel/ui/widgets/text_field.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace keel::showcase {

using namespace keel::ui;

namespace {

// ---- colour, as a person edits it ---------------------------------------------------------------

/// Hue in degrees, saturation and lightness in 0..1.
struct Hsl {
    float h = 0.0f;
    float s = 0.0f;
    float l = 0.0f;
};

Hsl toHsl(Color c) {
    const float hi = std::max({c.r, c.g, c.b});
    const float lo = std::min({c.r, c.g, c.b});
    Hsl out;
    out.l = 0.5f * (hi + lo);
    const float chroma = hi - lo;
    if (chroma <= 1e-6f) {
        return out;
    }
    out.s = std::clamp(chroma / (1.0f - std::abs(2.0f * out.l - 1.0f)), 0.0f, 1.0f);
    float sector = 0.0f;
    if (hi == c.r) {
        sector = std::fmod((c.g - c.b) / chroma + 6.0f, 6.0f);
    } else if (hi == c.g) {
        sector = (c.b - c.r) / chroma + 2.0f;
    } else {
        sector = (c.r - c.g) / chroma + 4.0f;
    }
    out.h = 60.0f * sector;
    return out;
}

Color fromHsl(Hsl v, float alpha) {
    const float s = std::clamp(v.s, 0.0f, 1.0f);
    const float l = std::clamp(v.l, 0.0f, 1.0f);
    const float sector = std::fmod(std::fmod(v.h, 360.0f) + 360.0f, 360.0f) / 60.0f;
    const float chroma = (1.0f - std::abs(2.0f * l - 1.0f)) * s;
    const float x = chroma * (1.0f - std::abs(std::fmod(sector, 2.0f) - 1.0f));
    const float m = l - 0.5f * chroma;
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    switch (static_cast<int>(sector)) {
    case 0: r = chroma; g = x; break;
    case 1: r = x; g = chroma; break;
    case 2: g = chroma; b = x; break;
    case 3: g = x; b = chroma; break;
    case 4: r = x; b = chroma; break;
    default: r = chroma; b = x; break;
    }
    return {r + m, g + m, b + m, std::clamp(alpha, 0.0f, 1.0f)};
}

/// `#rrggbb`, or `#rrggbbaa` when it is not opaque: as theme JSON writes it.
std::string hexOf(Color c) {
    const std::uint32_t rgba = c.toRgba8();
    char text[16];
    if ((rgba & 0xffu) == 0xffu) {
        std::snprintf(text, sizeof(text), "#%06x", static_cast<unsigned>(rgba >> 8));
    } else {
        std::snprintf(text, sizeof(text), "#%08x", static_cast<unsigned>(rgba));
    }
    return text;
}

/// A colour typed as `#rrggbb` or `#rrggbbaa`, the hash optional and spaces ignored.
std::optional<Color> parseHex(std::string_view text) {
    std::string digits;
    for (const char c : text) {
        if (c != ' ' && c != '#') {
            digits.push_back(c);
        }
    }
    if (digits.size() != 6 && digits.size() != 8) {
        return std::nullopt;
    }
    std::uint32_t value = 0;
    for (const char c : digits) {
        const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (digit < 0) {
            return std::nullopt;
        }
        value = (value << 4) | static_cast<std::uint32_t>(digit);
    }
    return digits.size() == 6 ? Color::hexRgb(value) : Color::hex(value);
}

// ---- what can be edited, beyond the look's own vocabulary ---------------------------------------

/// A colour of the framework's own that a theme sets, with what a person calls it.
struct ColourToken {
    ThemeKey key;
    std::string_view label;
};

const std::array<ColourToken, 20> kFrameworkColours{{
    {theme::kColorBackground, "Window"},
    {theme::kColorSurface, "Panel"},
    {theme::kColorSurfaceRaised, "Raised face"},
    {theme::kColorBorder, "Border"},
    {theme::kColorText, "Text"},
    {theme::kColorTextMuted, "Secondary text"},
    {theme::kColorAccent, "Accent"},
    {theme::kColorAccentText, "Text on the accent"},
    {theme::kColorFocus, "Focus ring"},
    {theme::kColorTrack, "Track and field"},
    {theme::kColorSelection, "Selection"},
    {theme::kColorHover, "Hover"},
    {theme::kColorPressed, "Pressed"},
    {theme::kColorMeterLow, "Meter"},
    {theme::kColorMeterHigh, "Meter, high"},
    {theme::kColorMeterPeak, "Meter, peak"},
    {theme::kColorShadow, "Shadow"},
    {theme::kColorSpecular, "Specular light"},
    {themeKey("color.accentSecondary"), "Second accent"},
    {themeKey("color.accentTertiary"), "Third accent"},
}};

/// A metric of the framework's own that the look's vocabulary does not list.
struct MetricToken {
    ThemeKey key;
    std::string_view label;
    float minimum;
    float maximum;
    float fallback;
};

const std::array<MetricToken, 5> kFrameworkMetrics{{
    {theme::kMetricControlHeight, "Control height", 16.0f, 48.0f, 24.0f},
    {theme::kMetricFocusRing, "Focus ring", 1.0f, 6.0f, 2.0f},
    {theme::kMetricTooltipWidth, "Tooltip width", 120.0f, 600.0f, 300.0f},
    {theme::kMetricDepth, "Depth (Keel's own widgets)", 0.0f, 1.0f, 0.0f},
    {theme::kMetricTrackOutline, "Track and meter outline", 0.0f, 4.0f, 0.0f},
}};

struct FontRole {
    ThemeKey key;
    std::string_view label;
};

const std::array<FontRole, 4> kFontRoles{{
    {theme::kFontTitle, "Title"},
    {theme::kFontLabel, "Label"},
    {theme::kFontValue, "Value"},
    {theme::kFontSmall, "Small"},
}};

/// Each system as C++ spells it, for the code the explorer copies.
constexpr std::array<std::string_view, static_cast<std::size_t>(visual::System::Count)> kSystemEnumerators{
    "Classic", "Studio",     "Neon",  "Phosphor", "Ultraviolet", "Glass",  "Holographic", "Laboratory", "Digital",
    "Industrial", "Brut",    "Street", "Psychedelic", "Organic", "Luxury", "Toy",         "Blueprint",  "Surreal"};

// ---- the rule readability is measured against ----------------------------------------------------

enum class Rule : std::uint8_t { WcagAA, Generator, HighContrast };

constexpr std::array<std::string_view, 3> kRuleNames{"WCAG AA", "Keel's generator", "High contrast"};

visual::ReadabilityRule ruleFor(Rule rule) noexcept {
    switch (rule) {
    case Rule::WcagAA:
        return visual::kWcagAA;
    case Rule::Generator:
        return visual::ReadabilityRule{};
    case Rule::HighContrast:
        return visual::kHighContrast;
    }
    return visual::kWcagAA;
}

} // namespace

namespace {

// ---- the model: what is being edited, where it started, and its history ---------------------------

/// Where the theme being edited started: one of the systems, or a generated concept.
struct Origin {
    std::optional<visual::System> system; ///< none for a generated concept
    std::uint32_t seed = 0;               ///< a concept's
    std::string name;                     ///< "Neon", "Radioactive Laboratory"
    std::string note;                     ///< the card's line under its title
};

/// The explorer's state, with no window in it: the theme being edited and where it started, its
/// history, and how its readability is measured. Every change is one step for undo, and a slider
/// dragged from press to release is one step however far it travels.
class Model {
public:
    using Listener = std::function<void()>;

    explicit Model(visual::System system = visual::System::Studio) { reset(stateFor(system)); }

    void startFrom(visual::System system) {
        State next = stateFor(system);
        commit(std::move(next), "Started from " + std::string(visual::systemName(system)));
    }
    void startFromConcept(std::uint32_t seed) {
        State next;
        visual::Concept made = visual::generateSystem(seed);
        next.origin.seed = seed;
        next.origin.name = made.name;
        next.origin.note = "generated from seed " + std::to_string(seed) + ": " + made.description.substr(0, made.description.find('\n'));
        next.originTheme = std::move(made.theme);
        next.theme = next.originTheme;
        commit(std::move(next), "Started from " + made.name);
    }
    /// Merges theme JSON onto the theme being edited, as one step; false, with nothing changed and
    /// `error` saying why, when it is not theme JSON.
    bool open(std::string_view json, std::string_view name, std::string& error) {
        Theme merged = now_.theme;
        const base::Status status = merged.mergeJson(json);
        if (!status.ok()) {
            error = status.error().message;
            return false;
        }
        State next = now_;
        next.theme = std::move(merged);
        commit(std::move(next), "Opened " + std::string(name));
        return true;
    }

    void setPart(ThemeKey key, std::string_view choice, std::string what) {
        if (now_.theme.name(key) == choice) {
            return;
        }
        edit(std::move(what), [&](Theme& t) { t.setName(key, choice); });
    }
    void setColor(ThemeKey key, Color colour, std::string what) {
        if (now_.theme.has(key) && now_.theme.color(key).toRgba8() == colour.toRgba8()) {
            return;
        }
        edit(std::move(what), [&](Theme& t) { t.setColor(key, colour); });
    }
    void setMetric(ThemeKey key, float value, std::string what) {
        if (now_.theme.has(key) && now_.theme.metric(key) == value) {
            return;
        }
        edit(std::move(what), [&](Theme& t) { t.setMetric(key, value); });
    }
    void setFont(ThemeKey key, const ThemeFont& font, std::string what) {
        if (now_.theme.has(key) && now_.theme.font(key) == font) {
            return;
        }
        edit(std::move(what), [&](Theme& t) { t.setFont(key, font); });
    }
    /// Moves what falls short of the rule, as visual::readable does: one step, or none when the
    /// theme already meets it.
    void makeReadable() {
        Theme moved = visual::readable(now_.theme, ruleFor(rule_));
        if (visual::themeJson(moved) == visual::themeJson(now_.theme)) {
            last_ = "Nothing to move: it meets " + std::string(kRuleNames[static_cast<std::size_t>(rule_)]);
            notify();
            return;
        }
        State next = now_;
        next.theme = std::move(moved);
        commit(std::move(next), "Made readable at " + std::string(kRuleNames[static_cast<std::size_t>(rule_)]));
    }

    /// Changes between these are one step: a slider's drag, from press to release.
    void beginGesture() {
        gesture_ = true;
        gestureStepped_ = false;
    }
    void endGesture() { gesture_ = false; }

    bool undo() {
        if (undo_.empty()) {
            return false;
        }
        last_ = "Undid: " + now_.what;
        redo_.push_back(std::move(now_));
        now_ = std::move(undo_.back());
        undo_.pop_back();
        gesture_ = false;
        refresh();
        return true;
    }
    bool redo() {
        if (redo_.empty()) {
            return false;
        }
        undo_.push_back(std::move(now_));
        now_ = std::move(redo_.back());
        redo_.pop_back();
        last_ = "Redid: " + now_.what;
        refresh();
        return true;
    }
    [[nodiscard]] bool canUndo() const noexcept { return !undo_.empty(); }
    [[nodiscard]] bool canRedo() const noexcept { return !redo_.empty(); }

    void setRule(Rule rule) {
        rule_ = rule;
        refresh();
    }
    [[nodiscard]] Rule rule() const noexcept { return rule_; }
    /// Shows the theme made high-contrast (visual::highContrast); edits still go to the theme.
    void setHighContrast(bool on) {
        high_ = on;
        refresh();
    }
    [[nodiscard]] bool highContrast() const noexcept { return high_; }
    /// Shows the card as someone with `vision` sees it (LayerEffect::colorVision); the figures stay
    /// the rule's, the least any kind of eyes sees (docs/VISUAL_SYSTEM.md §13).
    void setVision(ColorVision vision) {
        vision_ = vision;
        notify();
    }
    [[nodiscard]] ColorVision vision() const noexcept { return vision_; }
    /// The kinds of eyes for which the theme as the card shows it falls short of the rule.
    [[nodiscard]] std::vector<ColorVision> shortFor() const {
        std::vector<ColorVision> out;
        for (std::size_t v = 0; v < kColorVisionCount; ++v) {
            if (!visual::meets(seen_[v], ruleFor(rule_))) {
                out.push_back(static_cast<ColorVision>(v));
            }
        }
        return out;
    }

    [[nodiscard]] const Theme& theme() const noexcept { return now_.theme; }
    /// What the card shows: the theme, or the theme made high-contrast.
    [[nodiscard]] const Theme& shown() const noexcept { return shown_; }
    [[nodiscard]] const Origin& origin() const noexcept { return now_.origin; }
    [[nodiscard]] const Theme& originTheme() const noexcept { return now_.originTheme; }
    /// The look's pairs, as the card shows them.
    [[nodiscard]] const visual::LookContrast& contrast() const noexcept { return contrast_; }
    [[nodiscard]] bool meets() const noexcept { return visual::meets(contrast_, ruleFor(rule_)); }
    /// Whether the card is drawn with the parametric look at all: Classic names none.
    [[nodiscard]] bool looked() const noexcept { return !shown_.name(look::kAll).empty(); }
    /// How many tokens differ from where it started.
    [[nodiscard]] std::size_t changes() const noexcept { return changes_; }
    /// What the last step did, for the status line.
    [[nodiscard]] const std::string& last() const noexcept { return last_; }

    [[nodiscard]] std::string wholeJson() const { return visual::themeJson(now_.theme); }
    [[nodiscard]] std::string changesJson() const { return visual::themeJsonChanges(now_.originTheme, now_.theme); }
    /// C++ that builds the theme: where it started, and the changes merged onto it.
    [[nodiscard]] std::string code() const {
        const Origin& o = now_.origin;
        std::string out = "// " + o.name + ", as changed in keel-visual-showcase --explore (docs/VISUAL_SYSTEM.md §12).\n";
        if (o.system.has_value()) {
            out += "Theme theme = visual::systemTheme(visual::System::" +
                   std::string(kSystemEnumerators[static_cast<std::size_t>(*o.system)]) + ");\n";
        } else {
            out += "Theme theme = visual::generateSystem(" + std::to_string(o.seed) + ").theme;\n";
        }
        out += "static_cast<void>(theme.mergeJson(R\"keel(" + changesJson() + ")keel\"));\n";
        return out;
    }

    void setListener(Listener listener) { listener_ = std::move(listener); }

private:
    struct State {
        Origin origin;
        Theme originTheme;
        Theme theme;
        std::string what; ///< the step that made it
    };

    static State stateFor(visual::System system) {
        State s;
        s.origin.system = system;
        s.origin.name = std::string(visual::systemName(system));
        s.origin.note = "Undo takes back any change. Save changes keeps what differs from " + s.origin.name + ".";
        s.originTheme = visual::systemTheme(system);
        s.theme = s.originTheme;
        return s;
    }
    void reset(State s) {
        now_ = std::move(s);
        undo_.clear();
        redo_.clear();
        refresh();
    }
    void edit(std::string what, const std::function<void(Theme&)>& change) {
        State next = now_;
        change(next.theme);
        commit(std::move(next), std::move(what));
    }
    void commit(State next, std::string what) {
        next.what = what;
        if (gesture_ && gestureStepped_) {
            now_ = std::move(next); // the same drag: still one step
        } else {
            undo_.push_back(std::move(now_));
            if (undo_.size() > kHistory) {
                undo_.erase(undo_.begin());
            }
            now_ = std::move(next);
            redo_.clear();
            gestureStepped_ = gesture_;
        }
        last_ = std::move(what);
        refresh();
    }
    void refresh() {
        shown_ = high_ ? visual::highContrast(now_.theme) : now_.theme;
        contrast_ = visual::lookContrast(shown_);
        for (std::size_t v = 0; v < kColorVisionCount; ++v) {
            seen_[v] = visual::lookContrast(shown_, static_cast<ColorVision>(v));
        }
        Theme delta;
        changes_ = delta.mergeJson(changesJson()).ok() ? delta.size() : 0;
        notify();
    }
    void notify() {
        if (listener_) {
            listener_();
        }
    }

    static constexpr std::size_t kHistory = 200;
    State now_;
    std::vector<State> undo_;
    std::vector<State> redo_;
    bool gesture_ = false;
    bool gestureStepped_ = false;
    Rule rule_ = Rule::WcagAA;
    bool high_ = false;
    ColorVision vision_ = ColorVision::Typical;
    Theme shown_;
    visual::LookContrast contrast_;
    std::array<visual::LookContrast, kColorVisionCount> seen_{};
    std::size_t changes_ = 0;
    std::string last_;
    Listener listener_;
};

} // namespace

namespace {

// ---- the view: Keel's own widgets, in Keel's dark theme, around the card ---------------------------

constexpr Size kExplorer{1240.0f, 628.0f};

/// The explorer's own ink for a figure short of its rule: a light red that itself reads at 6.6:1
/// on Keel's dark panel, where the meters' peak red reads 4.0, short of the 4.5 small text needs
/// (the check prints both).
constexpr ThemeKey kShortInk = themeKey("color.explorer.short");

/// Keel's dark theme, which draws everything around the card, with that one ink added.
Theme chromeTheme() {
    Theme t = Theme::defaultDark();
    t.setColor(kShortInk, Color::hexRgb(0xff8a80));
    return t;
}
constexpr float kRow = 30.0f;    ///< a row of a page: its label, its control, its value
constexpr float kLabelWidth = 132.0f;
constexpr float kControlX = 138.0f;
constexpr float kControlWidth = 182.0f;
constexpr float kValueX = 326.0f;
constexpr float kValueWidth = 54.0f;

/// A colour over a checker, so that its alpha shows.
class Swatch final : public Element {
public:
    void setColour(Color colour) {
        if (colour != colour_) {
            colour_ = colour;
            requestPaint();
        }
    }
    void paint(Painter& p) override {
        const Rect b = localBounds();
        constexpr float kCell = 5.0f;
        p.fillRect(b, Color::gray(0.86f));
        for (float y = 0.0f; y < b.height; y += kCell) {
            for (float x = 0.0f; x < b.width; x += kCell) {
                if ((static_cast<int>(x / kCell) + static_cast<int>(y / kCell)) % 2 != 0) {
                    p.fillRect({x, y, std::min(kCell, b.width - x), std::min(kCell, b.height - y)}, Color::gray(0.62f));
                }
            }
        }
        p.fillRect(b, colour_);
        StrokeStyle edge;
        edge.width = 1.0f;
        p.strokeRoundedRect({b.inset(0.5f, 0.5f), 2.0f}, edge, theme().color(theme::kColorBorder));
    }

private:
    Color colour_ = Color::transparent();
};

/// A row of the colour list: the colour's swatch, its name and its value. Pressing it chooses the
/// colour the editor above edits; to a screen reader it is a button named for the colour.
class ColourRow final : public Button {
public:
    ColourRow(std::string label, ThemeKey key) : Button(std::move(label)), key_(key) {
        layoutStyle().justify = Justify::Start;
        layoutStyle().padding = Edges(30.0f, 2.0f, 8.0f, 2.0f);
        layoutStyle().height = 24.0f;
        // Placed from the content box, which starts after the padding the name is set in: the
        // swatch sits back in that padding, the value at the far end.
        swatch_ = &emplace<Swatch>();
        place(*swatch_, {-24.0f, 2.0f, 18.0f, 16.0f});
        value_ = &emplace<Label>(std::string(), theme::kFontSmall, theme::kColorTextMuted);
        value_->setAlign(TextAlign::End);
        place(*value_, {176.0f, 1.0f, 160.0f, 18.0f});
    }
    [[nodiscard]] ThemeKey key() const noexcept { return key_; }
    void show(Color colour, const std::string& value) {
        swatch_->setColour(colour);
        if (value_->text() != value) {
            value_->setText(value);
        }
    }
    void setChosen(bool chosen) {
        if (chosen != chosen_) {
            chosen_ = chosen;
            requestPaint();
        }
    }
    void paint(Painter& p) override {
        if (chosen_ || hovered()) {
            p.fillRoundedRect({localBounds(), 4.0f}, theme().color(chosen_ ? theme::kColorSelection : theme::kColorHover));
        }
    }

private:
    ThemeKey key_;
    Swatch* swatch_ = nullptr;
    Label* value_ = nullptr;
    bool chosen_ = false;
};

/// A slider in its row, with the value it stands for written beside it.
struct ValueSlider {
    Slider* slider = nullptr;
    Label* value = nullptr;
    float minimum = 0.0f;
    float maximum = 1.0f;
    bool whole = false;

    [[nodiscard]] float valueOf(float normalized) const noexcept {
        const float v = minimum + std::clamp(normalized, 0.0f, 1.0f) * (maximum - minimum);
        return whole ? std::round(v) : v;
    }
    [[nodiscard]] float normalizedOf(float v) const noexcept {
        return maximum > minimum ? std::clamp((v - minimum) / (maximum - minimum), 0.0f, 1.0f) : 0.0f;
    }
};

std::string figure(float v, bool whole) {
    char text[32];
    if (whole) {
        std::snprintf(text, sizeof(text), "%.0f", static_cast<double>(v));
    } else if (std::abs(v) >= 100.0f) {
        std::snprintf(text, sizeof(text), "%.0f", static_cast<double>(v));
    } else if (std::abs(v) >= 10.0f) {
        std::snprintf(text, sizeof(text), "%.1f", static_cast<double>(v));
    } else {
        std::snprintf(text, sizeof(text), "%.3g", static_cast<double>(v));
    }
    return text;
}

/// A row of a page, `height` tall, its parts placed in it.
Element& row(Element& page, float height = kRow) {
    Element& r = page.emplace<Element>();
    r.layoutStyle().height = height;
    r.layoutStyle().shrink = 0.0f;
    return r;
}

/// A slider row: the label, the slider and its value. The slider tells a screen reader its value in
/// the token's own units (RangeControl::setPlainRange), and a drag is one step for undo.
ValueSlider sliderRow(Element& page, std::string_view label, float minimum, float maximum, bool whole) {
    Element& r = row(page);
    Label& name = r.emplace<Label>(std::string(label));
    place(name, {4.0f, 5.0f, kLabelWidth, 20.0f});
    ValueSlider s;
    s.minimum = minimum;
    s.maximum = maximum;
    s.whole = whole;
    s.slider = &r.emplace<Slider>();
    s.slider->setTitle(label);
    place(*s.slider, {kControlX, 3.0f, kControlWidth, 24.0f});
    RangeControl::PlainRange range;
    range.minimum = minimum;
    range.maximum = maximum;
    range.toPlain = [s](float n) { return s.valueOf(n); };
    range.toNormalized = [s](float v) { return s.normalizedOf(v); };
    s.slider->setPlainRange(std::move(range));
    s.slider->setFormatter([s](float n) { return figure(s.valueOf(n), s.whole); });
    if (whole) {
        s.slider->setSteps(static_cast<std::uint32_t>(maximum - minimum) + 1u);
    }
    s.value = &r.emplace<Label>(std::string(), theme::kFontSmall, theme::kColorTextMuted);
    s.value->setAlign(TextAlign::End);
    place(*s.value, {kValueX, 6.0f, kValueWidth, 18.0f});
    return s;
}

/// The look's pairs as the readability panel lists them, each with the figure of the rule it is
/// held to (visual::meets): a contrast ratio, or for what marks a state, a colour difference.
struct PairRow {
    std::string_view label;
    double visual::LookContrast::*pair;
    double visual::ReadabilityRule::*needs;
    bool difference = false; ///< CIEDE2000, not a ratio
};

constexpr std::array<PairRow, 20> kPairRows{{
    {"Text", &visual::LookContrast::text, &visual::ReadabilityRule::text},
    {"Secondary text", &visual::LookContrast::muted, &visual::ReadabilityRule::muted},
    {"Lit on the panel", &visual::LookContrast::lit, &visual::ReadabilityRule::graphics},
    {"Lit on unlit", &visual::LookContrast::value, &visual::ReadabilityRule::graphics},
    {"Knob pointer", &visual::LookContrast::indicator, &visual::ReadabilityRule::graphics},
    {"Button label", &visual::LookContrast::button, &visual::ReadabilityRule::button},
    {"Meter", &visual::LookContrast::meter, &visual::ReadabilityRule::graphics},
    {"Field text", &visual::LookContrast::field, &visual::ReadabilityRule::button},
    {"Placeholder", &visual::LookContrast::placeholder, &visual::ReadabilityRule::muted},
    {"Selected tab", &visual::LookContrast::tab, &visual::ReadabilityRule::button},
    {"Idle tab", &visual::LookContrast::tabIdle, &visual::ReadabilityRule::muted},
    {"Highlighted row", &visual::LookContrast::highlight, &visual::ReadabilityRule::button},
    {"Tooltip", &visual::LookContrast::tooltip, &visual::ReadabilityRule::button},
    {"Selected tab shows", &visual::LookContrast::tabShows, &visual::ReadabilityRule::shows, true},
    {"Highlighted row shows", &visual::LookContrast::highlightShows, &visual::ReadabilityRule::shows, true},
    {"Menu on its popup", &visual::LookContrast::popup, &visual::ReadabilityRule::button},
    {"Menu, secondary", &visual::LookContrast::popupMuted, &visual::ReadabilityRule::muted},
    {"List rows", &visual::LookContrast::row, &visual::ReadabilityRule::button},
    {"List, secondary", &visual::LookContrast::rowMuted, &visual::ReadabilityRule::muted},
    {"Scroll thumb", &visual::LookContrast::scrollbar, &visual::ReadabilityRule::graphics},
}};

constexpr std::array<std::string_view, kColorVisionCount> kVisionNames{"Typical eyes", "Protanopia", "Deuteranopia", "Tritanopia"};

/// A file name from a theme's name: "Retro Laboratory" -> "retro-laboratory".
std::string slugOf(std::string_view name) {
    std::string out;
    for (const char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0) {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        } else if (!out.empty() && out.back() != '-') {
            out.push_back('-');
        }
    }
    while (!out.empty() && out.back() == '-') {
        out.pop_back();
    }
    return out.empty() ? std::string("theme") : out;
}

} // namespace

namespace {

constexpr std::size_t kSystems = static_cast<std::size_t>(visual::System::Count);

/// The explorer's window contents. Every control edits the model, and every change the model makes
/// comes back through refresh(): the card, every control's value, the readability figures and the
/// status line. Keel's own widgets in Keel's dark theme draw it; only the card takes the theme.
class View {
public:
    View(Scene& scene, Model& model, std::filesystem::path saveDirectory)
        : scene_(scene), model_(model), saveDirectory_(std::move(saveDirectory)) {
        scene_.setSize(kExplorer);
        scene_.setTheme(chromeTheme());
        buildTopBar();
        cardHost_ = &scene_.root().emplace<Element>();
        place(*cardHost_, {420.0f, 48.0f, kCard.width, kCard.height});
        cardHost_->setClipsChildren(true); // a system's scenery glows past the card's edge

        origin_ = &scene_.root().emplace<Label>(std::string(), theme::kFontLabel);
        place(*origin_, {420.0f, 476.0f, kCard.width, 20.0f});
        note_ = &scene_.root().emplace<Label>(std::string(), theme::kFontSmall, theme::kColorTextMuted);
        place(*note_, {420.0f, 500.0f, kCard.width, 18.0f});
        pages_ = &scene_.root().emplace<Tabs>();
        place(*pages_, {12.0f, 48.0f, 396.0f, 534.0f});
        buildParts(pages_->addTab("Parts"));
        buildColours(pages_->addTab("Colours"));
        buildShape(pages_->addTab("Shape and light"));
        buildType(pages_->addTab("Type"));
        buildReadability();
        status_ = &scene_.root().emplace<Label>(std::string(), theme::kFontSmall, theme::kColorTextMuted);
        place(*status_, {12.0f, 596.0f, 1216.0f, 20.0f});
        scene_.setShortcutHandler([this](const KeyEvent& event) { return shortcut(event); });
        model_.setListener([this] { refresh(); });
        choose(theme::kColorAccent);
        refresh();
    }
    View(const View&) = delete;
    View& operator=(const View&) = delete;
    ~View() { model_.setListener({}); }

    // ---- what --explore-check drives -----------------------------------------------------------
    Dropdown* start = nullptr;
    TextField* seed = nullptr;
    Button* nextConcept = nullptr;
    Button* undo = nullptr;
    Button* redo = nullptr;
    Button* open = nullptr;
    Button* saveWhole = nullptr;
    Button* saveChanges = nullptr;
    Button* copyCode = nullptr;
    Tabs* pages() noexcept { return pages_; }
    Dropdown* lookChoice() noexcept { return lookChoice_; }
    Dropdown* partChoice(ThemeKey token) noexcept {
        for (const auto& [part, dropdown] : parts_) {
            if (part->token == token) {
                return dropdown;
            }
        }
        return nullptr;
    }
    ColourRow* colourRow(ThemeKey key) noexcept {
        for (ColourRow* r : rows_) {
            if (r->key() == key) {
                return r;
            }
        }
        return nullptr;
    }
    TextField* hex() noexcept { return hex_; }
    Slider* lightness() noexcept { return lightness_.slider; }
    Slider* metric(ThemeKey key) noexcept {
        for (const MetricEditor& m : metrics_) {
            if (m.key == key) {
                return m.slider.slider;
            }
        }
        return nullptr;
    }
    Slider* fontSize(std::size_t role) noexcept { return fonts_[role].size.slider; }
    Toggle* fontCapitals(std::size_t role) noexcept { return fonts_[role].capitals; }
    Dropdown* rule() noexcept { return rule_; }
    Button* makeReadable() noexcept { return makeReadable_; }
    Toggle* highContrast() noexcept { return highContrast_; }
    Dropdown* vision() noexcept { return vision_; }
    Element* cardHost() noexcept { return cardHost_; }
    Label* lookNote() noexcept { return lookNote_; }
    Label* figureOf(std::size_t pair) noexcept { return figures_[pair]; }
    Label* status() noexcept { return status_; }
    Element* cardRoot() noexcept { return card_.root; }
    const std::filesystem::path& lastSaved() const noexcept { return lastSaved_; }

    /// Opens a theme file onto the theme being edited and follows it from then on (poll()).
    void openFile(const std::filesystem::path& file) {
        std::string error;
        const auto bytes = base::readFile(nrt_, base::utf8FromPath(file).c_str());
        if (!bytes.ok()) {
            status_->setText("Could not read " + base::utf8FromPath(file));
            return;
        }
        const std::string_view json(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size());
        if (!model_.open(json, base::utf8FromPath(file.filename()), error)) {
            status_->setText("Not theme JSON, nothing changed: " + base::utf8FromPath(file) + " (" + error + ")");
            return;
        }
        watched_ = file;
        std::error_code ec;
        watchedTime_ = std::filesystem::last_write_time(file, ec);
    }
    /// Reads the followed file again when it has been saved since: a theme edited by hand shows on
    /// the card as soon as it is saved, as one step.
    void poll() {
        if (watched_.empty()) {
            return;
        }
        std::error_code ec;
        const auto time = std::filesystem::last_write_time(watched_, ec);
        if (!ec && time != watchedTime_) {
            watchedTime_ = time;
            const std::filesystem::path file = watched_;
            openFile(file);
        }
    }
    /// Writes the whole theme, or only its changes, to `file`; false when it could not.
    bool save(const std::filesystem::path& file, bool changesOnly) {
        const std::string text = changesOnly ? model_.changesJson() : model_.wholeJson();
        const base::Status written = base::writeFile(nrt_, base::utf8FromPath(file).c_str(),
                                                     std::as_bytes(std::span<const char>(text.data(), text.size())));
        if (!written.ok()) {
            status_->setText("Could not write " + base::utf8FromPath(file));
            return false;
        }
        lastSaved_ = file;
        const Origin& o = model_.origin();
        status_->setText(changesOnly ? "Saved " + std::to_string(model_.changes()) + " changes from " + o.name + " to " + base::utf8FromPath(file) +
                                           ": merge them onto " + o.name + " with Theme::mergeJson"
                                     : "Saved the theme to " + base::utf8FromPath(file));
        return true;
    }

private:
    struct MetricEditor {
        ThemeKey key;
        std::string label;
        float fallback;
        ValueSlider slider;
    };
    struct FontEditor {
        ThemeKey key;
        std::string label;
        ValueSlider size;
        ValueSlider weight;
        ValueSlider tracking;
        ValueSlider glow;
        Toggle* capitals = nullptr;
    };

    Button* button(Element& parent, std::string_view text, Rect at, std::string_view tooltip, Callback click) {
        Button& b = parent.emplace<Button>(std::string(text));
        place(b, at);
        b.setTooltip(std::string(tooltip));
        b.setOnClick(std::move(click));
        return &b;
    }
    void header(Element& list, std::string_view text) {
        Element& r = row(list, 26.0f);
        Label& l = r.emplace<Label>(std::string(text), theme::kFontSmall, theme::kColorTextMuted);
        place(l, {4.0f, 8.0f, 380.0f, 16.0f});
    }
    [[nodiscard]] std::uint32_t seedValue() const {
        const std::string& text = seed->text();
        std::uint32_t value = 0;
        for (const char c : text) {
            if (c < '0' || c > '9') {
                break;
            }
            value = value * 10u + static_cast<std::uint32_t>(c - '0');
            if (value > 1000000u) {
                break;
            }
        }
        return value == 0 ? 1u : value;
    }
    void gestures(Slider& slider) {
        slider.setOnGestureBegin([this] { model_.beginGesture(); });
        slider.setOnGestureEnd([this] { model_.endGesture(); });
    }

    void buildTopBar() {
        Element& root = scene_.root();
        Label& startName = root.emplace<Label>("Start from");
        place(startName, {12.0f, 12.0f, 70.0f, 20.0f});
        std::vector<std::string> starts;
        for (std::size_t i = 0; i < kSystems; ++i) {
            starts.emplace_back(visual::systemName(static_cast<visual::System>(i)));
        }
        starts.emplace_back("Generated concept");
        start = &root.emplace<Dropdown>(std::move(starts), 1);
        start->setAccessibleName("Start from");
        start->setTooltip("Start again from one of the eighteen systems, or from a generated concept. One step: Undo goes back");
        place(*start, {84.0f, 8.0f, 196.0f, 28.0f});
        start->setOnChange([this](std::size_t i) {
            if (i < kSystems) {
                model_.startFrom(static_cast<visual::System>(i));
            } else {
                model_.startFromConcept(seedValue());
            }
        });
        Label& seedName = root.emplace<Label>("Seed");
        place(seedName, {290.0f, 12.0f, 34.0f, 20.0f});
        seed = &root.emplace<TextField>("1");
        seed->setPlaceholder("Seed");
        seed->setTooltip("A generated concept's seed: the same seed always gives the same concept. Enter starts from it");
        place(*seed, {326.0f, 8.0f, 64.0f, 28.0f});
        seed->setOnSubmit([this](std::string_view) { model_.startFromConcept(seedValue()); });
        nextConcept = button(root, "Next concept", {396.0f, 8.0f, 110.0f, 28.0f}, "Start from the concept of the next seed", [this] {
            seed->setText(std::to_string(seedValue() + 1u));
            model_.startFromConcept(seedValue());
        });
        undo = button(root, "Undo", {520.0f, 8.0f, 64.0f, 28.0f}, "Undo the last change (Ctrl+Z)", [this] { static_cast<void>(model_.undo()); });
        redo = button(root, "Redo", {590.0f, 8.0f, 64.0f, 28.0f}, "Redo it (Ctrl+Y)", [this] { static_cast<void>(model_.redo()); });
        open = button(root, "Open…", {668.0f, 8.0f, 80.0f, 28.0f},
                      "Merge a theme JSON file onto the theme, and follow the file whenever it is saved", [this] { chooseOpen(); });
        saveWhole = button(root, "Save theme…", {754.0f, 8.0f, 112.0f, 28.0f}, "Save the whole theme as theme JSON, which Theme::mergeJson reads",
                           [this] { chooseSave(false); });
        saveChanges = button(root, "Save changes…", {872.0f, 8.0f, 126.0f, 28.0f},
                             "Save only what changed from where it started, to merge onto that system", [this] { chooseSave(true); });
        copyCode = button(root, "Copy code", {1004.0f, 8.0f, 100.0f, 28.0f},
                          "Copy C++ that builds this theme: the system it started from, and the changes merged onto it", [this] {
                              scene_.setClipboardText(model_.code());
                              status_->setText("Copied the code: " + model_.origin().name + " and " + std::to_string(model_.changes()) + " changes");
                          });
    }

    void buildParts(Element& page) {
        ScrollView& view = page.emplace<ScrollView>();
        view.layoutStyle().height = 492.0f;
        Element& list = view.content();
        Element& first = row(list);
        Label& lookName = first.emplace<Label>("Look");
        place(lookName, {4.0f, 5.0f, kLabelWidth, 20.0f});
        lookChoice_ = &first.emplace<Dropdown>(std::vector<std::string>{"Keel's parametric look", "None: Keel's own widgets"}, 0);
        lookChoice_->setAccessibleName("Look");
        lookChoice_->setTooltip("look.all: the parametric look draws every control from the parts below; with none, each draws itself");
        place(*lookChoice_, {kControlX, 2.0f, 240.0f, 26.0f});
        lookChoice_->setOnChange([this](std::size_t i) {
            model_.setPart(look::kAll, i == 0 ? look::kParametric : std::string_view(), i == 0 ? "The parametric look" : "No look: Keel's own widgets");
        });
        for (const look::PartVocabulary& part : look::partVocabulary()) {
            Element& r = row(list);
            Label& name = r.emplace<Label>(std::string(part.label));
            place(name, {4.0f, 5.0f, kLabelWidth, 20.0f});
            Dropdown& choice = r.emplace<Dropdown>(std::vector<std::string>(part.choices.begin(), part.choices.end()), 0);
            choice.setAccessibleName(std::string(part.label));
            choice.setTooltip("The theme token " + std::string(part.name) + "; the first choice is the look's default");
            place(choice, {kControlX, 2.0f, 240.0f, 26.0f});
            const look::PartVocabulary* p = &part;
            choice.setOnChange([this, p](std::size_t i) {
                model_.setPart(p->token, p->choices[i], std::string(p->label) + ": " + std::string(p->choices[i]));
            });
            parts_.emplace_back(p, &choice);
        }
    }

    /// One channel of the colour editor: hue in degrees, the rest in percent.
    ValueSlider channel(Element& parent, std::string_view label, float y, float maximum) {
        Label& name = parent.emplace<Label>(std::string(label), theme::kFontSmall);
        place(name, {4.0f, y + 2.0f, 70.0f, 18.0f});
        ValueSlider s;
        s.maximum = maximum;
        s.slider = &parent.emplace<Slider>();
        s.slider->setTitle(label);
        place(*s.slider, {78.0f, y, 248.0f, 22.0f});
        RangeControl::PlainRange range;
        range.maximum = maximum;
        range.toPlain = [s](float n) { return s.valueOf(n); };
        range.toNormalized = [s](float v) { return s.normalizedOf(v); };
        s.slider->setPlainRange(std::move(range));
        s.slider->setFormatter([s](float n) { return figure(s.valueOf(n), true); });
        s.value = &parent.emplace<Label>(std::string(), theme::kFontSmall, theme::kColorTextMuted);
        s.value->setAlign(TextAlign::End);
        place(*s.value, {330.0f, y + 2.0f, 50.0f, 18.0f});
        gestures(*s.slider);
        s.slider->setOnChange([this](float) { editFromChannels(); });
        return s;
    }

    void buildColours(Element& page) {
        Element& editor = page.emplace<Element>();
        editor.layoutStyle().height = 162.0f;
        editor.layoutStyle().shrink = 0.0f;
        swatch_ = &editor.emplace<Swatch>();
        place(*swatch_, {4.0f, 6.0f, 58.0f, 52.0f});
        colourName_ = &editor.emplace<Label>(std::string(), theme::kFontLabel);
        place(*colourName_, {72.0f, 4.0f, 310.0f, 20.0f});
        hex_ = &editor.emplace<TextField>();
        hex_->setPlaceholder("#rrggbb or #rrggbbaa");
        hex_->setTooltip("Type a colour: it takes effect as soon as it is whole");
        place(*hex_, {72.0f, 28.0f, 130.0f, 26.0f});
        hex_->setOnChange([this](std::string_view text) {
            if (const std::optional<Color> c = parseHex(text)) {
                applyColour(*c, true);
            }
        });
        hex_->setOnSubmit([this](std::string_view text) {
            if (const std::optional<Color> c = parseHex(text)) {
                applyColour(*c, true);
            } else {
                status_->setText("Not a colour: \"" + std::string(text) + "\". Write #rrggbb or #rrggbbaa");
            }
        });
        follows_ = &editor.emplace<Label>(std::string(), theme::kFontSmall, theme::kColorTextMuted);
        place(*follows_, {208.0f, 33.0f, 176.0f, 18.0f});
        hue_ = channel(editor, "Hue", 66.0f, 360.0f);
        saturation_ = channel(editor, "Saturation", 90.0f, 100.0f);
        lightness_ = channel(editor, "Lightness", 114.0f, 100.0f);
        alpha_ = channel(editor, "Opacity", 138.0f, 100.0f);
        ScrollView& view = page.emplace<ScrollView>();
        view.layoutStyle().height = 330.0f;
        Element& list = view.content();
        header(list, "Keel's colours");
        for (const ColourToken& c : kFrameworkColours) {
            addColourRow(list, c.key, c.label);
        }
        header(list, "The look's inks: each follows another colour until it is set");
        for (const look::InkVocabulary& ink : look::inkVocabulary()) {
            addColourRow(list, ink.token, ink.label);
        }
    }
    void addColourRow(Element& list, ThemeKey key, std::string_view label) {
        ColourRow& r = list.emplace<ColourRow>(std::string(label), key);
        r.setOnClick([this, key] { choose(key); });
        rows_.push_back(&r);
        labels_.emplace_back(key, std::string(label));
    }

    void buildShape(Element& page) {
        ScrollView& view = page.emplace<ScrollView>();
        view.layoutStyle().height = 492.0f;
        Element& list = view.content();
        header(list, "The look's proportions, light and material (* the look's own default)");
        for (const look::MetricVocabulary& m : look::metricVocabulary()) {
            addMetric(list, m.token, m.label, m.minimum, m.maximum, m.fallback, m.whole);
        }
        header(list, "Keel's own");
        for (const MetricToken& m : kFrameworkMetrics) {
            addMetric(list, m.key, m.label, m.minimum, m.maximum, m.fallback, false);
        }
    }
    void addMetric(Element& list, ThemeKey key, std::string_view label, float minimum, float maximum, float fallback, bool whole) {
        MetricEditor m{key, std::string(label), fallback, sliderRow(list, label, minimum, maximum, whole)};
        gestures(*m.slider.slider);
        const std::size_t index = metrics_.size();
        m.slider.slider->setOnChange([this, index](float n) {
            const MetricEditor& e = metrics_[index];
            const float v = e.slider.valueOf(n);
            model_.setMetric(e.key, v, e.label + " " + figure(v, e.slider.whole));
        });
        metrics_.push_back(std::move(m));
    }

    void buildType(Element& page) {
        ScrollView& view = page.emplace<ScrollView>();
        view.layoutStyle().height = 492.0f;
        Element& list = view.content();
        for (const FontRole& role : kFontRoles) {
            header(list, std::string(role.label) + " type");
            FontEditor f{role.key, std::string(role.label), sliderRow(list, "Size", 6.0f, 48.0f, false),
                         sliderRow(list, "Weight", 100.0f, 900.0f, false), sliderRow(list, "Tracking (em)", -0.1f, 0.4f, false),
                         sliderRow(list, "Glow", 0.0f, 12.0f, false), nullptr};
            f.weight.slider->setSteps(9);
            Element& r = row(list);
            f.capitals = &r.emplace<Toggle>("Capitals", false);
            place(*f.capitals, {4.0f, 2.0f, 200.0f, 26.0f});
            const std::size_t index = fonts_.size();
            // Each control changes its own field and leaves the others exactly as they are.
            const std::array<std::pair<ValueSlider*, float ThemeFont::*>, 4> fields{
                {{&f.size, &ThemeFont::sizePx}, {&f.weight, &ThemeFont::weight}, {&f.tracking, &ThemeFont::tracking}, {&f.glow, &ThemeFont::glow}}};
            for (const auto& [s, field] : fields) {
                gestures(*s->slider);
                const ValueSlider mapping = *s;
                s->slider->setOnChange([this, index, mapping, field = field](float n) {
                    ThemeFont font = model_.theme().font(fonts_[index].key);
                    font.*field = mapping.valueOf(n);
                    model_.setFont(fonts_[index].key, font, fonts_[index].label + " type");
                });
            }
            f.capitals->setOnChange([this, index](bool on) {
                ThemeFont font = model_.theme().font(fonts_[index].key);
                font.upper = on;
                model_.setFont(fonts_[index].key, font, fonts_[index].label + (on ? " type in capitals" : " type as written"));
            });
            fonts_.push_back(std::move(f));
        }
    }

    void buildReadability() {
        Element& root = scene_.root();
        Panel& panel = root.emplace<Panel>();
        place(panel, {952.0f, 48.0f, 276.0f, 534.0f});
        Label& title = panel.emplace<Label>("Readability", theme::kFontTitle);
        place(title, {12.0f, 8.0f, 250.0f, 24.0f});
        Label& against = panel.emplace<Label>("Measured against", theme::kFontSmall, theme::kColorTextMuted);
        place(against, {12.0f, 40.0f, 110.0f, 18.0f});
        rule_ = &panel.emplace<Dropdown>(std::vector<std::string>(kRuleNames.begin(), kRuleNames.end()), 0);
        rule_->setAccessibleName("Readability rule");
        rule_->setTooltip("WCAG AA: 4.5:1 for words, 3:1 for what shows a state. Keel's generator: 7:1 for text. High contrast: 7:1 for every word");
        place(*rule_, {124.0f, 36.0f, 140.0f, 26.0f});
        rule_->setOnChange([this](std::size_t i) { model_.setRule(static_cast<Rule>(i)); });
        // Twenty figures at seventeen dips each, then what to do about them.
        for (std::size_t i = 0; i < kPairRows.size(); ++i) {
            const float y = 68.0f + static_cast<float>(i) * 17.0f;
            Label& name = panel.emplace<Label>(std::string(kPairRows[i].label), theme::kFontSmall);
            place(name, {12.0f, y, 136.0f, 17.0f});
            figures_[i] = &panel.emplace<Label>(std::string(), theme::kFontSmall);
            figures_[i]->setAlign(TextAlign::End);
            place(*figures_[i], {132.0f, y, 132.0f, 17.0f});
        }
        lookNote_ = &panel.emplace<Label>(std::string(), theme::kFontSmall, theme::kColorTextMuted);
        place(*lookNote_, {12.0f, 412.0f, 252.0f, 18.0f});
        makeReadable_ = button(panel, "Make readable", {12.0f, 432.0f, 252.0f, 28.0f},
                               "Move each colour that falls short, for every kind of eyes, toward white or black, no further than it must "
                               "(visual::readable)",
                               [this] { model_.makeReadable(); });
        highContrast_ = &panel.emplace<Toggle>("Show it high-contrast", false);
        highContrast_->setTooltip("Show the theme as visual::highContrast makes it: 7:1 for every word, nothing that cannot be read flat");
        place(*highContrast_, {12.0f, 466.0f, 252.0f, 26.0f});
        highContrast_->setOnChange([this](bool on) { model_.setHighContrast(on); });
        Label& seen = panel.emplace<Label>("Seen as", theme::kFontSmall, theme::kColorTextMuted);
        place(seen, {12.0f, 504.0f, 110.0f, 18.0f});
        vision_ = &panel.emplace<Dropdown>(std::vector<std::string>(kVisionNames.begin(), kVisionNames.end()), 0);
        vision_->setAccessibleName("Seen as");
        vision_->setTooltip("Show the card as someone with protanopia, deuteranopia or tritanopia sees it. The figures stay the rule's: "
                            "the least any kind of eyes sees");
        place(*vision_, {124.0f, 500.0f, 140.0f, 26.0f});
        vision_->setOnChange([this](std::size_t i) { model_.setVision(static_cast<ColorVision>(i)); });
    }

    // ---- colours ----------------------------------------------------------------------------------
    [[nodiscard]] bool isInk(ThemeKey key) const {
        const auto inks = look::inkVocabulary();
        return std::any_of(inks.begin(), inks.end(), [key](const look::InkVocabulary& i) { return i.token == key; });
    }
    [[nodiscard]] const std::string& labelOf(ThemeKey key) const {
        static const std::string none;
        for (const auto& [k, label] : labels_) {
            if (k == key) {
                return label;
            }
        }
        return none;
    }
    /// What the card draws `key` in: an ink's own colour or what it follows; a colour the theme
    /// does not set shows as clear.
    [[nodiscard]] Color colourOf(ThemeKey key) const {
        const Theme& t = model_.theme();
        if (isInk(key)) {
            return look::effectiveInk(t, key);
        }
        return t.has(key) ? t.color(key) : Color::transparent();
    }
    void choose(ThemeKey key) {
        chosen_ = key;
        for (ColourRow* r : rows_) {
            r->setChosen(r->key() == key);
        }
        editedRgba_.reset(); // the editor takes the chosen colour as it is
        if (status_ != nullptr) {
            refresh();
        }
    }
    void editFromChannels() {
        editHsl_ = {hue_.valueOf(hue_.slider->value()), saturation_.valueOf(saturation_.slider->value()) / 100.0f,
                    lightness_.valueOf(lightness_.slider->value()) / 100.0f};
        editAlpha_ = alpha_.valueOf(alpha_.slider->value()) / 100.0f;
        applyColour(fromHsl(editHsl_, editAlpha_), false);
    }
    void applyColour(Color colour, bool typed) {
        if (typed) {
            editHsl_ = toHsl(colour);
            editAlpha_ = colour.a;
        }
        editedRgba_ = colour.toRgba8();
        model_.setColor(chosen_, colour, labelOf(chosen_) + " " + hexOf(colour));
    }

    // ---- files ------------------------------------------------------------------------------------
    void chooseOpen() {
        if (!scene_.fileDialogsAvailable()) {
            status_->setText("No file dialog here: pass --theme <file.json> to open one");
            return;
        }
        FileDialogRequest request;
        request.kind = FileDialogKind::OpenFile;
        request.title = "Open a theme";
        request.filters = {{"Theme JSON", {"json"}}, {"Every file", {}}};
        static_cast<void>(scene_.chooseFiles(*open, request, [this](const FileDialogResult& result) {
            if (!result.cancelled()) {
                openFile(base::pathFromUtf8(result.path()));
            }
        }));
    }
    void chooseSave(bool changesOnly) {
        const std::string name = slugOf(model_.origin().name) + (changesOnly ? "-changes.json" : ".json");
        if (!scene_.fileDialogsAvailable()) {
            static_cast<void>(save(saveDirectory_ / base::pathFromUtf8(name), changesOnly));
            return;
        }
        FileDialogRequest request;
        request.kind = FileDialogKind::SaveFile;
        request.title = changesOnly ? "Save the changes" : "Save the theme";
        request.suggestedName = name;
        request.filters = {{"Theme JSON", {"json"}}};
        request.defaultExtension = "json";
        static_cast<void>(scene_.chooseFiles(changesOnly ? *saveChanges : *saveWhole, request, [this, changesOnly](const FileDialogResult& result) {
            if (!result.cancelled()) {
                static_cast<void>(save(base::pathFromUtf8(result.path()), changesOnly));
            }
        }));
    }

    bool shortcut(const KeyEvent& event) {
        if (event.kind != KeyKind::Down || !(event.modifiers.control || event.modifiers.command)) {
            return false;
        }
        if (event.key == Key::Z) {
            return event.modifiers.shift ? model_.redo() : model_.undo();
        }
        if (event.key == Key::Y && !event.modifiers.shift) {
            return model_.redo();
        }
        return false;
    }

    // ---- from the model to the controls -----------------------------------------------------------
    void refresh() {
        const Theme& t = model_.theme();
        const Origin& o = model_.origin();
        // The card: built again when the origin's scenery or title changed, restyled every time.
        const std::string cardKey = o.name + "|" + std::to_string(o.seed);
        if (card_.root == nullptr || cardKey != cardKey_) {
            if (card_.root != nullptr) {
                cardHost_->remove(*card_.root);
            }
            CardSpec spec;
            spec.title = o.name;
            spec.note = o.system.has_value() ? "same controls, same values, another world" : "a generated concept";
            spec.theme = &model_.shown();
            spec.system = o.system;
            card_ = card(*cardHost_, spec, {0.0f, 0.0f});
            cardKey_ = cardKey;
        }
        card_.root->setThemeOverride(model_.shown());
        const ColorVision eyes = model_.vision();
        cardHost_->setLayerEffect(eyes == ColorVision::Typical ? LayerEffect{} : LayerEffect::colorVision(eyes));
        std::string seenAs;
        if (eyes != ColorVision::Typical) {
            seenAs = ", as seen with " + std::string(colorVisionName(eyes));
        }
        origin_->setText("From " + o.name + (o.system.has_value() ? std::string() : " (seed " + std::to_string(o.seed) + ")") + ":  " +
                         std::to_string(model_.changes()) + (model_.changes() == 1 ? " change" : " changes") +
                         (model_.highContrast() ? ", shown high-contrast" : "") + seenAs);
        note_->setText(o.note);
        start->setSelected(o.system.has_value() ? static_cast<std::size_t>(*o.system) : kSystems);
        if (!o.system.has_value() && !seed->focused()) {
            seed->setText(std::to_string(o.seed));
        }
        undo->setEnabled(model_.canUndo());
        redo->setEnabled(model_.canRedo());

        lookChoice_->setSelected(t.name(look::kAll).empty() ? 1u : 0u);
        for (const auto& [part, dropdown] : parts_) {
            const std::string_view name = t.name(part->token);
            std::size_t index = 0;
            for (std::size_t i = 0; i < part->choices.size(); ++i) {
                if (part->choices[i] == name) {
                    index = i;
                }
            }
            dropdown->setSelected(index);
        }

        for (ColourRow* r : rows_) {
            const Color c = colourOf(r->key());
            const bool followed = isInk(r->key()) && !t.has(r->key());
            const bool unset = !isInk(r->key()) && !t.has(r->key());
            r->show(c, unset ? std::string("not set") : followed ? "follows, " + hexOf(c) : hexOf(c));
        }
        const Color current = colourOf(chosen_);
        if (!editedRgba_.has_value() || *editedRgba_ != current.toRgba8()) {
            editHsl_ = toHsl(current);
            editAlpha_ = current.a;
            editedRgba_ = current.toRgba8();
            if (!hex_->focused()) {
                hex_->setText(hexOf(current));
            }
        }
        colourName_->setText(labelOf(chosen_));
        swatch_->setColour(current);
        if (isInk(chosen_)) {
            const auto inks = look::inkVocabulary();
            const auto ink = std::find_if(inks.begin(), inks.end(), [this](const look::InkVocabulary& i) { return i.token == chosen_; });
            follows_->setText(t.has(chosen_) ? std::string("set in the theme") : "follows " + labelOf(ink->fallsBackTo));
        } else {
            follows_->setText(t.has(chosen_) ? std::string() : std::string("not set in this theme"));
        }
        const std::array<std::pair<ValueSlider*, float>, 4> channels{
            {{&hue_, editHsl_.h}, {&saturation_, editHsl_.s * 100.0f}, {&lightness_, editHsl_.l * 100.0f}, {&alpha_, editAlpha_ * 100.0f}}};
        for (const auto& [s, v] : channels) {
            s->slider->setValue(s->normalizedOf(v));
            s->value->setText(figure(v, true));
        }

        for (MetricEditor& m : metrics_) {
            const float v = t.metric(m.key, m.fallback);
            m.slider.slider->setValue(m.slider.normalizedOf(v));
            m.slider.value->setText(t.has(m.key) ? figure(v, m.slider.whole) : figure(v, m.slider.whole) + "*");
        }
        for (FontEditor& f : fonts_) {
            const ThemeFont& font = t.font(f.key);
            const std::array<std::pair<ValueSlider*, float>, 4> values{
                {{&f.size, font.sizePx}, {&f.weight, font.weight}, {&f.tracking, font.tracking}, {&f.glow, font.glow}}};
            for (const auto& [s, v] : values) {
                s->slider->setValue(s->normalizedOf(v));
                s->value->setText(figure(v, s == &f.weight));
            }
            f.capitals->setChecked(font.upper);
        }

        const visual::ReadabilityRule need = ruleFor(model_.rule());
        const visual::LookContrast& c = model_.contrast();
        for (std::size_t i = 0; i < kPairRows.size(); ++i) {
            const double measured = c.*kPairRows[i].pair;
            const double wanted = need.*kPairRows[i].needs;
            const bool shown = kPairRows[i].pair != &visual::LookContrast::indicator || c.pointer;
            char text[64];
            if (!shown) {
                std::snprintf(text, sizeof(text), "no pointer");
            } else if (kPairRows[i].difference) {
                std::snprintf(text, sizeof(text), measured >= wanted ? "%.1f apart" : "%.1f apart, short of %.0f", measured, wanted);
            } else {
                std::snprintf(text, sizeof(text), measured >= wanted ? "%.1f : 1" : "%.1f : 1, short of %.1f", measured, wanted);
            }
            figures_[i]->setText(text);
            figures_[i]->setColor(shown && measured < wanted ? kShortInk : theme::kColorText);
        }
        // Which eyes fall short, when typical ones do not: the figures are the least any eyes see.
        std::string forWhom;
        for (const ColorVision v : model_.shortFor()) {
            if (v == ColorVision::Typical) {
                forWhom.clear();
                break;
            }
            forWhom += (forWhom.empty() ? " for " : " and ") + std::string(colorVisionName(v));
        }
        lookNote_->setText(!model_.looked()                ? "No look named: Keel's own widgets draw the card"
                           : !c.showsValue                  ? "A knob shows no value: no pointer, no lit scale"
                           : model_.meets()                 ? "Every pair meets the rule, for every kind of eyes"
                                                            : "Short of the rule" + forWhom + ": figures in red");
        rule_->setSelected(static_cast<std::size_t>(model_.rule()));
        makeReadable_->setEnabled(!model_.meets());
        highContrast_->setChecked(model_.highContrast());
        vision_->setSelected(static_cast<std::size_t>(eyes));
        status_->setText(model_.last().empty() ? std::string("Change any part, colour, proportion or type role: the card follows at once")
                                                : model_.last());
    }

    Scene& scene_;
    Model& model_;
    std::filesystem::path saveDirectory_;
    base::NonRealtime nrt_; ///< the explorer's file I/O runs on the UI thread
    Element* cardHost_ = nullptr;
    CardParts card_;
    std::string cardKey_;
    Label* origin_ = nullptr;
    Label* note_ = nullptr;
    Tabs* pages_ = nullptr;
    Dropdown* lookChoice_ = nullptr;
    std::vector<std::pair<const look::PartVocabulary*, Dropdown*>> parts_;
    std::vector<ColourRow*> rows_;
    std::vector<std::pair<ThemeKey, std::string>> labels_;
    ThemeKey chosen_ = theme::kColorAccent;
    Swatch* swatch_ = nullptr;
    Label* colourName_ = nullptr;
    TextField* hex_ = nullptr;
    Label* follows_ = nullptr;
    ValueSlider hue_;
    ValueSlider saturation_;
    ValueSlider lightness_;
    ValueSlider alpha_;
    Hsl editHsl_;
    float editAlpha_ = 1.0f;
    std::optional<std::uint32_t> editedRgba_; ///< the colour the editor last set: its hue survives grey
    std::vector<MetricEditor> metrics_;
    std::vector<FontEditor> fonts_;
    Dropdown* rule_ = nullptr;
    std::array<Label*, kPairRows.size()> figures_{};
    Label* lookNote_ = nullptr;
    Button* makeReadable_ = nullptr;
    Toggle* highContrast_ = nullptr;
    Dropdown* vision_ = nullptr;
    Label* status_ = nullptr;
    std::filesystem::path watched_;
    std::filesystem::file_time_type watchedTime_{};
    std::filesystem::path lastSaved_;
};

} // namespace

int explore(std::optional<visual::System> system, const std::filesystem::path& file) {
    base::NonRealtime nrt;
    platform::prepareThread();
    auto fonts = text::FontLibrary::create(nrt);
    auto renderer = gpu::Renderer::create(nrt, {});
    if (!fonts.ok() || !renderer.ok()) {
        std::fprintf(stderr, "no fonts or no renderer\n");
        return 1;
    }
    renderer.value()->setGlyphRasterizer(&fonts.value()->rasterizer());
    Scene scene;
    scene.setFonts(fonts.value().get());
    Model model(system.value_or(visual::System::Studio));
    std::error_code error;
    View view(scene, model, std::filesystem::current_path(error));
    if (!file.empty()) {
        view.openFile(file);
    }
    platform::WindowOptions options;
    options.title = "Keel theme explorer";
    options.size = kExplorer;
    options.contentSize = kExplorer;
    options.resizable = false;
    options.tickIntervalMs = 250;
    auto window = platform::Window::create(nrt, options, scene, *renderer.value());
    if (!window.ok()) {
        std::fprintf(stderr, "no window\n");
        return 1;
    }
    // A theme file opened in the explorer is followed: saved from an editor, it shows at once.
    struct Follower final : platform::WindowListener {
        View* view = nullptr;
        void onTick(platform::Window&) override { view->poll(); }
    } follower;
    follower.view = &view;
    window.value()->setListener(&follower);
    platform::runUntilClosed(*window.value());
    return 0;
}

namespace {

bool renderPng(Scene& scene, text::FontLibrary& fonts, const std::filesystem::path& path, float scale) {
    base::NonRealtime nrt;
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(nrt, options);
    if (!renderer.ok()) {
        return false;
    }
    renderer.value()->setGlyphRasterizer(&fonts.rasterizer());
    DisplayList list;
    static_cast<void>(scene.paint(list));
    auto target = renderer.value()->createOffscreenTarget(static_cast<std::uint32_t>(scene.size().width * scale),
                                                          static_cast<std::uint32_t>(scene.size().height * scale));
    if (!target.ok()) {
        return false;
    }
    gpu::RenderParams params;
    params.scale = scale;
    params.clearColor = scene.theme().color(theme::kColorBackground);
    if (!renderer.value()->render(list, *target.value(), params).ok()) {
        return false;
    }
    auto pixels = renderer.value()->readback(*target.value());
    return pixels.ok() && image::savePng(nrt, base::utf8FromPath(path).c_str(), pixels.value()).ok();
}

std::string readText(const std::filesystem::path& path) {
    base::NonRealtime nrt;
    const auto bytes = base::readFile(nrt, base::utf8FromPath(path).c_str());
    return bytes.ok() ? std::string(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()) : std::string();
}

bool writeText(const std::filesystem::path& path, std::string_view text) {
    base::NonRealtime nrt;
    return base::writeFile(nrt, base::utf8FromPath(path).c_str(), std::as_bytes(std::span<const char>(text.data(), text.size()))).ok();
}

SemanticRequest selectItem(std::size_t item) {
    SemanticRequest r;
    r.action = SemanticAction::Select;
    r.item = static_cast<std::uint32_t>(item);
    return r;
}

SemanticRequest setValue(float value) {
    SemanticRequest r;
    r.action = SemanticAction::SetValue;
    r.value = value;
    return r;
}

SemanticRequest setText(std::string_view text) {
    SemanticRequest r;
    r.action = SemanticAction::SetText;
    r.text = text;
    return r;
}

SemanticRequest act(SemanticAction action) {
    SemanticRequest r;
    r.action = action;
    return r;
}

std::size_t choiceIndex(ThemeKey token, std::string_view choice) {
    for (const look::PartVocabulary& part : look::partVocabulary()) {
        if (part.token == token) {
            for (std::size_t i = 0; i < part.choices.size(); ++i) {
                if (part.choices[i] == choice) {
                    return i;
                }
            }
        }
    }
    return 0;
}

} // namespace

int exploreCheck(const std::filesystem::path& directory) {
    base::NonRealtime nrt;
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    auto fonts = text::FontLibrary::create(nrt);
    if (!fonts.ok()) {
        std::fprintf(stderr, "no fonts\n");
        return 2;
    }
    Scene scene;
    scene.setFonts(fonts.value().get());
    Model model;
    View view(scene, model, directory);
    int failures = 0;
    const auto check = [&](bool ok, const std::string& step) {
        std::printf("%s  %s\n", ok ? "ok  " : "FAIL", step.c_str());
        if (!ok) {
            ++failures;
        }
    };
    const auto cardTheme = [&]() -> const Theme& { return view.cardRoot()->theme(); };
    const auto rgba = [](Color c) { return c.toRgba8(); };
    // A render waits for what animates (a switch's thumb) to arrive, as a window would show it.
    double now = 0.0;
    const auto render = [&](const char* name) {
        now += 5.0;
        static_cast<void>(scene.frame(now));
        return renderPng(scene, *fonts.value(), directory / name, 1.0f);
    };
    check(render("explorer-start.png"), "the explorer renders, started from Bright Studio");
    constexpr std::array<const char*, 4> kPageShots{"", "explorer-colours.png", "explorer-shape.png", "explorer-type.png"};
    for (std::size_t page = 1; page < kPageShots.size(); ++page) {
        view.pages()->selectFromUser(page);
        check(render(kPageShots[page]), std::string("the ") + view.pages()->title(page) + " page renders");
    }
    view.pages()->selectFromUser(0);

    // Start from Neon through the dropdown, as a person or a screen reader would.
    check(view.start->perform(selectItem(static_cast<std::size_t>(visual::System::Neon))).ok() && model.origin().system == visual::System::Neon &&
              cardTheme().name(look::part::kKnobCap) == visual::systemTheme(visual::System::Neon).name(look::part::kKnobCap),
          "Start from: Neon, on the card");
    check(view.undo->enabled(), "starting again is one step: Undo is offered");

    // A part, a colour typed, a channel dragged, a metric, a type role.
    check(view.partChoice(look::part::kKnobCap)->perform(selectItem(choiceIndex(look::part::kKnobCap, "polygon"))).ok() &&
              model.theme().name(look::part::kKnobCap) == "polygon" && cardTheme().name(look::part::kKnobCap) == "polygon",
          "Knob cap: polygon, on the card");
    check(view.colourRow(theme::kColorAccent)->perform(act(SemanticAction::Invoke)).ok(), "the accent chosen in the colour list");
    check(view.hex()->perform(setText("#2b9f6a")).ok() && rgba(model.theme().color(theme::kColorAccent)) == 0x2b9f6affu &&
              rgba(cardTheme().color(theme::kColorAccent)) == 0x2b9f6affu,
          "the accent typed as #2b9f6a, on the card");
    const Hsl typed = toHsl(Color::hexRgb(0x2b9f6a));
    check(view.lightness()->perform(setValue(30.0f)).ok(), "Lightness set to 30 %");
    {
        const Hsl moved = toHsl(model.theme().color(theme::kColorAccent));
        char text[160];
        std::snprintf(text, sizeof(text), "the accent's lightness now %.1f %% (30 wanted), its hue %.1f (%.1f before)", static_cast<double>(moved.l * 100.0f),
                      static_cast<double>(moved.h), static_cast<double>(typed.h));
        check(std::abs(moved.l - 0.30f) < 0.01f && std::abs(moved.h - typed.h) < 1.5f, text);
    }
    check(view.metric(look::metric::kGlowRadius)->perform(setValue(11.5f)).ok() &&
              std::abs(model.theme().metric(look::metric::kGlowRadius) - 11.5f) < 0.01f,
          "Glow radius set to 11.5 dips");
    check(view.fontSize(0)->perform(setValue(22.0f)).ok() && std::abs(model.theme().font(theme::kFontTitle).sizePx - 22.0f) < 0.01f,
          "Title type set to 22 px");
    const bool upper = model.theme().font(theme::kFontTitle).upper;
    check(view.fontCapitals(0)->perform(act(SemanticAction::Toggle)).ok() && model.theme().font(theme::kFontTitle).upper != upper,
          "Title type's capitals turned over");
    // Four tokens: the cap, the accent, the glow radius and the title's type (its size and capitals).
    check(model.changes() == 4u, "4 tokens changed from Neon: " + std::to_string(model.changes()));

    // Undo and redo, step by step: the dragged lightness is one step, the typed colour another.
    const auto press = [](Button* b, int times) {
        bool ok = true;
        for (int i = 0; i < times; ++i) {
            ok = b->perform(act(SemanticAction::Invoke)).ok() && ok;
        }
        return ok;
    };
    check(press(view.undo, 4) && rgba(model.theme().color(theme::kColorAccent)) == 0x2b9f6affu && model.theme().name(look::part::kKnobCap) == "polygon",
          "four steps back: the accent as typed, before its lightness was moved");
    check(press(view.undo, 1) &&
              rgba(model.theme().color(theme::kColorAccent)) == rgba(visual::systemTheme(visual::System::Neon).color(theme::kColorAccent)),
          "one more: Neon's own accent");
    check(press(view.redo, 1) && rgba(model.theme().color(theme::kColorAccent)) == 0x2b9f6affu && view.hex()->text() == "#2b9f6a",
          "Redo: the typed accent again, and the editor shows it");
    check(press(view.redo, 4) && !view.redo->enabled() && model.changes() == 4u && model.theme().font(theme::kFontTitle).upper != upper,
          "redone to the end: all four changes back");

    // A drag with the pointer moves the colour many times and is still one step.
    view.pages()->selectFromUser(1);
    now += 0.1;
    static_cast<void>(scene.frame(now));
    scene.layoutIfNeeded();
    {
        const Rect track = view.lightness()->sceneBounds();
        const Color before = model.theme().color(theme::kColorAccent);
        PointerEvent drag;
        drag.kind = PointerKind::Down;
        drag.button = PointerButton::Primary;
        drag.scenePosition = {track.x + track.width * 0.5f, track.center().y};
        scene.pointer(drag);
        drag.kind = PointerKind::Move;
        drag.button = PointerButton::None;
        for (const float at : {0.6f, 0.7f, 0.8f}) {
            drag.scenePosition.x = track.x + track.width * at;
            scene.pointer(drag);
        }
        drag.kind = PointerKind::Up;
        drag.button = PointerButton::Primary;
        scene.pointer(drag);
        const Color dragged = model.theme().color(theme::kColorAccent);
        char text[160];
        std::snprintf(text, sizeof(text), "the lightness dragged with the pointer: %.0f %% to %.0f %%", static_cast<double>(toHsl(before).l * 100.0f),
                      static_cast<double>(toHsl(dragged).l * 100.0f));
        check(rgba(dragged) != rgba(before), text);
        check(press(view.undo, 1) && rgba(model.theme().color(theme::kColorAccent)) == rgba(before), "the whole drag undone in one step");
        check(press(view.redo, 1) && rgba(model.theme().color(theme::kColorAccent)) == rgba(dragged), "and redone in one");
    }
    view.pages()->selectFromUser(0);

    // Readability against a stricter rule, and the theme made to meet it in one step.
    check(view.rule()->perform(selectItem(static_cast<std::size_t>(Rule::HighContrast))).ok() && model.rule() == Rule::HighContrast,
          "measured against high contrast");
    check(!model.meets() && view.makeReadable()->enabled(), "short of high contrast as it is, and Make readable is offered");
    const std::string beforeReadable = model.wholeJson();
    check(view.makeReadable()->perform(act(SemanticAction::Invoke)).ok() && model.meets() && !view.makeReadable()->enabled(),
          "Make readable: every pair meets high contrast");
    check(press(view.undo, 1) && model.wholeJson() == beforeReadable && press(view.redo, 1) && model.meets(), "and it was one step");
    check(view.highContrast()->perform(act(SemanticAction::Toggle)).ok() && model.highContrast() &&
              visual::themeJson(cardTheme()) == visual::themeJson(visual::highContrast(model.theme())),
          "the card shown high-contrast, the theme itself unchanged");
    check(render("explorer-high-contrast.png"), "the explorer renders, the card high-contrast");
    static_cast<void>(view.highContrast()->perform(act(SemanticAction::Toggle)));
    static_cast<void>(view.rule()->perform(selectItem(static_cast<std::size_t>(Rule::WcagAA))));

    // Exports: the whole theme, the changes from Neon, and the code.
    // Each action runs before its message is written: the message names what the action made.
    const bool savedWhole = view.saveWhole->perform(act(SemanticAction::Invoke)).ok() && !view.lastSaved().empty();
    check(savedWhole, "Save theme: " + base::utf8FromPath(view.lastSaved()));
    {
        Theme back;
        check(back.mergeJson(readText(view.lastSaved())).ok() && visual::themeJson(back) == model.wholeJson(), "the saved theme reads back as the theme");
    }
    const bool savedChanges = view.saveChanges->perform(act(SemanticAction::Invoke)).ok();
    check(savedChanges && view.lastSaved().filename() == "neon-changes.json", "Save changes: " + base::utf8FromPath(view.lastSaved()));
    {
        Theme rebuilt = visual::systemTheme(visual::System::Neon);
        check(rebuilt.mergeJson(readText(view.lastSaved())).ok() && visual::themeJson(rebuilt) == model.wholeJson(),
              "the changes merged onto Neon give the theme back");
    }
    check(view.copyCode->perform(act(SemanticAction::Invoke)).ok() &&
              scene.clipboardText().find("visual::systemTheme(visual::System::Neon)") != std::string::npos &&
              scene.clipboardText().find(model.changesJson()) != std::string::npos,
          "Copy code: Neon, and the changes merged onto it");
    check(writeText(directory / "explorer-code.cpp.txt", scene.clipboardText()), "the copied code kept beside the renders");

    // A file opened onto the theme, and followed when it is saved again.
    const std::filesystem::path followed = directory / "followed.json";
    check(writeText(followed, R"({"colors": {"accent": "#ff0066"}})"), "a theme file written");
    view.openFile(followed);
    check(rgba(model.theme().color(theme::kColorAccent)) == 0xff0066ffu && rgba(cardTheme().color(theme::kColorAccent)) == 0xff0066ffu,
          "opened: its accent on the card");
    // The explorer follows a file by its time, so each save here is stamped two seconds after the one
    // before it, by hand. Until 2026-11-12 each save was stamped two seconds after the time the file
    // system had just given it - and the file clock moves in ticks, so two saves inside one tick came
    // out with one time, the second was never read, and "a broken file changes nothing" failed because
    // the status still spoke of the save before. It failed one leg of a gate that way (MSVC Release,
    // 2026-11-12 23:27) and passed forty runs in a row on the quiet machine afterwards.
    std::filesystem::file_time_type stamp = std::filesystem::last_write_time(followed, error);
    check(writeText(followed, R"({"colors": {"accent": "#00a0ff"}})"), "the file saved again");
    stamp += std::chrono::seconds(2);
    std::filesystem::last_write_time(followed, stamp, error);
    view.poll();
    check(rgba(model.theme().color(theme::kColorAccent)) == 0x00a0ffffu, "followed: the new accent without opening it again");
    check(writeText(followed, "{ this is not json"), "the file saved broken");
    stamp += std::chrono::seconds(2);
    std::filesystem::last_write_time(followed, stamp, error);
    view.poll();
    check(rgba(model.theme().color(theme::kColorAccent)) == 0x00a0ffffu && view.status()->text().find("Not theme JSON") != std::string::npos,
          "a broken file changes nothing, and the status says so");

    // Seen with a dichromacy (docs/VISUAL_SYSTEM.md §13): the card through the renderer's colour-vision
    // effect, and the figures still the rule's.
    check(view.vision()->perform(selectItem(static_cast<std::size_t>(ColorVision::Deuteranopia))).ok() &&
              model.vision() == ColorVision::Deuteranopia && view.cardHost()->layerEffect().kind == LayerEffectKind::Vision &&
              view.cardHost()->layerEffect().vision == ColorVision::Deuteranopia,
          "Seen as: deuteranopia, the card through the colour-vision effect");
    check(render("explorer-deuteranopia.png"), "the explorer renders, the card as a deuteranope sees it");
    check(view.vision()->perform(selectItem(0)).ok() && view.cardHost()->layerEffect().kind == LayerEffectKind::None,
          "Seen as: typical eyes again, and the effect is gone");
    // A red arc that typical eyes see far enough from its track and a protanope does not: short for
    // protanopia alone, said so, and made readable for every kind of eyes in one step.
    check(view.start->perform(selectItem(static_cast<std::size_t>(visual::System::Neon))).ok() &&
              view.colourRow(look::ink::kLit)->perform(act(SemanticAction::Invoke)).ok() && view.hex()->perform(setText("#ff0000")).ok() &&
              rgba(model.theme().color(look::ink::kLit)) == 0xff0000ffu,
          "Neon again, its lit colour typed as #ff0000");
    {
        const std::vector<ColorVision> short_ = model.shortFor();
        check(short_.size() == 1 && short_[0] == ColorVision::Protanopia && view.lookNote()->text().find("for protanopia") != std::string::npos,
              "short of WCAG AA for protanopia alone, and the note says so: \"" + view.lookNote()->text() + "\"");
    }
    check(view.makeReadable()->perform(act(SemanticAction::Invoke)).ok() && model.meets() && model.shortFor().empty(),
          "Make readable: every pair meets the rule for every kind of eyes");

    // No look at all, and a generated concept.
    check(view.lookChoice()->perform(selectItem(1)).ok() && !model.looked() && cardTheme().name(look::kAll).empty(),
          "Look: none, so Keel's own widgets draw the card");
    const bool generated = view.start->perform(selectItem(kSystems)).ok();
    check(generated && !model.origin().system.has_value() && model.origin().seed == 1u && model.origin().name == visual::generateSystem(1).name &&
              model.changes() == 0u,
          "Start from: a generated concept, seed 1 (" + model.origin().name + ")");
    const bool next = view.nextConcept->perform(act(SemanticAction::Invoke)).ok();
    check(next && model.origin().seed == 2u && view.seed->text() == "2" && model.origin().name == visual::generateSystem(2).name,
          "Next concept: seed 2 (" + model.origin().name + ")");
    check(render("explorer-concept.png"), "the explorer renders a concept");

    // The explorer's own red for a figure that falls short reads on its panel.
    const Theme chrome = chromeTheme();
    const double shortInk = visual::contrast(chrome.color(kShortInk), chrome.color(theme::kColorSurface));
    const double peakInk = visual::contrast(chrome.color(theme::kColorMeterPeak), chrome.color(theme::kColorSurface));
    char inks[160];
    std::snprintf(inks, sizeof(inks), "a short figure's ink reads %.1f : 1 on the panel (the meters' peak red would read %.1f)", shortInk, peakInk);
    check(shortInk >= 4.5, inks);

    std::printf("%s: %d step(s) failed\n", failures == 0 ? "explorer check passed" : "EXPLORER CHECK FAILED", failures);
    return failures == 0 ? 0 : 1;
}

} // namespace keel::showcase
