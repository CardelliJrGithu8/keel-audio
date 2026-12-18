#include "card.hpp"

#include <keel/ui/core/theme.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/list_view.hpp>
#include <keel/ui/widgets/meter.hpp>
#include <keel/ui/widgets/tabs.hpp>
#include <keel/ui/widgets/text_field.hpp>

#include <array>
#include <utility>
#include <vector>

namespace keel::showcase {

using namespace keel::ui;

void place(Element& e, Rect b) {
    LayoutStyle& l = e.layoutStyle();
    l.position = Positioning::Absolute;
    l.offset = {b.x, b.y};
    l.width = b.width;
    l.height = b.height;
}

namespace {

/// What a system's editor sits on.
class Scenery final : public Element {
public:
    explicit Scenery(visual::System system) : system_(system) {}
    void paint(Painter& painter) override { visual::paintScenery(painter, localBounds(), system_); }

private:
    visual::System system_;
};

/// The ground under a generated concept: its background colour, deepening a little downward, with
/// soft pools of its accents for glass to frost and light to fall on. It keeps within what the
/// generator reads glass over (kGlassScenery, a fifth of the way to black or white): a twelfth
/// deeper at the foot, and pools whose blurred centres reach about a third of their 35 %.
class ConceptScenery final : public Element {
public:
    void paint(Painter& p) override {
        const Theme& t = theme();
        const Rect b = localBounds();
        const Color ground = t.color(theme::kColorBackground).withAlpha(1.0f);
        p.fillRect(b, Paint::linear(b.origin(), {b.x, b.bottom()}, {{0.0f, ground}, {1.0f, Color::lerp(ground, Color::black(), 0.08f)}}));
        const std::array<std::pair<ThemeKey, Point>, 3> pools{{{theme::kColorAccent, {0.15f, 0.2f}},
                                                               {themeKey("color.accentSecondary"), {0.9f, 0.35f}},
                                                               {themeKey("color.accentTertiary"), {0.5f, 0.95f}}}};
        for (const auto& [key, at] : pools) {
            SoftShape soft;
            soft.sigma = b.height * 0.25f;
            p.fillSoftCircle({b.x + at.x * b.width, b.y + at.y * b.height}, b.height * 0.22f, soft, t.color(key).withAlpha(0.35f));
        }
    }
};

} // namespace

CardParts card(Element& parent, const CardSpec& spec, Point at) {
    Element& root = parent.emplace<Element>();
    place(root, {at.x, at.y, kCard.width, kCard.height});
    if (spec.theme != nullptr) {
        root.setThemeOverride(*spec.theme);
    }
    if (spec.system.has_value()) {
        Scenery& scenery = root.emplace<Scenery>(*spec.system);
        place(scenery, {0.0f, 0.0f, kCard.width, kCard.height});
    } else {
        ConceptScenery& scenery = root.emplace<ConceptScenery>();
        place(scenery, {0.0f, 0.0f, kCard.width, kCard.height});
    }
    Panel& panel = root.emplace<Panel>();
    place(panel, {18.0f, 18.0f, kCard.width - 36.0f, kCard.height - 36.0f});
    Label& title = panel.emplace<Label>(spec.title, theme::kFontTitle);
    place(title, {18.0f, 12.0f, 440.0f, 30.0f});
    Label& note = panel.emplace<Label>(spec.note, theme::kFontSmall, theme::kColorTextMuted);
    place(note, {18.0f, 40.0f, 440.0f, 16.0f});
    CardParts parts;
    parts.root = &root;
    Tabs& tabs = panel.emplace<Tabs>();
    for (const char* page : {"Tone", "Space", "Output"}) {
        static_cast<void>(tabs.addTab(page));
    }
    place(tabs, {14.0f, 60.0f, 300.0f, 36.0f});
    parts.tabs = &tabs;
    struct Dial {
        const char* name;
        float value;
        float origin;
    };
    constexpr std::array<Dial, 3> kDials{{{"Drive", 0.34f, 0.0f}, {"Tone", 0.66f, 0.0f}, {"Width", 0.74f, 0.5f}}};
    for (std::size_t i = 0; i < kDials.size(); ++i) {
        Knob& knob = panel.emplace<Knob>(kDials[i].name);
        knob.setDiameter(66.0f);
        knob.setOrigin(kDials[i].origin);
        knob.setValue(kDials[i].value);
        place(knob, {14.0f + static_cast<float>(i) * 100.0f, 102.0f, 96.0f, 116.0f});
        parts.knobs[i] = &knob;
    }
    Meter& levels = panel.emplace<Meter>(2, true);
    const std::array<float, 2> peaks{0.78f, 0.52f};
    levels.setLevels(peaks);
    levels.setAnimating(false);
    place(levels, {kCard.width - 36.0f - 58.0f, 108.0f, 26.0f, 150.0f});
    parts.levels = &levels;
    Toggle& active = panel.emplace<Toggle>("Active", true);
    place(active, {18.0f, 230.0f, 120.0f, 28.0f});
    parts.active = &active;
    Toggle& sync = panel.emplace<Toggle>("Sync", false);
    place(sync, {146.0f, 230.0f, 110.0f, 28.0f});
    parts.sync = &sync;
    Button& reset = panel.emplace<Button>("Reset");
    reset.setTooltip("Back to where it started");
    place(reset, {270.0f, 228.0f, 96.0f, 30.0f});
    parts.reset = &reset;
    Label& mixName = panel.emplace<Label>("Mix", theme::kFontLabel, theme::kColorTextMuted);
    place(mixName, {18.0f, 272.0f, 40.0f, 24.0f});
    Slider& mix = panel.emplace<Slider>();
    mix.setValue(0.58f);
    place(mix, {60.0f, 272.0f, 306.0f, 24.0f});
    parts.mix = &mix;
    Dropdown& mode = panel.emplace<Dropdown>(std::vector<std::string>{"Warm", "Bright", "Dark"}, 0);
    place(mode, {18.0f, 308.0f, 150.0f, 26.0f});
    parts.mode = &mode;
    TextField& name = panel.emplace<TextField>();
    name.setPlaceholder("Preset name");
    place(name, {180.0f, 308.0f, 186.0f, 26.0f});
    parts.name = &name;
    Meter& out = panel.emplace<Meter>(2, false);
    const std::array<float, 2> outPeaks{0.62f, 0.9f};
    out.setLevels(outPeaks);
    out.setAnimating(false);
    place(out, {18.0f, 348.0f, 348.0f, 16.0f});
    parts.out = &out;
    // A list of presets under a title, one chosen, more of them than show: its box, its rows, its
    // title and its scroll bar (docs/VISUAL_SYSTEM.md §14). Three rows tall exactly, so that no row
    // shows only in part, and low enough to stay out of the Reset button's tooltip: glass frosting a
    // list's well stood its words 4.4:1 where the model reads the panel behind it.
    ListView& presets = panel.emplace<ListView>();
    std::vector<ListRow> rows;
    for (const char* preset : {"Presets", "Init", "Warm", "Glass", "Dust", "Tape", "Organ", "Choir"}) {
        ListRow row;
        row.text = preset;
        rows.push_back(std::move(row));
    }
    rows[0].header = true;
    presets.setRows(std::move(rows));
    presets.setSelected(1);
    place(presets, {378.0f, 300.0f, 92.0f, 3.0f * presets.rowHeight()});
    parts.presets = &presets;
    return parts;
}

} // namespace keel::showcase
