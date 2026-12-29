// keel-visual-showcase (docs/VISUAL_SYSTEM.md §8): the same controls drawn in every visual system,
// and the parametric look's vocabulary part by part, rendered offscreen to PNG. Development only:
// it has no audio, no plug-in identity and ships nothing.
//
//   keel-visual-showcase --out <directory> [--scale <s>]
//       <directory>/atlas.png (every system side by side), <directory>/variants.png (every cap,
//       scale, indicator, switch, button, track, surface, field, mark, tab, menu row and tooltip),
//       and <nn>-<name>.png and <nn>-<name>-open.png per system (the second with its dropdown's
//       menu open and a tooltip showing).
//   keel-visual-showcase --out <directory> --high-contrast [--scale <s>]
//       every system as visual::highContrast makes it (§11), closed and open, every word held to
//       7:1 on its pixels; contrast.md and the atlas as above.
//   keel-visual-showcase --out <directory> --generate <count> [--seed <n>]
//       generated concepts (§9): a card, a theme file and a pitch for each, and an atlas.
//   keel-visual-showcase --out <directory> --colour-vision [--high-contrast | --generate <count> [--seed <n>]]
//       every state of the card - values, switches, the selected tab, focus, a menu's highlight and
//       check - compared between two drawings as typical eyes and each dichromacy see them (§13,
//       vision.cpp): colour-vision.md, and a sheet of each card as each kind of eyes sees it.
//   keel-visual-showcase --explore [<system>] [--theme <file.json>]
//       the theme explorer (§12, explorer.cpp): a theme edited live on this card, part by part,
//       colour by colour, with its readability measured as it changes, and saved as a whole theme,
//       as the changes from where it started, or as code.
//   keel-visual-showcase --explore-check <directory>
//       the explorer driven through its own controls without a window, every step checked.
//   keel-visual-showcase --live <system> [--theme <file.json>]
//       one system in a window, its theme reloaded from the file whenever it is saved: a glow
//       radius tried at 8 and at 14 without building anything. The file starts as the system's
//       own tokens.
//   keel-visual-showcase --export <system> <file.json>
//       a system's tokens as theme JSON, to start a product's own from.

#include <keel/base/path.hpp>
#include <keel/base/roles.hpp>
#include <keel/image/image.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/core/visual_design.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/text/font.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/dropdown.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/looks.hpp>
#include <keel/ui/widgets/menu.hpp>
#include <keel/ui/widgets/meter.hpp>
#include <keel/ui/widgets/tabs.hpp>
#include <keel/ui/widgets/text_field.hpp>
#include <keel/ui/widgets/visual_systems.hpp>
#include <keel/ui/hotreload/reload.hpp>
#include <keel/ui/platform/window.hpp>

#include "card.hpp"
#include "explorer.hpp"
#include "vision.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

using showcase::CardParts;
using showcase::CardSpec;
using showcase::card;
using showcase::kCard;
using showcase::place;

/// A backdrop of one colour, for the variants sheet.
class Fill final : public Element {
public:
    explicit Fill(Color color) : color_(color) {}
    void paint(Painter& painter) override { painter.fillRect(localBounds(), color_); }

private:
    Color color_;
};

/// A tooltip as the scene draws it (Scene::paint), standing still for the variants sheet, where the
/// scene would show one at a time: the box from the look its theme names, and the text in the small
/// role's size and weight without a label's treatment, 8 dips in and 4 down.
class TooltipSample final : public Element {
public:
    explicit TooltipSample(std::string text) : text_(std::move(text)) {}
    void paint(Painter& painter) override {
        const Scene* s = scene();
        if (const Look* look = s != nullptr ? look::resolve(theme(), s->looks(), LookPart::Tooltip) : nullptr) {
            LookState state;
            state.seed = 7;
            look->paint(painter, LookPart::Tooltip, localBounds(), state, theme(), scratch_);
            setInkOutset(look->reach(LookPart::Tooltip, localBounds(), theme()));
        }
        text::FontLibrary* library = fonts();
        if (library == nullptr) {
            return;
        }
        const auto id = library->defaultFont();
        if (!id.ok()) {
            return;
        }
        const ThemeFont& role = theme().font(theme::kFontSmall);
        text::FontSpec spec;
        spec.font = id.value();
        spec.sizePx = role.sizePx;
        spec.weight = role.weight;
        static_cast<void>(text::layoutLine(*library, spec, text_, {8.0f, 4.0f + library->metrics(spec).ascent}, run_));
        painter.drawGlyphs(run_, theme().color(theme::kColorText));
    }

private:
    std::string text_;
    LookScratch scratch_;
    GlyphRun run_;
};

// The parametric look's vocabulary, one part at a time on one neutral ground, every other token
// left at its default: the variety comes from the part alone.
Theme variantTheme(ThemeKey token, std::string_view choice) {
    Theme t = visual::systemTheme(visual::System::Studio);
    t.setColor(look::ink::kCap, Color::hexRgb(0xaab3c2)); // mid-tone, so each material shows as itself
    t.setName(token, choice);
    return t;
}

void variants(Element& root, Size size) {
    Fill& ground = root.emplace<Fill>(Color::hexRgb(0xe9edf3));
    place(ground, {0.0f, 0.0f, size.width, size.height});
    const auto heading = [&](const char* text, float y) {
        Label& l = root.emplace<Label>(text, theme::kFontTitle);
        l.setThemeOverride(visual::systemTheme(visual::System::Studio));
        place(l, {24.0f, y, 900.0f, 26.0f});
    };
    const auto caption = [&](Element& parent, std::string text, Rect where) {
        Label& l = parent.emplace<Label>(std::move(text), theme::kFontSmall, theme::kColorTextMuted);
        l.setAlign(TextAlign::Center);
        place(l, where);
    };
    float y = 16.0f;
    heading("Knob caps  (look.knob.cap)", y);
    y += 34.0f;
    constexpr std::array<const char*, 10> kCaps{"flat", "dome", "machined", "soft", "glass", "disc", "fluted", "sketch", "polygon", "none"};
    for (std::size_t i = 0; i < kCaps.size(); ++i) {
        Element& cell = root.emplace<Element>();
        place(cell, {24.0f + static_cast<float>(i) * 96.0f, y, 90.0f, 110.0f});
        Theme t = variantTheme(look::part::kKnobCap, kCaps[i]);
        t.setMetric(look::metric::kLight, 0.6f);
        cell.setThemeOverride(t);
        Knob& k = cell.emplace<Knob>("");
        k.setDiameter(70.0f);
        k.setValue(0.62f);
        place(k, {6.0f, 0.0f, 78.0f, 86.0f});
        caption(cell, kCaps[i], {0.0f, 90.0f, 90.0f, 16.0f});
    }
    y += 124.0f;
    heading("Knob scales and indicators  (look.knob.scale, look.knob.indicator)", y);
    y += 34.0f;
    constexpr std::array<const char*, 6> kScales{"arc", "segments", "dots", "ticks", "ring", "none"};
    constexpr std::array<const char*, 6> kIndicators{"line", "dot", "notch", "needle", "glow", "none"};
    for (std::size_t i = 0; i < 12; ++i) {
        const bool scale = i < 6;
        Element& cell = root.emplace<Element>();
        place(cell, {24.0f + static_cast<float>(i) * 80.0f, y, 76.0f, 104.0f});
        Theme t = variantTheme(scale ? look::part::kKnobScale : look::part::kKnobIndicator, scale ? kScales[i] : kIndicators[i - 6]);
        t.setMetric(look::metric::kLight, 0.6f);
        cell.setThemeOverride(t);
        Knob& k = cell.emplace<Knob>("");
        k.setDiameter(62.0f);
        k.setValue(0.62f);
        place(k, {4.0f, 0.0f, 68.0f, 80.0f});
        caption(cell, scale ? kScales[i] : kIndicators[i - 6], {0.0f, 84.0f, 76.0f, 16.0f});
    }
    y += 118.0f;
    heading("Switches and buttons  (look.toggle.shape, look.button.shape)", y);
    y += 34.0f;
    constexpr std::array<const char*, 5> kSwitches{"pill", "rocker", "lever", "lamp", "slide"};
    for (std::size_t i = 0; i < kSwitches.size(); ++i) {
        Element& cell = root.emplace<Element>();
        place(cell, {24.0f + static_cast<float>(i) * 96.0f, y, 90.0f, 60.0f});
        Theme t = variantTheme(look::part::kToggleShape, kSwitches[i]);
        t.setMetric(look::metric::kLight, 0.6f);
        cell.setThemeOverride(t);
        Toggle& on = cell.emplace<Toggle>("", true);
        place(on, {4.0f, 0.0f, 40.0f, 28.0f});
        Toggle& off = cell.emplace<Toggle>("", false);
        place(off, {48.0f, 0.0f, 40.0f, 28.0f});
        caption(cell, kSwitches[i], {0.0f, 34.0f, 90.0f, 16.0f});
    }
    constexpr std::array<const char*, 8> kButtons{"flat", "raised", "pill", "outline", "glass", "key", "sticker", "sketch"};
    for (std::size_t i = 0; i < kButtons.size(); ++i) {
        Element& cell = root.emplace<Element>();
        place(cell, {520.0f + static_cast<float>(i) * 94.0f, y, 88.0f, 60.0f});
        Theme t = variantTheme(look::part::kButtonShape, kButtons[i]);
        t.setMetric(look::metric::kLight, 0.6f);
        cell.setThemeOverride(t);
        Button& b = cell.emplace<Button>("Play");
        place(b, {6.0f, 0.0f, 76.0f, 30.0f});
        caption(cell, kButtons[i], {0.0f, 34.0f, 88.0f, 16.0f});
    }
    y += 70.0f;
    heading("Slider tracks and thumbs  (look.slider.track, look.slider.thumb)", y);
    y += 34.0f;
    constexpr std::array<const char*, 5> kTracks{"line", "groove", "rail", "segments", "fill"};
    constexpr std::array<const char*, 5> kThumbs{"disc", "cap", "bar", "glow", "none"};
    for (std::size_t i = 0; i < kTracks.size(); ++i) {
        Element& cell = root.emplace<Element>();
        place(cell, {24.0f + static_cast<float>(i) * 196.0f, y, 186.0f, 56.0f});
        Theme t = variantTheme(look::part::kSliderTrack, kTracks[i]);
        t.setName(look::part::kSliderThumb, kThumbs[i]);
        t.setMetric(look::metric::kLight, 0.6f);
        cell.setThemeOverride(t);
        Slider& s = cell.emplace<Slider>();
        s.setValue(0.62f);
        place(s, {6.0f, 0.0f, 174.0f, 30.0f});
        caption(cell, std::string(kTracks[i]) + " + " + kThumbs[i], {0.0f, 34.0f, 186.0f, 16.0f});
    }
    y += 70.0f;
    heading("Panel surfaces  (look.panel.surface)", y);
    y += 34.0f;
    constexpr std::array<const char*, 11> kSurfaces{"flat", "gradient", "glass", "brushed", "paper", "grid",
                                                    "scanlines", "noise", "cells", "dots", "hatch"};
    for (std::size_t i = 0; i < kSurfaces.size(); ++i) {
        Element& cell = root.emplace<Element>();
        place(cell, {24.0f + static_cast<float>(i) * 88.0f, y, 82.0f, 96.0f});
        Theme t = variantTheme(look::part::kPanelSurface, kSurfaces[i]);
        t.setColor(theme::kColorSurface, Color::hexRgb(0x3a4458));
        t.setColor(look::ink::kPattern, Color::hexRgb(0xc8d6f0));
        t.setMetric(look::metric::kTexture, 0.8f);
        cell.setThemeOverride(t);
        Panel& p = cell.emplace<Panel>();
        place(p, {4.0f, 0.0f, 74.0f, 70.0f});
        caption(cell, kSurfaces[i], {0.0f, 76.0f, 82.0f, 16.0f});
    }
    y += 106.0f;
    heading("Fields and dropdown marks  (look.field.shape, look.dropdown.mark)", y);
    y += 34.0f;
    constexpr std::array<const char*, 6> kFields{"box", "underline", "inset", "pill", "glass", "sketch"};
    for (std::size_t i = 0; i < kFields.size(); ++i) {
        Element& cell = root.emplace<Element>();
        place(cell, {24.0f + static_cast<float>(i) * 138.0f, y, 132.0f, 56.0f});
        Theme t = variantTheme(look::part::kFieldShape, kFields[i]);
        t.setMetric(look::metric::kLight, 0.6f);
        cell.setThemeOverride(t);
        TextField& f = cell.emplace<TextField>("Warm pad");
        place(f, {4.0f, 0.0f, 124.0f, 26.0f});
        caption(cell, kFields[i], {0.0f, 32.0f, 132.0f, 16.0f});
    }
    constexpr std::array<const char*, 3> kMarks{"chevron", "triangle", "arrows"};
    for (std::size_t i = 0; i < kMarks.size(); ++i) {
        Element& cell = root.emplace<Element>();
        place(cell, {852.0f + static_cast<float>(i) * 136.0f, y, 130.0f, 56.0f});
        Theme t = variantTheme(look::part::kDropdownMark, kMarks[i]);
        t.setMetric(look::metric::kLight, 0.6f);
        cell.setThemeOverride(t);
        Dropdown& d = cell.emplace<Dropdown>(std::vector<std::string>{"Warm", "Bright"}, 0);
        place(d, {4.0f, 0.0f, 122.0f, 26.0f});
        caption(cell, kMarks[i], {0.0f, 32.0f, 130.0f, 16.0f});
    }
    y += 70.0f;
    heading("Tabs  (look.tab.style)", y);
    y += 34.0f;
    constexpr std::array<const char*, 5> kTabStyles{"underline", "pill", "box", "folder", "segmented"};
    for (std::size_t i = 0; i < kTabStyles.size(); ++i) {
        Element& cell = root.emplace<Element>();
        place(cell, {24.0f + static_cast<float>(i) * 248.0f, y, 240.0f, 60.0f});
        Theme t = variantTheme(look::part::kTabStyle, kTabStyles[i]);
        t.setMetric(look::metric::kLight, 0.6f);
        cell.setThemeOverride(t);
        Tabs& tabs = cell.emplace<Tabs>();
        for (const char* page : {"Tone", "Space", "Output"}) {
            static_cast<void>(tabs.addTab(page));
        }
        place(tabs, {4.0f, 0.0f, 232.0f, 34.0f});
        caption(cell, kTabStyles[i], {0.0f, 40.0f, 240.0f, 16.0f});
    }
    y += 74.0f;
    heading("Menu rows and tooltips  (look.menu.highlight, look.menu.check, look.tooltip.shape)", y);
    y += 34.0f;
    constexpr std::array<const char*, 3> kHighlights{"fill", "bar", "outline"};
    constexpr std::array<const char*, 3> kChecks{"tick", "dot", "bar"};
    for (std::size_t i = 0; i < kHighlights.size(); ++i) {
        Element& cell = root.emplace<Element>();
        place(cell, {24.0f + static_cast<float>(i) * 150.0f, y, 144.0f, 120.0f});
        Theme t = variantTheme(look::part::kMenuHighlight, kHighlights[i]);
        t.setName(look::part::kMenuCheck, kChecks[i]);
        t.setMetric(look::metric::kLight, 0.6f);
        cell.setThemeOverride(t);
        Menu& m = cell.emplace<Menu>();
        std::vector<MenuItem> items(4);
        items[0].text = "Warm";
        items[0].checked = true;
        items[1].text = "Bright";
        items[2].separator = true;
        items[3].text = "Dark";
        m.setItems(std::move(items));
        m.setHighlighted(1);
        place(m, {4.0f, 0.0f, 136.0f, 96.0f});
        caption(cell, std::string(kHighlights[i]) + " + " + kChecks[i], {0.0f, 100.0f, 144.0f, 16.0f});
    }
    constexpr std::array<const char*, 5> kTips{"box", "pill", "glass", "sketch", "card"};
    for (std::size_t i = 0; i < kTips.size(); ++i) {
        Element& cell = root.emplace<Element>();
        place(cell, {490.0f + static_cast<float>(i) * 158.0f, y, 150.0f, 120.0f});
        Theme t = variantTheme(look::part::kTooltipShape, kTips[i]);
        t.setMetric(look::metric::kLight, 0.6f);
        cell.setThemeOverride(t);
        TooltipSample& tip = cell.emplace<TooltipSample>("Back to where it started");
        place(tip, {6.0f, 10.0f, 138.0f, 22.0f});
        caption(cell, kTips[i], {0.0f, 100.0f, 150.0f, 16.0f});
    }
}

/// A scene drawn offscreen through the software backend: its pixels (straight-alpha RGBA), the
/// display list they came from, and, when asked, the same list drawn without its glyph runs -
/// everything the text sits on, pixel for pixel (gpu::RenderParams::text).
struct Drawn {
    image::Image pixels;
    std::optional<image::Image> ground;
    DisplayList list;
};

/// `name` labels the log line.
std::optional<Drawn> draw(Scene& scene, text::FontLibrary& fonts, float scale, const std::string& name, bool withGround = false) {
    base::NonRealtime nrt;
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(nrt, options);
    if (!renderer.ok()) {
        std::fprintf(stderr, "no renderer\n");
        return std::nullopt;
    }
    renderer.value()->setGlyphRasterizer(&fonts.rasterizer());
    Drawn out;
    static_cast<void>(scene.paint(out.list));
    const auto w = static_cast<std::uint32_t>(scene.size().width * scale);
    const auto h = static_cast<std::uint32_t>(scene.size().height * scale);
    auto target = renderer.value()->createOffscreenTarget(w, h);
    if (!target.ok()) {
        std::fprintf(stderr, "no %ux%u target\n", w, h);
        return std::nullopt;
    }
    gpu::RenderParams params;
    params.scale = scale;
    params.clearColor = Color::black();
    const auto once = [&](bool text) -> std::optional<image::Image> {
        params.text = text;
        if (!renderer.value()->render(out.list, *target.value(), params).ok()) {
            std::fprintf(stderr, "render failed\n");
            return std::nullopt;
        }
        auto pixels = renderer.value()->readback(*target.value());
        return pixels.ok() ? std::optional<image::Image>(std::move(pixels.value())) : std::nullopt;
    };
    std::optional<image::Image> pixels = once(true);
    if (!pixels.has_value()) {
        return std::nullopt;
    }
    out.pixels = std::move(*pixels);
    const gpu::FrameStats stats = renderer.value()->lastFrameStats();
    if (withGround) {
        out.ground = once(false);
        if (!out.ground.has_value()) {
            return std::nullopt;
        }
    }
    std::printf("%s: %ux%u, %zu commands, %u instances, %u layers\n", name.c_str(), w, h, out.list.size(), stats.instances, stats.layers);
    return out;
}

bool save(const image::Image& pixels, const std::filesystem::path& path) {
    base::NonRealtime nrt;
    return image::savePng(nrt, base::utf8FromPath(path).c_str(), pixels).ok();
}

bool render(Scene& scene, text::FontLibrary& fonts, const std::filesystem::path& path, float scale) {
    const std::optional<Drawn> drawn = draw(scene, fonts, scale, base::utf8FromPath(path.filename()));
    return drawn.has_value() && save(drawn->pixels, path);
}

// ---- text measured against what is rendered under it (docs/VISUAL_SYSTEM.md §9) ----------------

/// A run of text against the pixels rendered under it.
struct TextOnGround {
    std::string what;    ///< what drew it: a label's words, or the kind of control that draws its own
    double median = 0.0; ///< half the ground under the text stands at least this far from it
    double tenth = 0.0;  ///< nine tenths of it at least this far: the worst tenth's edge
};

/// What drew the text at `point` (list units), for a report: the tooltip, or the topmost element
/// there - a label's own words, or the kind of control that draws its text itself.
std::string describeText(Scene& scene, Point point) {
    if (scene.tooltipVisible() && scene.tooltipRect().contains(point)) {
        return "tooltip: " + scene.tooltipText();
    }
    const Element* found = nullptr;
    const std::function<void(const Element&)> walk = [&](const Element& e) {
        if (!e.visible() || !e.sceneBounds().contains(point)) {
            return;
        }
        if (e.typeName() != "Popup") { // a popup covers the whole scene; what it holds is what shows
            found = &e;
        }
        for (const auto& child : e.children()) {
            walk(*child);
        }
    };
    walk(scene.root());
    if (found == nullptr) {
        return "?";
    }
    if (found->typeName() == "Label") {
        // The words, and the control they belong to: a tab's "Tone" is not a knob's.
        const Element* owner = found->parent();
        return static_cast<const Label*>(found)->text() + (owner != nullptr ? " (" + std::string(owner->typeName()) + ")" : "");
    }
    if (found->typeName() == "Dropdown") {
        return "dropdown: " + static_cast<const Dropdown*>(found)->selectedText();
    }
    return std::string(found->typeName());
}

/// Where each command of `list` that hides what was drawn before it lands (list units): an
/// opaque or tinted fill (at least a quarter opaque), a frosted backdrop, or an image. Soft shapes -
/// shadows, glows - hide nothing.
struct Cover {
    std::size_t index;
    Rect bounds;
};
std::vector<Cover> covers(const DisplayList& list) {
    std::vector<Cover> out;
    const auto commands = list.commands();
    for (std::size_t i = 0; i < commands.size(); ++i) {
        const Command& c = commands[i];
        const Transform& t = list.transforms()[c.transform];
        const auto hides = [&] {
            const Paint& paint = list.paints()[c.paint];
            return paint.isOpaque() || (paint.kind == PaintKind::Solid && paint.color.a >= 0.25f);
        };
        Rect bounds;
        switch (c.kind) {
        case CommandKind::FillRect:
            if (hides()) {
                bounds = t.mapBounds(list.rects()[c.geometry]);
            }
            break;
        case CommandKind::FillRoundedRect:
            if (hides()) {
                bounds = t.mapBounds(list.roundedRects()[c.geometry].rect);
            }
            break;
        case CommandKind::FillPath:
            if (hides()) {
                const PathView path = list.path(c.geometry);
                if (!path.points.empty()) {
                    Rect r{path.points[0].x, path.points[0].y, 0.0f, 0.0f};
                    for (const Point p : path.points) {
                        r = Rect::fromLTRB(std::min(r.x, p.x), std::min(r.y, p.y), std::max(r.right(), p.x), std::max(r.bottom(), p.y));
                    }
                    bounds = t.mapBounds(r);
                }
            }
            break;
        case CommandKind::Backdrop:
            bounds = t.mapBounds(list.backdrops()[c.geometry].shape.rect);
            break;
        case CommandKind::DrawImage:
            bounds = list.images()[c.geometry].bounds;
            break;
        default:
            break;
        }
        bounds = bounds.intersection(c.clip);
        if (!bounds.isEmpty()) {
            out.push_back({i, bounds});
        }
    }
    return out;
}

/// Every run of text `drawn` holds, against what is rendered under it: each glyph's body - from its
/// origin on the baseline, half its size across and seven tenths up - taken in the ground render.
/// A glyph at least half covered by something drawn after it (an open menu, a tooltip, glass over
/// it) is hidden and not measured; a run with none left is reported as hidden, not measured.
std::vector<TextOnGround> textOnGround(const Drawn& drawn, Scene& scene, float scale, std::size_t& hidden) {
    std::vector<TextOnGround> out;
    hidden = 0;
    if (!drawn.ground.has_value()) {
        return out;
    }
    const image::Image& ground = *drawn.ground;
    const DisplayList& list = drawn.list;
    const std::vector<Cover> hiders = covers(list);
    const auto clampTo = [](float v, std::uint32_t size) { return static_cast<std::uint32_t>(std::clamp(v, 0.0f, static_cast<float>(size))); };
    const auto colourAt = [](const image::Image& image, std::uint32_t x, std::uint32_t y) {
        const std::uint8_t* p = image.pixel(x, y);
        return Color(static_cast<float>(p[0]) / 255.0f, static_cast<float>(p[1]) / 255.0f, static_cast<float>(p[2]) / 255.0f);
    };
    std::vector<double> samples;
    const auto commands = list.commands();
    for (std::size_t index = 0; index < commands.size(); ++index) {
        const Command& c = commands[index];
        if (c.kind != CommandKind::DrawGlyphs) {
            continue;
        }
        const GlyphRunRange& range = list.glyphRuns()[c.geometry];
        if (range.count == 0) {
            continue;
        }
        const Transform& t = list.transforms()[c.transform];
        const Color ink = list.paints()[c.paint].color;
        samples.clear();
        Rect first;
        for (std::uint32_t g = range.begin; g < range.begin + range.count; ++g) {
            const Point at = list.glyphs()[g].position;
            const Rect body = t.mapBounds({at.x, at.y - 0.7f * range.sizePx, 0.5f * range.sizePx, 0.7f * range.sizePx}).intersection(c.clip);
            if (body.isEmpty()) {
                continue;
            }
            const std::uint32_t x0 = clampTo(std::floor(body.x * scale), ground.width());
            const std::uint32_t x1 = clampTo(std::ceil(body.right() * scale), ground.width());
            const std::uint32_t y0 = clampTo(std::floor(body.y * scale), ground.height());
            const std::uint32_t y1 = clampTo(std::ceil(body.bottom() * scale), ground.height());
            const float area = body.width * body.height;
            const bool beneath = std::any_of(hiders.begin(), hiders.end(), [&](const Cover& cover) {
                const Rect shared = cover.bounds.intersection(body);
                return cover.index > index && !shared.isEmpty() && shared.width * shared.height >= 0.5f * area;
            });
            if (beneath) {
                continue;
            }
            if (first.isEmpty()) {
                first = body;
            }
            // As the eyes that see each pixel closest see it: typical vision and each of the three
            // dichromacies (docs/VISUAL_SYSTEM.md §13).
            for (std::uint32_t y = y0; y < y1; ++y) {
                for (std::uint32_t x = x0; x < x1; ++x) {
                    samples.push_back(leastContrastSeen(ink, colourAt(ground, x, y)));
                }
            }
        }
        if (samples.empty()) {
            ++hidden;
            continue;
        }
        std::sort(samples.begin(), samples.end());
        out.push_back({describeText(scene, first.center()), samples[samples.size() / 2], samples[samples.size() / 10]});
    }
    return out;
}

/// The run whose text stands least far from its ground, by the worst tenth.
std::optional<TextOnGround> worstText(const std::vector<TextOnGround>& measured) {
    const auto worst = std::min_element(measured.begin(), measured.end(), [](const auto& a, const auto& b) { return a.tenth < b.tenth; });
    return worst == measured.end() ? std::nullopt : std::optional<TextOnGround>(*worst);
}

/// A theme's measured contrasts (docs/VISUAL_SYSTEM.md §9), as a row of a Markdown table: the
/// nominal pairs, the worst label as rendered, and whether the nominal pairs meet `rule`.
std::string contrastRow(std::string_view name, const Theme& theme, const visual::ReadabilityRule& rule,
                        const std::optional<TextOnGround>& rendered) {
    const visual::LookContrast c = visual::lookContrast(theme);
    char seen[200] = "-";
    if (rendered.has_value()) {
        std::snprintf(seen, sizeof(seen), "%.1f (\"%s\"; median %.1f)", rendered->tenth, rendered->what.c_str(), rendered->median);
    }
    char row[768];
    if (theme.name(look::kAll).empty()) {
        // No look: the widgets paint themselves, so only the text's figures describe what is drawn.
        std::snprintf(row, sizeof(row),
                      "| %.*s | %.1f | %.1f | - | - | - | - | - | - | - | - | - | - | - | - | - | - | - | - | - | - | %s | no look named |\n",
                      static_cast<int>(name.size()), name.data(), c.text, c.muted, seen);
        return row;
    }
    char pointer[24] = "none";
    if (c.pointer) {
        std::snprintf(pointer, sizeof(pointer), "%.1f", c.indicator);
    }
    std::snprintf(row, sizeof(row),
                  "| %.*s | %.1f | %.1f | %.1f | %.1f | %s | %.1f | %.1f | %.1f | %.1f | %.1f | %.1f | %.1f | %.1f | %.1f | %.1f | %.1f | %.1f | "
                  "%.1f | %.1f | %.1f | %s | %s |\n",
                  static_cast<int>(name.size()), name.data(), c.text, c.muted, c.lit, c.value, pointer, c.button, c.meter, c.field,
                  c.placeholder, c.tab, c.tabIdle, c.highlight, c.tooltip, c.tabShows, c.highlightShows, c.popup, c.popupMuted, c.row,
                  c.rowMuted, c.scrollbar, seen, !c.showsValue ? "no: the knob shows no value" : visual::meets(c, rule) ? "yes" : "no");
    return row;
}

/// The figures are for the eyes that see each pair closest (docs/VISUAL_SYSTEM.md §13); the two
/// state marks are CIEDE2000 differences.
std::string contrastHeader(std::string_view rule) {
    return "| | Text | Muted | Lit on panel | Lit on unlit | Pointer | Button label | Meter | Field text | Placeholder | Tab | Idle tab | "
           "Highlighted row | Tooltip | Selected tab shows | Highlighted row shows | Menu on its popup | Menu, secondary | List rows | "
           "List, secondary | Scroll thumb | Text as rendered: the worst run's worst tenth | Nominal pairs meet " +
           std::string(rule) + " |\n|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n";
}

/// Theme JSON's entries, one per line, keyed by section and name ("colors.border", "metrics.border").
std::vector<std::pair<std::string, std::string>> jsonEntries(const std::string& json) {
    std::vector<std::pair<std::string, std::string>> entries;
    std::string section;
    for (std::size_t at = 0; at < json.size();) {
        const std::size_t end = std::min(json.find('\n', at), json.size());
        const std::string line = json.substr(at, end - at);
        at = end + 1;
        const std::size_t open = line.find('"');
        const std::size_t colon = line.find("\": ");
        if (open == std::string::npos || colon == std::string::npos || open > colon) {
            continue;
        }
        const std::string name = line.substr(open + 1, colon - open - 1);
        std::string value = line.substr(colon + 3);
        while (!value.empty() && (value.back() == ',' || value.back() == ' ' || value.back() == '\r')) {
            value.pop_back();
        }
        if (value == "{") {
            section = name;
            continue;
        }
        entries.emplace_back(section + "." + name, value);
    }
    return entries;
}

/// What visual::readable() would move in `theme` to meet `rule`, one line per token.
std::string readableMoves(const Theme& theme, const visual::ReadabilityRule& rule) {
    const auto before = jsonEntries(visual::themeJson(theme));
    const auto after = jsonEntries(visual::themeJson(visual::readable(theme, rule)));
    std::string out;
    for (const auto& [name, value] : after) {
        const auto was = std::find_if(before.begin(), before.end(), [&name](const auto& entry) { return entry.first == name; });
        if (was == before.end() || was->second != value) {
            out += "- `" + name + "`: " + (was == before.end() ? std::string("unset") : was->second) + " to " + value + "\n";
        }
    }
    return out;
}

std::string slug(std::string_view name) {
    std::string out;
    for (const char c : name) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            out.push_back(c);
        } else if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else if (!out.empty() && out.back() != '-') {
            out.push_back('-');
        }
    }
    return out;
}


std::optional<visual::System> systemNamed(std::string_view wanted) {
    for (int i = 0; i < static_cast<int>(visual::System::Count); ++i) {
        const auto system = static_cast<visual::System>(i);
        if (slug(visual::systemName(system)) == wanted) {
            return system;
        }
    }
    return std::nullopt;
}

bool writeText(const std::filesystem::path& path, const std::string& text) {
    std::FILE* file = nullptr;
#if defined(_WIN32)
    file = _wfopen(path.wstring().c_str(), L"wb");
#else
    file = std::fopen(path.string().c_str(), "wb");
#endif
    if (file == nullptr) {
        return false;
    }
    const bool ok = std::fwrite(text.data(), 1, text.size(), file) == text.size();
    return std::fclose(file) == 0 && ok;
}

/// One card drawn, saved and its text measured.
struct Measured {
    bool drawn = false;
    std::vector<TextOnGround> runs;
    std::size_t hidden = 0; ///< runs wholly under something drawn later, not measured
};

/// `spec`'s card in a scene of its own, saved to `path` and measured. With `open`, its button's
/// tooltip is up and its dropdown shows its list, so a tooltip and a menu's rows are drawn and
/// measured too. The scene takes the card's theme: a tooltip is the scene's own ink.
Measured drawCard(const CardSpec& spec, text::FontLibrary& fonts, float scale, const std::filesystem::path& path, bool open) {
    Scene scene;
    scene.setFonts(&fonts);
    scene.setSize(kCard);
    if (spec.theme != nullptr) {
        scene.setTheme(*spec.theme);
    }
    const CardParts parts = card(scene.root(), spec, {0.0f, 0.0f});
    if (open) {
        scene.layoutIfNeeded();
        static_cast<void>(scene.frame(0.0));
        PointerEvent rest;
        rest.kind = PointerKind::Move;
        rest.scenePosition = parts.reset->sceneBounds().center();
        scene.pointer(rest);
        static_cast<void>(scene.frame(1.0)); // past the tooltip's delay
        parts.mode->open();
    }
    Measured m;
    const std::optional<Drawn> drawn = draw(scene, fonts, scale, base::utf8FromPath(path.filename()), true);
    if (!drawn.has_value() || !save(drawn->pixels, path)) {
        return m;
    }
    m.drawn = true;
    m.runs = textOnGround(*drawn, scene, scale, m.hidden);
    if (open && !scene.tooltipVisible()) {
        std::fprintf(stderr, "%s: the tooltip did not show\n", spec.title.c_str());
        m.drawn = false;
    }
    return m;
}

/// A closed card draws twenty runs of text: a title and a note, three tabs, three knobs' names and
/// values, two switches, a button, "Mix", a dropdown's choice, a field's placeholder, and the three
/// rows a list shows, its title among them. An open one adds three menu rows and a tooltip, and
/// some of the card's own go under them. Fewer measured would pass what was never looked at.
constexpr std::size_t kClosedRuns = 20;
constexpr std::size_t kOpenRuns = kClosedRuns + 4;

/// Whether every measured run of `m` reads at `least` (4.5:1, or 7:1 for a high-contrast theme) in
/// its worst tenth, with as many runs measured as the card draws; what does not is added to `weak`
/// and told on stderr.
bool readsWell(std::string_view name, const Measured& m, bool open, std::string& weak, double least = visual::kWcagAA.text) {
    bool good = m.drawn;
    const std::size_t runs = m.runs.size() + (open ? m.hidden : 0);
    if (runs < (open ? kOpenRuns : kClosedRuns) || (!open && m.hidden != 0)) {
        std::fprintf(stderr, "%.*s%s: measured %zu runs of text (%zu hidden)\n", static_cast<int>(name.size()), name.data(), open ? " open" : "",
                     m.runs.size(), m.hidden);
        good = false;
    }
    for (const TextOnGround& text : m.runs) {
        if (text.tenth < least) {
            char line[300];
            std::snprintf(line, sizeof(line), "- %.*s%s: \"%s\" %.2f in its worst tenth (median %.2f)\n", static_cast<int>(name.size()),
                          name.data(), open ? " (open)" : "", text.what.c_str(), text.tenth, text.median);
            weak += line;
            std::fprintf(stderr, "%s", line + 2);
            good = false;
        }
    }
    return good;
}

// --live: one system's editor in a window, its theme reloaded from `file` whenever the file is
// saved. The file starts as the system's own tokens, so any of them can be changed and seen at
// once, without building anything (docs/VISUAL_SYSTEM.md §8).
int live(visual::System system, const std::filesystem::path& file) {
    base::NonRealtime nrt;
    platform::prepareThread();
    auto fonts = text::FontLibrary::create(nrt);
    auto renderer = gpu::Renderer::create(nrt, {});
    if (!fonts.ok() || !renderer.ok()) {
        std::fprintf(stderr, "no fonts or no renderer\n");
        return 1;
    }
    renderer.value()->setGlyphRasterizer(&fonts.value()->rasterizer());
    const Theme base = visual::systemTheme(system);
    std::error_code error;
    const std::string name = base::utf8FromPath(file);
    if (!std::filesystem::exists(file, error)) {
        if (!writeText(file, visual::themeJson(base))) {
            std::fprintf(stderr, "cannot write %s\n", name.c_str());
            return 1;
        }
        std::printf("wrote %s: change any token and save; the window follows\n", name.c_str());
    }
    Scene scene;
    scene.setFonts(fonts.value().get());
    scene.setSize(kCard);
    scene.setTheme(base);
    CardSpec spec;
    spec.title = std::string(visual::systemName(system));
    spec.note = "live: " + base::utf8FromPath(file.filename());
    spec.system = system;
    card(scene.root(), spec, {0.0f, 0.0f});
    ThemeReloader reloader(nrt, scene, name, base);
    static_cast<void>(reloader.reload());
    platform::WindowOptions options;
    const std::string title = "Keel look - " + spec.title;
    options.title = title.c_str();
    options.size = {kCard.width * 1.5f, kCard.height * 1.5f};
    options.contentSize = kCard;
    options.tickIntervalMs = 200;
    auto window = platform::Window::create(nrt, options, scene, *renderer.value());
    if (!window.ok()) {
        std::fprintf(stderr, "no window\n");
        return 1;
    }
    struct Watcher final : platform::WindowListener {
        ThemeReloader* reloader = nullptr;
        std::string shown;
        void onTick(platform::Window&) override {
            if (reloader->poll()) {
                std::printf("reloaded (%u)\n", reloader->reloadCount());
            } else if (!reloader->lastError().empty() && reloader->lastError() != shown) {
                shown = reloader->lastError();
                std::printf("kept the last good theme: %s\n", shown.c_str());
            }
        }
    } watcher;
    watcher.reloader = &reloader;
    window.value()->setListener(&watcher);
    platform::runUntilClosed(*window.value());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::filesystem::path out;
    float scale = 2.0f;
    int generate = 0;
    bool high = false;
    std::uint32_t seed = 1;
    std::string liveSystem;
    std::filesystem::path liveFile;
    std::string exportSystem;
    std::filesystem::path exportFile;
    bool exploring = false;
    bool vision = false;
    std::string exploreSystem;
    std::filesystem::path exploreCheckDirectory;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--colour-vision") {
            vision = true;
        } else if (arg == "--explore") {
            exploring = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                exploreSystem = argv[++i];
            }
        } else if (arg == "--explore-check" && i + 1 < argc) {
            exploreCheckDirectory = base::pathFromUtf8(argv[++i]);
        } else if (arg == "--out" && i + 1 < argc) {
            out = base::pathFromUtf8(argv[++i]);
        } else if (arg == "--scale" && i + 1 < argc) {
            scale = static_cast<float>(std::atof(argv[++i]));
        } else if (arg == "--high-contrast") {
            high = true;
        } else if (arg == "--generate" && i + 1 < argc) {
            generate = std::clamp(std::atoi(argv[++i]), 0, 200);
        } else if (arg == "--seed" && i + 1 < argc) {
            seed = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (arg == "--live" && i + 1 < argc) {
            liveSystem = argv[++i];
        } else if (arg == "--theme" && i + 1 < argc) {
            liveFile = base::pathFromUtf8(argv[++i]);
        } else if (arg == "--export" && i + 2 < argc) {
            exportSystem = argv[++i];
            exportFile = base::pathFromUtf8(argv[++i]);
        }
    }
    if (!exploreCheckDirectory.empty()) {
        return showcase::exploreCheck(exploreCheckDirectory);
    }
    if (exploring) {
        std::optional<visual::System> system;
        if (!exploreSystem.empty()) {
            system = systemNamed(exploreSystem);
            if (!system.has_value()) {
                std::fprintf(stderr, "no system called %s (use the file names' slugs: neon, retro-laboratory, ...)\n", exploreSystem.c_str());
                return 2;
            }
        }
        return showcase::explore(system, liveFile);
    }
    if (!exportSystem.empty()) {
        const std::optional<visual::System> system = systemNamed(exportSystem);
        if (!system.has_value()) {
            std::fprintf(stderr, "no system called %s\n", exportSystem.c_str());
            return 2;
        }
        return writeText(exportFile, visual::themeJson(visual::systemTheme(*system))) ? 0 : 1;
    }
    if (!liveSystem.empty()) {
        const std::optional<visual::System> system = systemNamed(liveSystem);
        if (!system.has_value()) {
            std::fprintf(stderr, "no system called %s (use the file names' slugs: neon, retro-laboratory, ...)\n", liveSystem.c_str());
            return 2;
        }
        return live(*system, liveFile.empty() ? base::pathFromUtf8("keel-look-" + liveSystem + ".json") : liveFile);
    }
    if (out.empty() || !(scale > 0.0f && scale <= 4.0f)) {
        std::fprintf(stderr,
                     "usage: keel-visual-showcase --out <directory> [--scale <0..4>] [--high-contrast | --generate <count> [--seed <n>]]\n"
                     "       keel-visual-showcase --out <directory> --colour-vision [--scale <0..4>] [--high-contrast | --generate <count>]\n"
                     "       keel-visual-showcase --explore [<system>] [--theme <file.json>]\n"
                     "       keel-visual-showcase --explore-check <directory>\n"
                     "       keel-visual-showcase --live <system> [--theme <file.json>]\n"
                     "       keel-visual-showcase --export <system> <file.json>\n");
        return 2;
    }
    std::error_code error;
    std::filesystem::create_directories(out, error);
    if (vision) {
        // --colour-vision (docs/VISUAL_SYSTEM.md §13): every state of the card, for every kind of
        // eyes, in the systems, the systems made high-contrast, or generated concepts.
        std::vector<visual::Concept> concepts;
        std::vector<Theme> themes;
        std::vector<showcase::Subject> subjects;
        if (generate > 0) {
            for (int i = 0; i < generate; ++i) {
                concepts.push_back(visual::generateSystem(seed + static_cast<std::uint32_t>(i)));
            }
            for (const visual::Concept& c : concepts) {
                subjects.push_back({c.name, &c.theme, std::nullopt});
            }
        } else {
            for (int i = 0; i < static_cast<int>(visual::System::Count); ++i) {
                const Theme system = visual::systemTheme(static_cast<visual::System>(i));
                themes.push_back(high ? visual::highContrast(system) : system);
            }
            for (int i = 0; i < static_cast<int>(visual::System::Count); ++i) {
                const auto system = static_cast<visual::System>(i);
                subjects.push_back({std::string(visual::systemName(system)), &themes[static_cast<std::size_t>(i)], system});
            }
        }
        const bool reads = showcase::checkColourVision(subjects, out, scale);
        if (!reads) {
            std::fprintf(stderr, "a state does not read for every kind of eyes: see %s\n", base::utf8FromPath(out / "colour-vision.md").c_str());
        }
        return reads ? 0 : 1;
    }
    base::NonRealtime nrt;
    auto fonts = text::FontLibrary::create(nrt);
    if (!fonts.ok()) {
        std::fprintf(stderr, "no fonts\n");
        return 1;
    }
    bool ok = true;
    constexpr int kColumns = 6;
    if (generate > 0) {
        // Generated concepts: a card, a theme file and a written pitch for each, and an atlas of all.
        std::filesystem::create_directories(out / "concepts", error);
        std::vector<visual::Concept> concepts;
        std::string pitches;
        std::string contrasts = contrastHeader("the generator's rule");
        std::string weakText;
        bool readableOk = true;
        for (int i = 0; i < generate; ++i) {
            concepts.push_back(visual::generateSystem(seed + static_cast<std::uint32_t>(i)));
            const visual::Concept& c = concepts.back();
            char stem[96];
            std::snprintf(stem, sizeof(stem), "%02d-%s", i, slug(c.name).c_str());
            ok = writeText(out / "concepts" / (std::string(stem) + ".json"), visual::themeJson(c.theme)) && ok;
            std::string lines = "- " + c.description;
            for (std::size_t at = lines.find('\n'); at != std::string::npos; at = lines.find('\n', at + 3)) {
                lines.replace(at, 1, "\n- ");
            }
            pitches += "## " + c.name + "  (seed " + std::to_string(seed + static_cast<std::uint32_t>(i)) + ")\n\n" + lines + "\n\n";
            CardSpec spec;
            spec.title = c.name;
            spec.note = c.description.substr(0, c.description.find('\n'));
            spec.theme = &c.theme;
            // Measured as the systems are, closed and with the menu open and a tooltip showing, and
            // held to the same: a concept whose words do not read fails the run.
            const Measured closed = drawCard(spec, *fonts.value(), scale, out / "concepts" / (std::string(stem) + ".png"), false);
            const Measured opened = drawCard(spec, *fonts.value(), scale, out / "concepts" / (std::string(stem) + "-open.png"), true);
            ok = closed.drawn && opened.drawn && ok;
            readableOk = readsWell(c.name, closed, false, weakText) && readableOk;
            readableOk = readsWell(c.name, opened, true, weakText) && readableOk;
            std::vector<TextOnGround> both = closed.runs;
            both.insert(both.end(), opened.runs.begin(), opened.runs.end());
            contrasts += contrastRow(c.name, c.theme, visual::ReadabilityRule{}, worstText(both));
        }
        ok = writeText(out / "concepts" / "concepts.md",
                       "# Generated visual concepts\n\n" + pitches + "## Measured contrast (docs/VISUAL_SYSTEM.md §9)\n\n" + contrasts +
                           (weakText.empty() ? std::string("\nEvery run of text, open and closed, stands at least 4.5:1 from nine tenths of its "
                                                           "rendered ground.\n")
                                             : "\n## Text below 4.5:1 on its rendered ground\n\n" + weakText)) &&
             ok;
        ok = readableOk && ok;
        Scene scene;
        scene.setFonts(fonts.value().get());
        scene.setSize({kCard.width * kColumns, kCard.height * static_cast<float>((generate + kColumns - 1) / kColumns)});
        for (int i = 0; i < generate; ++i) {
            CardSpec spec;
            spec.title = concepts[static_cast<std::size_t>(i)].name;
            spec.note = concepts[static_cast<std::size_t>(i)].description.substr(0, concepts[static_cast<std::size_t>(i)].description.find('\n'));
            spec.theme = &concepts[static_cast<std::size_t>(i)].theme;
            card(scene.root(), spec, {kCard.width * static_cast<float>(i % kColumns), kCard.height * static_cast<float>(i / kColumns)});
        }
        ok = render(scene, *fonts.value(), out / "concepts.png", 1.0f) && ok;
        return ok ? 0 : 1;
    }
    constexpr int kSystems = static_cast<int>(visual::System::Count);
    // --high-contrast: each system as visual::highContrast makes it (docs/VISUAL_SYSTEM.md §11),
    // held to its rule: every word at 7:1 on its pixels.
    const visual::ReadabilityRule& rule = high ? visual::kHighContrast : visual::kWcagAA;
    const char* ruleName = high ? "the high-contrast rule" : "WCAG AA";
    std::vector<Theme> themes;
    themes.reserve(kSystems);
    for (int i = 0; i < kSystems; ++i) {
        const Theme system = visual::systemTheme(static_cast<visual::System>(i));
        themes.push_back(high ? visual::highContrast(system) : system);
    }
    const auto specFor = [&](int i) {
        CardSpec spec;
        spec.title = std::string(visual::systemName(static_cast<visual::System>(i)));
        if (high) {
            spec.note = "high contrast: same controls, same values";
        }
        spec.theme = &themes[static_cast<std::size_t>(i)];
        spec.system = static_cast<visual::System>(i);
        return spec;
    };
    // Every system must read (docs/VISUAL_SYSTEM.md §9): its look's colours at WCAG AA, and every
    // run of text at 4.5:1 from nine tenths of what is rendered under it; made high-contrast, at its
    // own rule and 7:1. A system that does not fails this run, and so the build's test of it.
    std::string contrasts = contrastHeader(ruleName);
    std::string moves;
    std::string weakText;
    bool readableOk = true;
    for (int i = 0; i < kSystems; ++i) {
        const std::string_view name = visual::systemName(static_cast<visual::System>(i));
        const Theme& theme = themes[static_cast<std::size_t>(i)];
        char file[96];
        std::snprintf(file, sizeof(file), "%02d-%s.png", i, slug(name).c_str());
        const Measured closed = drawCard(specFor(i), *fonts.value(), scale, out / file, false);
        std::snprintf(file, sizeof(file), "%02d-%s-open.png", i, slug(name).c_str());
        const Measured opened = drawCard(specFor(i), *fonts.value(), scale, out / file, true);
        ok = closed.drawn && opened.drawn && ok;
        readableOk = readsWell(name, closed, false, weakText, rule.text) && readableOk;
        readableOk = readsWell(name, opened, true, weakText, rule.text) && readableOk;
        std::vector<TextOnGround> both = closed.runs;
        both.insert(both.end(), opened.runs.begin(), opened.runs.end());
        contrasts += contrastRow(name, theme, rule, worstText(both));
        if (!theme.name(look::kAll).empty() && !visual::meets(visual::lookContrast(theme), rule)) {
            moves += "### " + std::string(name) + "\n\n" + readableMoves(theme, rule) + "\n";
            std::fprintf(stderr, "%.*s: the look's colours fall short of %s (contrast.md)\n", static_cast<int>(name.size()), name.data(), ruleName);
            readableOk = false;
        }
    }
    char least[16];
    std::snprintf(least, sizeof(least), "%.1f", rule.text);
    ok = writeText(out / "contrast.md",
                   "# Measured contrast (docs/VISUAL_SYSTEM.md §9)\n\n" + contrasts +
                       (weakText.empty() ? "\nEvery run of text, open and closed, stands at least " + std::string(least) +
                                               ":1 from nine tenths of its rendered ground.\n"
                                         : "\n## Text below " + std::string(least) + ":1 on its rendered ground\n\n" + weakText) +
                       (moves.empty() ? std::string() : "\n## What visual::readable() would move to meet " + std::string(ruleName) + "\n\n" + moves)) &&
         ok;
    {
        Scene scene;
        scene.setFonts(fonts.value().get());
        scene.setSize({kCard.width * kColumns, kCard.height * static_cast<float>((kSystems + kColumns - 1) / kColumns)});
        for (int i = 0; i < kSystems; ++i) {
            card(scene.root(), specFor(i), {kCard.width * static_cast<float>(i % kColumns), kCard.height * static_cast<float>(i / kColumns)});
        }
        ok = render(scene, *fonts.value(), out / "atlas.png", 1.0f) && ok;
    }
    if (!high) { // the parts are the same parts in high contrast; the sheet is the look's vocabulary
        Scene scene;
        scene.setFonts(fonts.value().get());
        scene.setSize({1290.0f, 1060.0f});
        variants(scene.root(), scene.size());
        ok = render(scene, *fonts.value(), out / "variants.png", scale) && ok;
    }
    if (!readableOk) {
        std::fprintf(stderr, "a system does not read: see %s\n", base::utf8FromPath(out / "contrast.md").c_str());
    }
    return ok && readableOk ? 0 : 1;
}
