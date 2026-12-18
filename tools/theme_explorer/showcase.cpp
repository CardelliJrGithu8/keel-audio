#include "showcase.hpp"

#include <keel/image/image.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/meter.hpp>

#include <array>
#include <cmath>
#include <cstdio>
using namespace keel;
using namespace keel::ui;
namespace showcase {
namespace {
void place(Element& e, Rect b) {
    auto& l = e.layoutStyle();
    l.position = Positioning::Absolute;
    l.offset = {b.x, b.y};
    l.width = b.width;
    l.height = b.height;
}
class Trace final : public Element {
public:
    void paint(Painter& p) override {
        const Rect b = localBounds();
        p.fillRoundedRect(b, 4, theme().color(theme::kColorTrack));
        const Color ink = theme().color(theme::kColorAccent);
        Point prev{0, b.height * 0.5f};
        for (int i = 1; i <= 80; ++i) {
            const float f = static_cast<float>(i) / 80;
            const Point at{b.width * f, b.height * (0.5f + 0.24f * std::sin(f * 29) * std::cos(f * 5))};
            p.strokeLine(prev, at, 1.5f, ink);
            prev = at;
        }
    }
};
} // namespace
Panel& card(Element& parent, const visual::Design& design, const char* title, Rect bounds) {
    auto& panel = parent.emplace<Panel>();
    place(panel, bounds);
    panel.layoutStyle().padding = Edges::uniform(0);
    panel.setThemeOverride(visual::compose(design));
    auto& caption = panel.emplace<Label>(title, theme::kFontTitle);
    place(caption, {18, 18, bounds.width - 36, 28});
    auto& subtitle = panel.emplace<Label>("SAME PARAMETERS / DIFFERENT MATERIAL", theme::kFontSmall,
                                          theme::kColorTextMuted);
    place(subtitle, {18, 47, bounds.width - 36, 16});
    constexpr const char* names[]{"TONE", "DENSITY", "SPACE"};
    static constexpr float values[]{0.35f, 0.68f, 0.49f};
    std::array<Knob*, 3> knobs{};
    for (int i = 0; i < 3; ++i) {
        auto& k = panel.emplace<Knob>(names[i]);
        k.setDiameter(58);
        k.setValue(values[i]);
        k.setDefaultValue(values[i]);
        k.setTooltip("A visual control: drag, use arrow keys, or reset. No audio processing.");
        place(k, {14 + static_cast<float>(i) * 82, 78, 78, 104});
        knobs[static_cast<std::size_t>(i)] = &k;
    }
    auto& power = panel.emplace<Toggle>("ACTIVE", true);
    place(power, {20, 192, 132, 28});
    auto& button = panel.emplace<Button>("RESET");
    place(button, {164, 188, 92, 30});
    button.setOnClick([knobs] {
        for (std::size_t i = 0; i < 3; ++i)
            knobs[i]->setValue(values[i]);
    });
    auto& slider = panel.emplace<Slider>();
    slider.setValue(0.62f);
    slider.setTitle("Blend");
    place(slider, {20, 232, bounds.width - 40, 24});
    auto& meter = panel.emplace<Meter>(2, false);
    const std::array<float, 2> levels{0.7f, 0.38f};
    meter.setLevels(levels);
    meter.setAnimating(false);
    place(meter, {20, 270, bounds.width - 40, 13});
    auto& trace = panel.emplace<Trace>();
    place(trace, {20, 298, bounds.width - 40, 32});
    return panel;
}
void atlas(Scene& scene) {
    scene.setSize({1200, 840});
    scene.setTheme(Theme::defaultDark());
    auto& title = scene.root().emplace<Label>("KEEL / VISUAL VOCABULARY", theme::kFontTitle);
    place(title, {24, 18, 700, 30});
    auto& note =
        scene.root().emplace<Label>("Eight compositions. One control system. Original procedural materials.",
                                    theme::kFontLabel, theme::kColorTextMuted);
    place(note, {24, 53, 1100, 22});
    for (int i = 0; i < 8; ++i) {
        const auto preset = static_cast<visual::StylePreset>(i);
        card(scene.root(), visual::recipe(preset), std::string(visual::name(preset)).c_str(),
             {18 + 294.0f * static_cast<float>(i % 4), 94 + 364.0f * static_cast<float>(i / 4), 282, 346});
    }
}
bool render(Scene& scene, const char* path, float scale) {
    base::NonRealtime nrt;
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto r = gpu::Renderer::create(nrt, options);
    if (!r.ok())
        return false;
    if (scene.fonts() != nullptr)
        r.value()->setGlyphRasterizer(&scene.fonts()->rasterizer());
    scene.layoutIfNeeded();
    DisplayList list;
    static_cast<void>(scene.paint(list));
    auto target = r.value()->createOffscreenTarget(static_cast<std::uint32_t>(scene.size().width * scale),
                                                   static_cast<std::uint32_t>(scene.size().height * scale));
    if (!target.ok())
        return false;
    gpu::RenderParams params;
    params.scale = scale;
    params.clearColor = scene.theme().color(theme::kColorBackground);
    if (!r.value()->render(list, *target.value(), params).ok())
        return false;
    auto pixels = r.value()->readback(*target.value());
    if (!pixels.ok())
        return false;
    std::printf("%s: %zu commands, %.0fx%.0f pixels\n", path, list.size(),
                static_cast<double>(scene.size().width * scale),
                static_cast<double>(scene.size().height * scale));
    return image::savePng(nrt, path, pixels.value()).ok();
}
} // namespace showcase
