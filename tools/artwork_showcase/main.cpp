// Renders the actual native widgets at common display scales; no audio or plugin identity.
#include <keel/base/path.hpp>
#include <keel/image/image.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/text/font.hpp>
#include <keel/ui/widgets/artwork.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/looks.hpp>
#include <keel/ui/widgets/visual_systems.hpp>

#include <array>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

using namespace keel;
using namespace keel::ui;
namespace {
void place(Element& e, Rect b) {
    auto& l = e.layoutStyle();
    l.position = Positioning::Absolute;
    l.offset = {b.x, b.y};
    l.width = b.width;
    l.height = b.height;
}
void label(Element& parent, const char* text, Rect b, ThemeKey role = theme::kFontLabel) {
    auto& e = parent.emplace<Label>(text, role);
    place(e, b);
}
Knob& knob(Element& parent, const char* title, const char* skin, Rect b, float diameter, float value) {
    auto& k = parent.emplace<Knob>(title);
    k.setLook(skin);
    k.setDiameter(diameter);
    k.setValue(value);
    k.setFormatter([](float v) { return std::to_string(static_cast<int>(v * 100.0f + 0.5f)) + " %"; });
    place(k, b);
    return k;
}
bool load(Scene& scene, const base::NonRealtime& nrt, const std::filesystem::path& path, ImageId& id) {
    auto decoded = image::load(nrt, base::utf8FromPath(path).c_str());
    if (!decoded.ok()) {
        std::fprintf(stderr, "cannot decode %s\n", base::utf8FromPath(path).c_str());
        return false;
    }
    auto small = image::downsampleRgba(nrt, decoded.value(), 256, 256);
    if (!small.ok()) {
        return false;
    }
    auto kept = scene.images().create(std::move(small.value()));
    if (!kept.ok()) {
        return false;
    }
    id = kept.value();
    return true;
}
bool build(Scene& scene, const base::NonRealtime& nrt, const std::filesystem::path& assets) {
    scene.setSize({1120.0f, 824.0f});
    Theme t = visual::systemTheme(visual::System::Studio);
    t.setColor(theme::kColorBackground, Color::hexRgb(0x10151c));
    t.setColor(theme::kColorSurface, Color::hexRgb(0x202a35));
    t.setColor(theme::kColorAccent, Color::hexRgb(0x69d8c8));
    t.setColor(theme::kColorText, Color::hexRgb(0xf0f4f8));
    t.setColor(theme::kColorTextMuted, Color::hexRgb(0xb6c4d2));
    t.setColor(look::ink::kKey, Color::hexRgb(0x344452));
    scene.setTheme(t);
    const std::array<const char*, 3> files{"knob-graphite-v1.png", "knob-ivory-v1.png", "knob-teal-v1.png"};
    const std::array<const char*, 3> skins{"kit.graphite", "kit.ivory", "kit.teal"};
    // Crops measured on the original alpha silhouettes, normalized to preserve later resolution.
    const std::array<Rect, 3> crops{{{144.0f / 1254, 138.0f / 1254, 968.0f / 1254, 968.0f / 1254},
                                     {115.0f / 1254, 108.0f / 1254, 1024.0f / 1254, 1024.0f / 1254},
                                     {121.0f / 1254, 121.0f / 1254, 1010.0f / 1254, 1010.0f / 1254}}};
    for (std::size_t i = 0; i < files.size(); ++i) {
        ImageId id = kNoImage;
        if (!load(scene, nrt, assets / files[i], id)) {
            return false;
        }
        scene.addLook(skins[i], std::make_shared<artwork::KnobLook>(artwork::Image{id, crops[i]}));
    }
    ImageId material = kNoImage;
    if (!load(scene, nrt, assets / "panel-graphite-v1.png", material)) {
        return false;
    }
    scene.addLook("kit.panel", std::make_shared<artwork::PanelLook>(artwork::Image{material}));
    label(scene.root(), "KEEL / MATERIAL STUDIO", {24, 18, 800, 35}, theme::kFontTitle);
    label(scene.root(),
          "Three tactile caps. One native control. Choose the material that suits your instrument.",
          {24, 57, 1030, 24});
    const std::array<const char*, 3> names{"GRAPHITE", "IVORY CERAMIC", "TEAL ENAMEL"};
    const std::array<const char*, 3> notes{"Precision-machined / satin charcoal",
                                           "Warm porcelain / champagne rim",
                                           "Deep petrol / polished gunmetal"};
    for (std::size_t i = 0; i < names.size(); ++i) {
        auto& panel = scene.root().emplace<Panel>();
        panel.setLook("kit.panel");
        panel.setRadius(10);
        place(panel, {24 + static_cast<float>(i) * 368, 98, 352, 412});
        label(panel, names[i], {18, 15, 310, 28}, theme::kFontTitle);
        label(panel, notes[i], {18, 45, 310, 24}, theme::kFontSmall);
        knob(panel, "Character", skins[i], {99, 83, 154, 190}, 128, 0.67f);
        label(panel, "MIN", {30, 276, 70, 22}, theme::kFontSmall);
        label(panel, "CENTER", {140, 276, 70, 22}, theme::kFontSmall);
        label(panel, "MAX", {254, 276, 70, 22}, theme::kFontSmall);
        for (int j = 0; j < 3; ++j) {
            knob(panel, "", skins[i], {23 + static_cast<float>(j) * 112, 302, 80, 100}, 56,
                 static_cast<float>(j) * 0.5f);
        }
    }
    for (int i = 0; i < 3; ++i) {
        auto& panel = scene.root().emplace<Panel>();
        panel.setLook("kit.panel");
        panel.setRadius(10);
        place(panel, {24 + static_cast<float>(i) * 368, 532, 352, 254});
        if (i == 0) {
            label(panel, "COMPACT CONTROLS", {18, 13, 310, 28}, theme::kFontTitle);
            for (int j = 0; j < 3; ++j) {
                const char* titles[] = {"Drive", "Color", "Mix"};
                knob(panel, titles[j], skins[0], {18 + static_cast<float>(j) * 111, 55, 94, 110}, 48,
                     0.2f + static_cast<float>(j) * 0.3f);
            }
            auto& b = panel.emplace<Button>("Save character");
            place(b, {18, 190, 188, 32});
            auto& on = panel.emplace<Toggle>("On", true);
            place(on, {228, 191, 105, 30});
        } else if (i == 1) {
            label(panel, "FOCUS + DISABLED", {18, 13, 310, 28}, theme::kFontTitle);
            auto& focused = knob(panel, "Tone", skins[2], {31, 57, 120, 148}, 88, 0.38f);
            auto& disabled = knob(panel, "Reserved", skins[1], {202, 57, 120, 148}, 88, 0.82f);
            disabled.setEnabled(false);
            scene.setFocus(&focused);
            label(panel, "Keyboard focus stays visible", {18, 216, 310, 24}, theme::kFontSmall);
        } else {
            panel.setThemeOverride(visual::highContrast(t));
            label(panel, "HIGH CONTRAST", {18, 13, 310, 28}, theme::kFontTitle);
            knob(panel, "Level", skins[1], {31, 57, 120, 148}, 88, 0.7f);
            knob(panel, "Balance", skins[2], {202, 57, 120, 148}, 88, 0.5f).setOrigin(0.5f);
            label(panel, "Artwork off / vector controls", {18, 216, 310, 24}, theme::kFontSmall);
        }
    }
    label(scene.root(), "MATERIAL KIT 01     /     CONTROL SIZES 48 - 128 DIP", {24, 795, 1050, 20},
          theme::kFontSmall);
    return true;
}
bool render(Scene& scene, text::FontLibrary& fonts, const std::filesystem::path& path, float scale) {
    base::NonRealtime nrt;
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(nrt, options);
    if (!renderer.ok()) {
        return false;
    }
    renderer.value()->setGlyphRasterizer(&fonts.rasterizer());
    auto target =
        renderer.value()->createOffscreenTarget(static_cast<std::uint32_t>(scene.size().width * scale),
                                                static_cast<std::uint32_t>(scene.size().height * scale));
    if (!target.ok()) {
        return false;
    }
    DisplayList list;
    static_cast<void>(scene.paint(list));
    gpu::RenderParams params;
    params.scale = scale;
    params.clearColor = scene.theme().color(theme::kColorBackground);
    if (!renderer.value()->render(list, *target.value(), params).ok() ||
        renderer.value()->lastFrameStats().imageRefusals != 0) {
        return false;
    }
    for (const auto& entry : scene.images().entries()) {
        if (!scene.images().status(entry.id).ok()) {
            return false;
        }
    }
    auto pixels = renderer.value()->readback(*target.value());
    if (!pixels.ok() || !image::savePng(nrt, base::utf8FromPath(path).c_str(), pixels.value()).ok()) {
        return false;
    }
    std::printf("rendered %s / %ux%u / %zu image bytes / zero atlas refusals\n",
                base::utf8FromPath(path).c_str(), pixels.value().width(), pixels.value().height(),
                scene.images().bytes());
    return true;
}
} // namespace
int main(int argc, char** argv) {
    std::filesystem::path out, assets = KEEL_ARTWORK_DIR;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--out" && i + 1 < argc) {
            out = base::pathFromUtf8(argv[++i]);
        } else if (arg == "--assets" && i + 1 < argc) {
            assets = base::pathFromUtf8(argv[++i]);
        } else {
            std::fprintf(stderr, "usage: keel-artwork-showcase --out directory [--assets directory]\n");
            return 2;
        }
    }
    if (out.empty()) {
        return 2;
    }
    std::error_code error;
    std::filesystem::create_directories(out, error);
    if (error) {
        return 1;
    }
    base::NonRealtime nrt;
    auto fonts = text::FontLibrary::create(nrt);
    if (!fonts.ok()) {
        return 1;
    }
    Scene scene(fonts.value().get());
    if (!build(scene, nrt, assets)) {
        return 1;
    }
    for (int i = 0; i < 3; ++i) {
        const float scale = 1.0f + static_cast<float>(i) * 0.5f;
        if (!render(scene, *fonts.value(), out / ("material-kit-" + std::to_string(100 + i * 50) + ".png"),
                    scale)) {
            return 1;
        }
    }
    return 0;
}
