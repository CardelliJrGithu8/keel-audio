#include <keel/ui/platform/window.hpp>
#include <keel/ui/widgets/dropdown.hpp>
#include <keel/ui/widgets/label.hpp>

#include "showcase.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
using namespace keel;
using namespace keel::ui;
namespace v = keel::ui::visual;
namespace {
void place(Element& e, Rect b) {
    auto& l = e.layoutStyle();
    l.position = Positioning::Absolute;
    l.offset = {b.x, b.y};
    l.width = b.width;
    l.height = b.height;
}
bool write(const std::string& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary);
    file << text;
    return file.good();
}
std::string read(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return {};
    file.seekg(0, std::ios::end);
    const auto length = file.tellg();
    if (length < 0 || length > 65536)
        return {};
    file.seekg(0);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
struct Explorer {
    Scene& scene;
    v::Design design = v::recipe(v::StylePreset::Neon);
    Panel* preview = nullptr;
    Label* status = nullptr;
    Slider* radius = nullptr;
    Slider* glow = nullptr;
    Slider* texture = nullptr;
    Slider* depth = nullptr;
    Dropdown* palette = nullptr;
    Dropdown* style = nullptr;
    Toggle* reduced = nullptr;
    Button* exportButton = nullptr;
    Button* reloadButton = nullptr;
    Button* generateButton = nullptr;
    std::uint32_t seed = 47;
    std::string file = "visual-design.json";
    explicit Explorer(Scene& s) : scene(s) {
        scene.setSize({950, 680});
        scene.setTheme(Theme::defaultDark());
        auto& title = scene.root().emplace<Label>("KEEL / THEME EXPLORER", theme::kFontTitle);
        place(title, {28, 20, 800, 32});
        auto& sub = scene.root().emplace<Label>(
            "Palette and visual language are independent. Audio behavior stays the same.", theme::kFontLabel,
            theme::kColorTextMuted);
        place(sub, {28, 60, 870, 22});
        auto& side = scene.root().emplace<Panel>();
        place(side, {28, 104, 310, 494});
        side.layoutStyle().padding = Edges::uniform(0);
        std::vector<std::string> paletteNames, styleNames;
        for (int i = 0; i < 8; ++i) {
            paletteNames.emplace_back(v::name(static_cast<v::PalettePreset>(i)));
            styleNames.emplace_back(v::name(static_cast<v::StylePreset>(i)));
        }
        paletteNames.emplace_back("Custom palette");
        styleNames.emplace_back("Custom style");
        palette = &side.emplace<Dropdown>(paletteNames, 2);
        palette->setTitle("Palette");
        place(*palette, {18, 16, 272, 52});
        style = &side.emplace<Dropdown>(styleNames, 2);
        style->setTitle("Visual style");
        place(*style, {18, 82, 272, 52});
        palette->setOnChange([this](std::size_t i) {
            if (i < 8)
                design.palette = v::palette(static_cast<v::PalettePreset>(i));
            sync();
            apply();
        });
        style->setOnChange([this](std::size_t i) {
            if (i < 8)
                design.style = v::style(static_cast<v::StylePreset>(i));
            sync();
            apply();
        });
        const auto control = [&](const char* name, float y) {
            auto& label = side.emplace<Label>(name);
            place(label, {18, y, 265, 19});
            auto& slider = side.emplace<Slider>();
            slider.setTitle(name);
            place(slider, {18, y + 23, 272, 24});
            return &slider;
        };
        radius = control("Corner radius", 152);
        glow = control("Emission", 216);
        texture = control("Surface texture", 280);
        depth = control("Highlight / reflection", 344);
        radius->setOnChange([this](float x) {
            design.style.geometry.radius = x * 40;
            apply();
        });
        glow->setOnChange([this](float x) {
            design.style.lighting.glow = x;
            apply();
        });
        texture->setOnChange([this](float x) {
            design.style.surface.texture = x;
            apply();
        });
        depth->setOnChange([this](float x) {
            design.style.lighting.highlight = x;
            apply();
        });
        auto& random = side.emplace<Button>("Generate concept");
        place(random, {18, 418, 272, 34});
        generateButton = &random;
        random.setOnClick([this] {
            design = v::generate(++seed);
            sync();
            apply();
        });
        preview = &showcase::card(scene.root(), design, "WORKING CONCEPT", {424, 120, 282, 346});
        auto& explanation = scene.root().emplace<Label>("Glass uses layers and reflection; no backdrop blur.",
                                                        theme::kFontSmall, theme::kColorTextMuted);
        place(explanation, {370, 500, 550, 22});
        auto& save = scene.root().emplace<Button>("Export JSON");
        place(save, {370, 548, 154, 36});
        exportButton = &save;
        save.setOnClick([this] {
            status->setText(write(file, v::toJson(design)) ? "Saved " + file : "Could not write " + file);
        });
        auto& load = scene.root().emplace<Button>("Reload JSON");
        place(load, {542, 548, 154, 36});
        reloadButton = &load;
        load.setOnClick([this] {
            auto candidate = v::fromJson(read(file));
            if (!candidate.ok()) {
                status->setText("Invalid design: current appearance preserved");
                return;
            }
            design = std::move(candidate.value());
            sync();
            apply();
        });
        reduced = &scene.root().emplace<Toggle>("Reduced motion", false);
        place(*reduced, {720, 552, 202, 30});
        reduced->setOnChange([this](bool x) {
            design.style.motion.reduced = x;
            apply();
        });
        status = &scene.root().emplace<Label>("", theme::kFontSmall, theme::kColorTextMuted);
        place(*status, {28, 624, 894, 30});
        sync();
        apply();
    }
    void sync() {
        radius->setValue(design.style.geometry.radius / 40);
        glow->setValue(design.style.lighting.glow);
        texture->setValue(design.style.surface.texture);
        depth->setValue(design.style.lighting.highlight);
        if (reduced)
            reduced->setChecked(design.style.motion.reduced);
        palette->setSelected(8);
        style->setSelected(8);
        for (int i = 0; i < 8; ++i) {
            if (design.palette.inks == v::palette(static_cast<v::PalettePreset>(i)).inks)
                palette->setSelected(static_cast<std::size_t>(i));
            auto candidate = design;
            candidate.style = v::style(static_cast<v::StylePreset>(i));
            if (v::toJson(candidate) == v::toJson(design))
                style->setSelected(static_cast<std::size_t>(i));
        }
    }
    void apply() {
        if (style) {
            auto selected = style->selected();
            if (selected < 8) {
                auto original = design;
                original.style = v::style(static_cast<v::StylePreset>(selected));
                if (v::toJson(original) != v::toJson(design))
                    style->setSelected(8);
            }
        }
        preview->setThemeOverride(v::compose(design));
        const auto c = v::assess(design.palette);
        char text[240];
        std::snprintf(text, sizeof(text),
                      "Nominal contrast | text %.1f : 1   secondary %.1f : 1   focus %.1f : 1%s", c.text,
                      c.muted, c.focus,
                      (c.text < 4.5 || c.muted < 4.5 || c.focus < 3) ? "  /  REVIEW CONTRAST" : "");
        status->setText(text);
    }
};
} // namespace
int main(int argc, char** argv) {
    base::NonRealtime nrt;
    platform::prepareThread();
    auto fonts = text::FontLibrary::create(nrt);
    if (!fonts.ok())
        return 2;
    text::FontId numericId = text::kNoFont;
#if defined(_WIN32)
    // Use the installed font only; this tool never redistributes its file.
    auto numeric = fonts.value()->loadFile(nrt, "C:/Windows/Fonts/consola.ttf");
    if (numeric.ok())
        numericId = numeric.value();
#endif
    const auto bindFonts = [&](Scene& target) {
        if (numericId != text::kNoFont)
            target.setFontFamily("numeric", numericId);
    };
    if (argc == 3 && std::string_view(argv[1]) == "--render-all") {
        const std::filesystem::path directory(argv[2]);
        std::error_code error;
        std::filesystem::create_directories(directory, error);
        if (error)
            return 3;
        for (int i = 0; i < 8; ++i) {
            Scene scene(fonts.value().get());
            scene.setSize({322, 386});
            bindFonts(scene);
            auto d = v::recipe(static_cast<v::StylePreset>(i));
            scene.setTheme(v::compose(d));
            showcase::card(scene.root(), d, std::string(v::name(static_cast<v::StylePreset>(i))).c_str(),
                           {20, 20, 282, 346});
            const auto stem = std::to_string(i) + "-design";
            if (!showcase::render(scene, (directory / (stem + ".png")).string().c_str(), 2))
                return 4;
            if (!write((directory / (stem + ".json")).string(), v::toJson(d)))
                return 5;
        }
        Scene scene(fonts.value().get());
        showcase::atlas(scene);
        bindFonts(scene);
        if (!showcase::render(scene, (directory / "showcase.png").string().c_str(), 1.5f))
            return 6;
        return 0;
    }
    Scene scene(fonts.value().get());
    bindFonts(scene);
    Explorer explorer(scene);
    if (argc == 3 && std::string_view(argv[1]) == "--verify") {
        const std::filesystem::path dir(argv[2]);
        std::error_code error;
        std::filesystem::create_directories(dir, error);
        if (error)
            return 10;
        explorer.file = (dir / "verified-design.json").string();
        if (!showcase::render(scene, (dir / "explorer.png").string().c_str(), 1.5f))
            return 11;
        SemanticRequest select;
        select.action = SemanticAction::Select;
        select.item = 1;
        if (!explorer.palette->perform(select).ok() ||
            explorer.design.palette.inks != v::palette(v::PalettePreset::Studio).inks)
            return 12;
        SemanticRequest value;
        value.action = SemanticAction::SetValue;
        value.value = 0.8f;
        if (!explorer.radius->perform(value).ok() || explorer.design.style.geometry.radius != 32 ||
            explorer.style->selected() != 8)
            return 13;
        SemanticRequest invoke;
        if (!explorer.generateButton->perform(invoke).ok() || explorer.seed != 48)
            return 14;
        const auto exported = v::toJson(explorer.design);
        if (!explorer.exportButton->perform(invoke).ok() ||
            read(explorer.file) != exported)
            return 15;
        if (!explorer.generateButton->perform(invoke).ok() || !explorer.reloadButton->perform(invoke).ok() ||
            v::toJson(explorer.design) != exported)
            return 16;
        if (!write(explorer.file, "{\"version\":999}") || !explorer.reloadButton->perform(invoke).ok() ||
            v::toJson(explorer.design) != exported)
            return 17;
        if (!write(explorer.file, exported))
            return 18;
        std::puts("Explorer edit, generate, export, reload and invalid-load preservation passed.");
        return 0;
    }
    if (argc == 3 && std::string_view(argv[1]) == "--design") {
        explorer.file = argv[2];
        auto candidate = v::fromJson(read(explorer.file));
        if (candidate.ok()) {
            explorer.design = std::move(candidate.value());
            explorer.sync();
            explorer.apply();
        } else
            explorer.status->setText("Could not load design; the initial concept is preserved.");
    }
    gpu::RendererOptions options;
    auto renderer = gpu::Renderer::create(nrt, options);
    if (!renderer.ok())
        return 7;
    renderer.value()->setGlyphRasterizer(&fonts.value()->rasterizer());
    platform::WindowOptions wo;
    wo.title = "KEEL Theme Explorer";
    wo.size = {950, 680};
    wo.contentSize = wo.size;
    wo.minimumSize = {665, 476};
    auto window = platform::Window::create(nrt, wo, scene, *renderer.value());
    if (!window.ok())
        return 8;
    platform::runUntilClosed(*window.value());
    return 0;
}
