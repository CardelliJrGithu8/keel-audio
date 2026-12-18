// Original generated assets, rendered with KEEL's actual scene, controls and software renderer.
#include <keel/base/path.hpp>
#include <keel/image/image.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/text/font.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/looks.hpp>
#include <keel/ui/widgets/meter.hpp>
#include <keel/ui/widgets/visual_systems.hpp>

#include "material_catalog02.hpp"
#include "material_catalog03.hpp"
#include "material_catalog04.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

using namespace keel;
using namespace keel::ui;
namespace {
enum class MaterialKit { Kit02, Kit03, Kit04 };
struct MaterialRecipe {
    std::string_view id, file;
    Rect crop;
};
template <class Asset, std::size_t Count>
constexpr std::array<MaterialRecipe, Count> recipes(const std::array<Asset, Count>& catalog) {
    std::array<MaterialRecipe, Count> result{};
    for (std::size_t i = 0; i < Count; ++i) {
        result[i] = {catalog[i].id, catalog[i].file, catalog[i].crop};
    }
    return result;
}
constexpr auto recipes02 = recipes(materialKit02::assets);
constexpr auto recipes03 = recipes(materialKit03::assets);
constexpr auto recipes04 = recipes(materialKit04::assets);
struct KitDescription {
    const char* title;
    const char* summary;
    std::array<std::string_view, 3> caps;
    std::array<const char*, 3> titles, notes;
    std::string_view panel;
    const char* panelCaption;
    const char* secondaryPanelCaption;
    const char* footer;
};
constexpr KitDescription kit02{
    "KEEL / MATERIAL STUDIO 02",
    "Copper. Frosted glass. Cobalt. Material controls built on the existing visual system.",
    {"copper", "amethyst", "cobalt"},
    {"COPPER / CHARCOAL", "FROSTED AMETHYST", "SATIN COBALT"},
    {"Machined rim / warm metal", "Soft glass / violet depth", "Anodized face / cool precision"},
    "midnight",
    "MIDNIGHT BRUSH / subtle panel well",
    "IVORY FIBER / subtle panel well",
    "MATERIAL KIT 02 / 6 ORIGINAL ASSETS / SCENE-LOCAL IMAGE IDS"};
constexpr KitDescription kit03{
    "KEEL / MATERIAL STUDIO 03",
    "Titanium. Walnut. Smoked amber glass. New stationary materials on the existing native controls.",
    {"titanium", "walnut", "amber"},
    {"TITANIUM / CHAMPAGNE", "WALNUT / EBONY", "SMOKED AMBER GLASS"},
    {"Titanium / champagne cap", "Walnut / ebony cap", "Smoked glass / native pointer"},
    "aurora",
    "AURORA / Material Kit 03 panel well",
    "IVORY FIBER / reused Material Kit 02 panel",
    "MATERIAL KIT 03 / 4 NEW ASSETS + KIT 02 FADER AND IVORY PANEL / SCENE-LOCAL IMAGE IDS"};
void place(Element& e, Rect box) {
    auto& style = e.layoutStyle();
    style.position = Positioning::Absolute;
    style.offset = {box.x, box.y};
    style.width = box.width;
    style.height = box.height;
}
void label(Element& parent, std::string_view text, Rect box, ThemeKey font = theme::kFontLabel) {
    place(parent.emplace<Label>(std::string(text), font), box);
}
Panel& panel(Element& parent, Rect box, std::string_view look = {}) {
    auto& p = parent.emplace<Panel>();
    place(p, box);
    if (!look.empty()) {
        p.setLook(look);
    }
    return p;
}
Knob& knob(Element& parent, const char* title, std::string_view look, Rect box, float diameter, float value) {
    auto& k = parent.emplace<Knob>(title);
    k.setLook(look);
    k.setDiameter(diameter);
    k.setValue(value);
    k.setFormatter([](float v) { return std::to_string(static_cast<int>(v * 100.0f + 0.5f)) + " %"; });
    place(k, box);
    return k;
}
Slider& slider(Element& parent, std::string_view look, Rect box, bool vertical, float value,
               float origin = 0.0f) {
    auto& s = parent.emplace<Slider>(vertical);
    s.setLook(look);
    s.setValue(value);
    s.setOrigin(origin);
    place(s, box);
    return s;
}
void toggle(Element& parent, const char* text, std::string_view look, Rect box, bool checked) {
    auto& t = parent.emplace<Toggle>(text, checked);
    t.setLook(look);
    place(t, box);
}
bool load(Scene& scene, const base::NonRealtime& nrt, const std::filesystem::path& path, ImageId& id) {
    auto decoded = image::load(nrt, base::utf8FromPath(path).c_str());
    if (!decoded.ok()) {
        return false;
    }
    // Keep aspect ratio before registration. Crops refer to original normalized coordinates.
    const float scale =
        256.0f / static_cast<float>(std::max(decoded.value().width(), decoded.value().height()));
    const auto w =
        std::max(1u, static_cast<std::uint32_t>(static_cast<float>(decoded.value().width()) * scale));
    const auto h =
        std::max(1u, static_cast<std::uint32_t>(static_cast<float>(decoded.value().height()) * scale));
    auto small = image::downsampleRgba(nrt, decoded.value(), w, h);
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
bool loadMaterial(Scene& scene, const base::NonRealtime& nrt, const std::filesystem::path& directory,
                  std::span<const MaterialRecipe> catalog, std::string_view identity,
                  artwork::Image& material) {
    const auto found = std::find_if(catalog.begin(), catalog.end(),
                                    [&](const MaterialRecipe& recipe) { return recipe.id == identity; });
    if (found == catalog.end()) {
        std::fprintf(stderr, "missing material recipe %s\n", std::string(identity).c_str());
        return false;
    }
    ImageId id = kNoImage;
    if (!load(scene, nrt, directory / found->file, id)) {
        std::fprintf(stderr, "cannot prepare material %s\n", std::string(found->file).c_str());
        return false;
    }
    material = {id, found->crop};
    return true;
}

constexpr ThemeKey kOpaquePlate = themeKey("color.materialStudio.opaquePlate");
Panel& plate(Element& parent, Rect box) {
    auto& p = panel(parent, box);
    Theme t = parent.theme();
    t.setName(look::part::kPanelSurface, "flat");
    t.setName(look::part::kPanelEdge, "line");
    t.setMetric(look::metric::kShadow, 0.0f);
    p.setThemeOverride(t);
    p.setBackground(kOpaquePlate);
    p.setLook(look::kParametric);
    return p;
}
bool build04(Scene& scene, const base::NonRealtime& nrt, const std::filesystem::path& assets,
             visual::System system, bool highContrast) {
    scene.setSize({1200.0f, 1000.0f});
    Theme t = visual::systemTheme(system);
    if (highContrast) {
        t = visual::highContrast(t);
    }
    t.setColor(kOpaquePlate, t.color(theme::kColorSurface).withAlpha(1.0f));
    scene.setTheme(t);
    panel(scene.root(), {0, 0, 1200, 1000}).setGround(true);
    std::array<artwork::Image, 4> images;
    const std::array<std::string_view, 4> ids{"jade", "ruby", "nocturne", "chalk"};
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (!loadMaterial(scene, nrt, assets, recipes04, ids[i], images[i])) {
            return false;
        }
    }
    scene.addLook("kit04.jade", std::make_shared<artwork::KnobLook>(images[0]));
    scene.addLook("kit04.ruby", std::make_shared<artwork::KnobLook>(images[1]));
    scene.addLook("kit04.switch", std::make_shared<artwork::ToggleLook>(images[0]));
    scene.addLook("kit04.slider", std::make_shared<artwork::SliderLook>(images[1]));
    scene.addLook("kit04.nocturne", std::make_shared<artwork::PanelLook>(images[2], artwork::PanelStyle{0.12f, 10.0f}));
    scene.addLook("kit04.chalk", std::make_shared<artwork::PanelLook>(images[3], artwork::PanelStyle{0.12f, 10.0f}));
    scene.addLook("kit04.button.dark", std::make_shared<artwork::ButtonLook>(images[2], artwork::ButtonStyle{0.18f, 4.0f}));
    scene.addLook("kit04.button.light", std::make_shared<artwork::ButtonLook>(images[3], artwork::ButtonStyle{0.18f, 4.0f}));
    label(scene.root(), "KEEL / MATERIAL STUDIO 04", {24, 20, 1120, 34}, theme::kFontTitle);
    label(scene.root(), highContrast ? "HIGH CONTRAST / native vector controls and opaque caption plates"
                                   : "Jade. Ruby. Nocturne. Chalk. Materials with native parameter strips and meter wells.",
          {24, 64, 1120, 28});
    const std::array<const char*, 2> caps{"kit04.jade", "kit04.ruby"};
    const std::array<const char*, 2> panels{"kit04.nocturne", "kit04.chalk"};
    const std::array<const char*, 2> titles{"JADE / SCULPTED DEPTH", "RUBY / POLISHED DETAIL"};
    for (std::size_t i = 0; i < 2; ++i) {
        auto& card = panel(scene.root(), {24.0f + 592.0f * static_cast<float>(i), 112, 560, 370}, panels[i]);
        auto& heading = plate(card, {12, 12, 536, 42});
        label(heading, titles[i], {12, 8, 512, 26}, theme::kFontTitle);
        auto& controls = plate(card, {12, 66, 536, 292});
        knob(controls, "Intensity", caps[i], {18, 14, 166, 180}, 128, 0.68f);
        auto& balance = knob(controls, "Balance", caps[i], {224, 40, 128, 152}, 88, 0.5f);
        balance.setOrigin(0.5f);
        auto& detail = knob(controls, "Inactive", caps[i], {414, 66, 92, 124}, 48, 0.28f);
        detail.setEnabled(false);
        toggle(controls, "Native switch", "kit04.switch", {22, 224, 250, 32}, true);
        label(controls, "128 / 88 / 48 DIP", {294, 230, 220, 24}, theme::kFontSmall);
    }
    auto& strip = plate(scene.root(), {24, 506, 748, 310});
    label(strip, "PARAMETER STRIP / ACTION PLATES", {20, 17, 704, 28}, theme::kFontTitle);
    auto& row = plate(strip, {20, 66, 708, 104});
    label(row, "Blend", {14, 19, 90, 24});
    slider(row, "kit04.slider", {116, 18, 342, 30}, false, 0.72f);
    label(row, "72 % / fixed specimen", {116, 58, 342, 24}, theme::kFontSmall);
    toggle(row, "Enabled", "kit04.switch", {510, 20, 178, 30}, true);
    auto& primary = strip.emplace<Button>("Primary action");
    primary.setLook("kit04.button.dark");
    place(primary, {20, 198, 220, 42});
    auto& secondary = strip.emplace<Button>("Secondary action");
    secondary.setLook("kit04.button.light");
    place(secondary, {264, 198, 220, 42});
    auto& unavailable = strip.emplace<Button>("Unavailable");
    unavailable.setLook("kit04.button.dark");
    unavailable.setEnabled(false);
    place(unavailable, {508, 198, 220, 42});
    label(strip, "Native captions, focus and disabled state / decorative textures only", {20, 266, 704, 24}, theme::kFontSmall);
    auto& meters = plate(scene.root(), {796, 506, 380, 310});
    label(meters, "METER WELL", {20, 17, 340, 28}, theme::kFontTitle);
    label(meters, "FIXED SPECIMEN / NO AUDIO INPUT", {20, 56, 340, 24}, theme::kFontSmall);
    auto& meter = meters.emplace<Meter>(2, true);
    meter.setRange(-60.0f, 0.0f);
    meter.setBallistics(0.0f, 3600.0f);
    place(meter, {28, 104, 88, 160});
    constexpr std::array<float, 2> levels{0.25f, 0.5f};
    meter.setLevels(levels);
    label(meters, "L  -12.04 dBFS", {152, 126, 206, 26});
    label(meters, "R   -6.02 dBFS", {152, 168, 206, 26});
    label(meters, "Linear: 0.25 / 0.50", {152, 224, 206, 26}, theme::kFontSmall);
    for (std::size_t i = 0; i < 2; ++i) {
        auto& swatch = panel(scene.root(), {24.0f + 592.0f * static_cast<float>(i), 840, 560, 82}, panels[i]);
        auto& caption = plate(swatch, {18, 20, 524, 42});
        label(caption, i == 0 ? "NOCTURNE / inset texture well" : "CHALK / inset texture well", {12, 8, 500, 26});
    }
    label(scene.root(), "MATERIAL KIT 04 / 4 SOURCE IMAGES / ALL STATE AND TYPOGRAPHY REMAIN NATIVE",
          {24, 952, 1130, 24}, theme::kFontSmall);
    scene.setFocus(&primary);
    return true;
}
bool build(Scene& scene, const base::NonRealtime& nrt, const std::filesystem::path& assets,
           visual::System system, bool highContrast, MaterialKit kit) {
    if (kit == MaterialKit::Kit04) {
        return build04(scene, nrt, assets, system, highContrast);
    }
    scene.setSize({1200.0f, 1000.0f});
    Theme t = visual::systemTheme(system);
    if (highContrast) {
        t = visual::highContrast(t);
    }
    scene.setTheme(t);
    panel(scene.root(), {0, 0, 1200, 1000}).setGround(true);
    const auto& description = kit == MaterialKit::Kit03 ? kit03 : kit02;
    const std::span<const MaterialRecipe> selected = kit == MaterialKit::Kit03
                                                         ? std::span<const MaterialRecipe>{recipes03}
                                                         : std::span<const MaterialRecipe>{recipes02};
    const std::filesystem::path baseAssets =
        kit == MaterialKit::Kit03 ? std::filesystem::path{KEEL_MATERIAL_DIR} : assets;
    std::array<artwork::Image, 3> capImages;
    std::array<artwork::Image, 2> panelImages;
    artwork::Image faderImage;
    for (std::size_t i = 0; i < capImages.size(); ++i) {
        if (!loadMaterial(scene, nrt, assets, selected, description.caps[i], capImages[i])) {
            return false;
        }
    }
    if (!loadMaterial(scene, nrt, assets, selected, description.panel, panelImages[0]) ||
        !loadMaterial(scene, nrt, baseAssets, recipes02, "ivory", panelImages[1]) ||
        !loadMaterial(scene, nrt, baseAssets, recipes02, "thumb", faderImage)) {
        return false;
    }
    const std::array<const char*, 3> caps{"studio.cap.0", "studio.cap.1", "studio.cap.2"};
    const std::array<const char*, 3> switches{"studio.switch.0", "studio.switch.1", "studio.switch.2"};
    for (std::size_t i = 0; i < 3; ++i) {
        scene.addLook(caps[i], std::make_shared<artwork::KnobLook>(capImages[i]));
        scene.addLook(switches[i], std::make_shared<artwork::ToggleLook>(capImages[i]));
    }
    scene.addLook("studio.panel.primary",
                  std::make_shared<artwork::PanelLook>(panelImages[0], artwork::PanelStyle{0.08f, 10.0f}));
    scene.addLook("studio.panel.secondary",
                  std::make_shared<artwork::PanelLook>(panelImages[1], artwork::PanelStyle{0.08f, 10.0f}));
    scene.addLook("studio.fader",
                  std::make_shared<artwork::SliderLook>(faderImage, artwork::SliderStyle{12.0f, 28.0f}));
    scene.addLook("studio.range", std::make_shared<artwork::SliderLook>(capImages[2]));
    label(scene.root(), description.title, {24, 20, 920, 34}, theme::kFontTitle);
    label(scene.root(), highContrast ? "HIGH CONTRAST / native material fallbacks" : description.summary,
          {24, 62, 1120, 26});
    for (std::size_t i = 0; i < 3; ++i) {
        auto& card = panel(scene.root(), {24.0f + static_cast<float>(i) * 390.0f, 110, 372, 380},
                           i == 1 ? "studio.panel.secondary" : "studio.panel.primary");
        label(card, description.titles[i], {18, 17, 340, 24}, theme::kFontTitle);
        label(card, description.notes[i], {18, 47, 340, 20}, theme::kFontSmall);
        knob(card, "Intensity", caps[i], {108, 75, 156, 186}, 132, 0.68f);
        auto& centered = knob(card, "Balance", caps[i], {18, 270, 100, 86}, 48, 0.5f);
        centered.setOrigin(0.5f);
        auto& disabled = knob(card, "Inactive", caps[i], {136, 270, 100, 86}, 48, 0.28f);
        disabled.setEnabled(false);
        knob(card, "Detail", caps[i], {254, 270, 100, 86}, 48, 0.87f);
        toggle(card, "On", switches[i], {18, 235, 130, 26}, true);
        toggle(card, "Off", switches[i], {218, 235, 130, 26}, false);
    }
    auto& faders = panel(scene.root(), {24, 514, 372, 314}, "studio.panel.primary");
    label(faders, "PRECISION FADERS", {18, 17, 335, 26}, theme::kFontTitle);
    const std::array<float, 3> values{0.22f, 0.5f, 0.84f};
    for (std::size_t i = 0; i < values.size(); ++i) {
        const float x = 54.0f + static_cast<float>(i) * 108.0f;
        slider(faders, "studio.fader", {x, 67, 36, 173}, true, values[i]);
        label(faders, std::to_string(static_cast<int>(values[i] * 100)) + " %", {x - 22, 257, 88, 25});
    }
    auto& ranges = panel(scene.root(), {414, 514, 372, 314}, "studio.panel.secondary");
    label(ranges, "VALUE / ORIGIN TRACKS", {18, 17, 335, 26}, theme::kFontTitle);
    label(ranges, "Mix", {24, 61, 315, 22});
    slider(ranges, "studio.range", {24, 91, 324, 28}, false, 0.72f);
    label(ranges, "Bipolar balance", {24, 147, 315, 22});
    slider(ranges, "studio.range", {24, 177, 324, 28}, false, 0.28f, 0.5f);
    label(ranges, "Inactive", {24, 229, 315, 22});
    slider(ranges, "studio.range", {24, 259, 324, 28}, false, 0.57f).setEnabled(false);
    auto& objects = panel(scene.root(), {804, 514, 372, 314});
    label(objects, "NATIVE DESIGN OBJECTS", {18, 17, 335, 26}, theme::kFontTitle);
    place(objects.emplace<Button>("Save patch"), {24, 65, 154, 38});
    place(objects.emplace<Button>("Inspect"), {194, 65, 154, 38});
    toggle(objects, "Material switch", switches[1], {24, 129, 305, 32}, true);
    auto& disabled = objects.emplace<Button>("Unavailable");
    disabled.setEnabled(false);
    place(disabled, {24, 188, 324, 38});
    label(objects, "Native labels, focus and gestures", {24, 250, 324, 23}, theme::kFontSmall);
    panel(scene.root(), {24, 856, 562, 60}, "studio.panel.primary");
    panel(scene.root(), {610, 856, 566, 60}, "studio.panel.secondary");
    label(scene.root(), description.panelCaption, {42, 875, 520, 22});
    label(scene.root(), description.secondaryPanelCaption, {628, 875, 520, 22});
    label(scene.root(), description.footer, {24, 949, 1120, 24}, theme::kFontSmall);
    return true;
}
bool render(Scene& scene, text::FontLibrary& fonts, const std::filesystem::path& path, float scale,
            bool highContrast) {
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
    const auto imageDraws =
        std::count_if(list.commands().begin(), list.commands().end(),
                      [](const auto& command) { return command.kind == CommandKind::DrawImage; });
    if (highContrast && imageDraws != 0) {
        std::fprintf(stderr, "high-contrast scene recorded bitmap artwork\n");
        return false;
    }
    if (!highContrast && imageDraws == 0) {
        std::fprintf(stderr, "material scene recorded no bitmap artwork\n");
        return false;
    }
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
    std::printf("rendered %s / %ux%u / %zu image bytes / %zu image draws / zero atlas refusals\n",
                base::utf8FromPath(path).c_str(), pixels.value().width(), pixels.value().height(),
                scene.images().bytes(), static_cast<std::size_t>(imageDraws));
    return true;
}
} // namespace
int main(int argc, char** argv) {
    std::filesystem::path out, assets;
    MaterialKit kit = MaterialKit::Kit02;
    visual::System system = visual::System::Luxury;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--out" && i + 1 < argc) {
            out = base::pathFromUtf8(argv[++i]);
        } else if (arg == "--assets" && i + 1 < argc) {
            assets = base::pathFromUtf8(argv[++i]);
        } else if (arg == "--kit" && i + 1 < argc) {
            const std::string_view choice = argv[++i];
            if (choice != "02" && choice != "03" && choice != "04") {
                std::fprintf(stderr, "material kit must be 02, 03 or 04\n");
                return 2;
            }
            kit = choice == "04" ? MaterialKit::Kit04 : choice == "03" ? MaterialKit::Kit03 : MaterialKit::Kit02;
        } else if (arg == "--system" && i + 1 < argc) {
            const auto choice = visual::systemWithId(argv[++i]);
            if (!choice.has_value()) {
                return 2;
            }
            system = *choice;
        } else {
            std::fprintf(stderr, "usage: keel-material-studio --out directory [--kit 02|03|04] [--assets "
                                 "directory] [--system id]\n");
            return 2;
        }
    }
    if (out.empty()) {
        return 2;
    }
    if (assets.empty()) {
        assets = kit == MaterialKit::Kit04 ? KEEL_MATERIAL_DIR04
                                         : kit == MaterialKit::Kit03 ? KEEL_MATERIAL_DIR03 : KEEL_MATERIAL_DIR;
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
    for (bool highContrast : {false, true}) {
        Scene scene(fonts.value().get());
        if (!build(scene, nrt, assets, system, highContrast, kit)) {
            return 1;
        }
        for (int i = 0; i < 3; ++i) {
            const std::string name =
                std::string(highContrast ? "material-studio-high-contrast-" : "material-studio-") +
                std::to_string(100 + i * 50) + ".png";
            if (!render(scene, *fonts.value(), out / name, 1.0f + static_cast<float>(i) * 0.5f,
                        highContrast)) {
                return 1;
            }
        }
    }
    return 0;
}
