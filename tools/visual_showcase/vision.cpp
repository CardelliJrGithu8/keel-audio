#include "vision.hpp"

#include "card.hpp"

#include <keel/base/path.hpp>
#include <keel/image/image.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/paint/color_vision.hpp>
#include <keel/ui/text/font.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/menu.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>

namespace keel::showcase {

namespace {

using namespace keel::ui;

constexpr std::array<ColorVision, kColorVisionCount> kVisions{ColorVision::Typical, ColorVision::Protanopia, ColorVision::Deuteranopia,
                                                              ColorVision::Tritanopia};

/// How far two states must stand apart in light where they differ: WCAG 2's 3:1 for a state shown by
/// more than hue (success criteria 1.4.1 and 1.4.11). A state that does reads for every eye there is.
constexpr double kApart = 3.0;

/// How far apart in colour two states must look where they differ, for a state shown by hue: a
/// CIEDE2000 difference of 10, plainly another colour side by side. Typical eyes see a pale blue
/// highlight on white this far apart while the two stand 1.5:1 in light; whether a dichromat does is
/// what simulating them answers.
constexpr double kColourApart = 10.0;

/// How much must stand that far apart for a state to read: a mark 2 dips by 6, the size of a menu's
/// tick at its thinnest. A state that changes less than that, in light and in colour, for some kind
/// of eyes, is hidden from them.
constexpr double kMarkArea = 12.0;

/// The states the card is drawn in. Closed is the card as card() builds it; Changed moves every value
/// and selection and focuses the button; Typing focuses the text field; the three Menu states open
/// the dropdown's list on its choice, move the highlight two rows down, or check the next choice;
/// Scrolled scrolls the list two rows down and changes nothing else.
enum class Variant { Closed, Changed, Typing, Menu, MenuHighlight, MenuCheck, Scrolled };

/// One state compared between two variants, over one region of the card.
struct StateCheck {
    const char* what;
    Variant from;
    Variant to;
    std::vector<Rect> regions; ///< scene coordinates
};

/// What a check found for one kind of eyes: the areas changing by kApart or more in light and by
/// kColourApart or more in colour, and the most any pixel changed in light.
struct Seen {
    double light = 0.0;
    double colour = 0.0;
    double most = 1.0;
    [[nodiscard]] bool reads() const noexcept { return light >= kMarkArea || colour >= kMarkArea; }
};

struct Renderer {
    base::NonRealtime nrt;
    std::unique_ptr<text::FontLibrary> fonts;
    std::unique_ptr<gpu::Renderer> gpu;

    bool ready() const noexcept { return fonts != nullptr && gpu != nullptr; }

    std::optional<image::Image> render(Scene& scene, float scale) {
        DisplayList list;
        static_cast<void>(scene.paint(list));
        const auto w = static_cast<std::uint32_t>(scene.size().width * scale);
        const auto h = static_cast<std::uint32_t>(scene.size().height * scale);
        auto target = gpu->createOffscreenTarget(w, h);
        if (!target.ok()) {
            return std::nullopt;
        }
        gpu::RenderParams params;
        params.scale = scale;
        params.clearColor = Color::black();
        if (!gpu->render(list, *target.value(), params).ok()) {
            return std::nullopt;
        }
        auto pixels = gpu->readback(*target.value());
        return pixels.ok() ? std::optional<image::Image>(std::move(pixels.value())) : std::nullopt;
    }
};

/// The card in `variant`, settled: switches at the end of their travel and meters held where set.
void apply(Scene& scene, const CardParts& parts, Variant variant) {
    scene.layoutIfNeeded();
    double now = 0.0;
    static_cast<void>(scene.frame(now));
    // Every frame steps a tenth of a second at most.
    const auto settle = [&](int tenths) {
        for (int step = 0; step < tenths; ++step) {
            now += 0.1;
            static_cast<void>(scene.frame(now));
        }
    };
    switch (variant) {
    case Variant::Closed:
        break;
    case Variant::Changed: {
        parts.tabs->setSelected(1);
        parts.knobs[0]->setValue(0.62f);
        parts.knobs[1]->setValue(0.30f);
        parts.knobs[2]->setValue(0.30f);
        parts.active->setChecked(false);
        parts.sync->setChecked(true);
        parts.mix->setValue(0.22f);
        // A meter rises at once and falls by its ballistics: let both pairs fall to nothing, then
        // set them well below where the card holds them - several segments, dots or cells lower.
        for (Meter* meter : {parts.levels, parts.out}) {
            meter->setBallistics(1000.0f, 0.0f);
            meter->setAnimating(true);
        }
        settle(3);
        const std::array<float, 2> levels{0.25f, 0.12f};
        parts.levels->setLevels(levels);
        parts.levels->setAnimating(false);
        const std::array<float, 2> out{0.2f, 0.35f};
        parts.out->setLevels(out);
        parts.out->setAnimating(false);
        parts.presets->setSelected(2);
        scene.setFocus(parts.reset);
        break;
    }
    case Variant::Scrolled:
        parts.presets->setScrollOffset(2.0f * parts.presets->rowHeight());
        break;
    case Variant::Typing:
        scene.setFocus(parts.name);
        break;
    case Variant::Menu:
    case Variant::MenuHighlight:
    case Variant::MenuCheck:
        if (variant == Variant::MenuCheck) {
            parts.mode->setSelected(1);
        }
        parts.mode->open();
        scene.layoutIfNeeded();
        parts.mode->menu()->setHighlighted(variant == Variant::MenuHighlight ? std::size_t{2} : std::size_t{0});
        break;
    }
    settle(12); // a switch slides for a tenth of a second or so
    scene.layoutIfNeeded();
}

/// A fresh scene holding `subject`'s card in `variant`, and the card's parts.
struct Built {
    std::unique_ptr<Scene> scene;
    CardParts parts;
};

Built build(const Subject& subject, Variant variant, text::FontLibrary& fonts) {
    Built b;
    b.scene = std::make_unique<Scene>();
    b.scene->setFonts(&fonts);
    b.scene->setSize(kCard);
    if (subject.theme != nullptr) {
        b.scene->setTheme(*subject.theme);
    }
    CardSpec spec;
    spec.title = subject.name;
    spec.theme = subject.theme;
    spec.system = subject.system;
    b.parts = card(b.scene->root(), spec, {0.0f, 0.0f});
    apply(*b.scene, b.parts, variant);
    return b;
}

Rect grown(Rect r, float by) { return r.outset(by, by); }

/// Where an item of the dropdown's open menu lies, in scene coordinates.
Rect row(const CardParts& parts, std::size_t index) {
    const Menu* menu = parts.mode->menu();
    const Rect local = menu->itemRect(index);
    const Rect at = menu->sceneBounds();
    return {at.x + local.x, at.y + local.y, local.width, local.height};
}

/// Where a row of the card's list lies, in scene coordinates, short of its scroll bar.
Rect listRow(const CardParts& parts, std::size_t index) {
    const Rect local = parts.presets->rowRect(index);
    const Rect at = parts.presets->sceneBounds();
    return {at.x + local.x, at.y + local.y, local.width - ListView::kScrollbarWidth - 4.0f, local.height};
}

/// Where the list's scroll bar runs, in scene coordinates: its track, all of it.
Rect listBar(const CardParts& parts) {
    const Rect at = parts.presets->sceneBounds();
    return {at.right() - ListView::kScrollbarWidth - 2.0f, at.y + 2.0f, ListView::kScrollbarWidth, at.height - 4.0f};
}

/// Every state the card shows, each over the parts of the card it changes. A focus ring lies a few
/// dips outside its control. The open menu's rows come from the card with the menu open.
std::vector<StateCheck> checks(const CardParts& closed, const CardParts& open) {
    constexpr float kRing = 5.0f;
    const auto around = [](const Element* e, float by) { return grown(e->sceneBounds(), by); };
    std::vector<StateCheck> out;
    out.push_back({"the selected tab", Variant::Closed, Variant::Changed, {around(closed.tabs, 2.0f)}});
    out.push_back({"Drive's value", Variant::Closed, Variant::Changed, {around(closed.knobs[0], 2.0f)}});
    out.push_back({"Tone's value", Variant::Closed, Variant::Changed, {around(closed.knobs[1], 2.0f)}});
    out.push_back({"Width's value, either side of centre", Variant::Closed, Variant::Changed, {around(closed.knobs[2], 2.0f)}});
    out.push_back({"a switch turned off", Variant::Closed, Variant::Changed, {around(closed.active, 2.0f)}});
    out.push_back({"a switch turned on", Variant::Closed, Variant::Changed, {around(closed.sync, 2.0f)}});
    out.push_back({"the slider's value", Variant::Closed, Variant::Changed, {around(closed.mix, 2.0f)}});
    out.push_back({"the upright meters' levels", Variant::Closed, Variant::Changed, {around(closed.levels, 2.0f)}});
    out.push_back({"the lower meters' levels", Variant::Closed, Variant::Changed, {around(closed.out, 2.0f)}});
    out.push_back({"the button's focus", Variant::Closed, Variant::Changed, {around(closed.reset, kRing)}});
    out.push_back({"the text field's focus", Variant::Closed, Variant::Typing, {around(closed.name, kRing)}});
    out.push_back({"the menu's highlighted row", Variant::Menu, Variant::MenuHighlight, {row(open, 0), row(open, 2)}});
    out.push_back({"the menu's checked choice", Variant::Menu, Variant::MenuCheck, {row(open, 0), row(open, 1)}});
    out.push_back({"the list's chosen row", Variant::Closed, Variant::Changed, {listRow(closed, 1), listRow(closed, 2)}});
    out.push_back({"where the list's scroll bar stands", Variant::Closed, Variant::Scrolled, {grown(listBar(closed), 1.0f)}});
    return out;
}

/// What one check finds for every kind of eyes, between two drawings of the card: each pixel of the
/// regions that changed, compared as each kind of eyes sees it.
std::array<Seen, kColorVisionCount> measure(const image::Image& a, const image::Image& b, const std::vector<Rect>& regions, float scale) {
    std::array<Seen, kColorVisionCount> seen{};
    std::array<std::size_t, kColorVisionCount> light{};
    std::array<std::size_t, kColorVisionCount> colour{};
    const auto clampTo = [](float v, std::uint32_t size) { return static_cast<std::uint32_t>(std::clamp(v, 0.0f, static_cast<float>(size))); };
    for (const Rect& region : regions) {
        const std::uint32_t x0 = clampTo(std::floor(region.x * scale), a.width());
        const std::uint32_t x1 = clampTo(std::ceil(region.right() * scale), a.width());
        const std::uint32_t y0 = clampTo(std::floor(region.y * scale), a.height());
        const std::uint32_t y1 = clampTo(std::ceil(region.bottom() * scale), a.height());
        for (std::uint32_t y = y0; y < y1; ++y) {
            for (std::uint32_t x = x0; x < x1; ++x) {
                const std::uint8_t* p = a.pixel(x, y);
                const std::uint8_t* q = b.pixel(x, y);
                if (p[0] == q[0] && p[1] == q[1] && p[2] == q[2]) {
                    continue; // unchanged for every eye
                }
                const Color first = Color::rgba8(p[0], p[1], p[2]);
                const Color second = Color::rgba8(q[0], q[1], q[2]);
                for (std::size_t v = 0; v < kColorVisionCount; ++v) {
                    const double ratio = contrastSeenWith(first, second, kVisions[v]);
                    seen[v].most = std::max(seen[v].most, ratio);
                    light[v] += ratio >= kApart ? 1 : 0;
                    colour[v] += colorDifference(labOf(seenWith(first, kVisions[v])), labOf(seenWith(second, kVisions[v]))) >= kColourApart ? 1 : 0;
                }
            }
        }
    }
    const double pixel = 1.0 / (static_cast<double>(scale) * scale);
    for (std::size_t v = 0; v < kColorVisionCount; ++v) {
        seen[v].light = static_cast<double>(light[v]) * pixel;
        seen[v].colour = static_cast<double>(colour[v]) * pixel;
    }
    return seen;
}

/// `subject`'s card as each kind of eyes sees it, two by two under captions, drawn through the
/// renderer's colour-vision effect (LayerEffect::colorVision on each card).
bool sheet(const Subject& subject, Renderer& r, float scale, const std::filesystem::path& path) {
    constexpr float kGap = 12.0f;
    constexpr float kCaption = 26.0f;
    constexpr std::array<const char*, kColorVisionCount> kCaptions{"Typical colour vision", "Protanopia: no long-wavelength cones",
                                                                   "Deuteranopia: no middle-wavelength cones",
                                                                   "Tritanopia: no short-wavelength cones"};
    Scene scene;
    scene.setFonts(r.fonts.get());
    scene.setTheme(Theme::defaultDark());
    scene.setSize({kCard.width * 2.0f + kGap * 3.0f, (kCard.height + kCaption) * 2.0f + kGap * 3.0f});
    for (std::size_t v = 0; v < kColorVisionCount; ++v) {
        const float x = kGap + static_cast<float>(v % 2) * (kCard.width + kGap);
        const float y = kGap + static_cast<float>(v / 2) * (kCard.height + kCaption + kGap);
        Label& caption = scene.root().emplace<Label>(kCaptions[v]);
        place(caption, {x, y, kCard.width, kCaption - 6.0f});
        Element& lens = scene.root().emplace<Element>();
        place(lens, {x, y + kCaption, kCard.width, kCard.height});
        lens.setLayerEffect(LayerEffect::colorVision(kVisions[v]));
        CardSpec spec;
        spec.title = subject.name;
        spec.theme = subject.theme;
        spec.system = subject.system;
        static_cast<void>(card(lens, spec, {0.0f, 0.0f}));
    }
    scene.layoutIfNeeded();
    for (int step = 0; step <= 12; ++step) {
        static_cast<void>(scene.frame(0.1 * step));
    }
    const std::optional<image::Image> pixels = r.render(scene, scale);
    return pixels.has_value() && image::savePng(r.nrt, base::utf8FromPath(path).c_str(), *pixels).ok();
}

std::string slugOf(std::string_view name) {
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
    while (!out.empty() && out.back() == '-') {
        out.pop_back();
    }
    return out;
}

} // namespace

bool checkColourVision(const std::vector<Subject>& subjects, const std::filesystem::path& out, float scale) {
    Renderer r;
    if (auto fonts = text::FontLibrary::create(r.nrt); fonts.ok()) {
        r.fonts = std::move(fonts.value());
    }
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    if (auto gpu = gpu::Renderer::create(r.nrt, options); gpu.ok()) {
        r.gpu = std::move(gpu.value());
    }
    if (!r.ready()) {
        std::fprintf(stderr, "no fonts or no renderer\n");
        return false;
    }
    r.gpu->setGlyphRasterizer(&r.fonts->rasterizer());
    std::error_code error;
    std::filesystem::create_directories(out, error);

    std::string tables;
    std::string hidden;
    bool good = true;
    std::size_t byLight = 0;
    std::size_t byColour = 0;
    constexpr std::array<Variant, 7> kVariants{Variant::Closed, Variant::Changed,       Variant::Typing,  Variant::Menu,
                                               Variant::MenuHighlight, Variant::MenuCheck, Variant::Scrolled};
    for (std::size_t s = 0; s < subjects.size(); ++s) {
        const Subject& subject = subjects[s];
        std::array<Built, kVariants.size()> built;
        std::array<image::Image, kVariants.size()> drawings;
        bool drawn = true;
        for (std::size_t v = 0; v < kVariants.size(); ++v) {
            built[v] = build(subject, kVariants[v], *r.fonts);
            std::optional<image::Image> pixels = r.render(*built[v].scene, scale);
            if (!pixels.has_value()) {
                drawn = false;
                break;
            }
            drawings[v] = std::move(*pixels);
        }
        if (!drawn) {
            std::fprintf(stderr, "%s: a card did not draw\n", subject.name.c_str());
            good = false;
            continue;
        }
        tables += "### " + subject.name + "\n\n| State | Typical | Protanopia | Deuteranopia | Tritanopia |\n|---|---|---|---|---|\n";
        for (const StateCheck& check : checks(built[0].parts, built[3].parts)) {
            std::string line = "| " + std::string(check.what) + " |";
            const std::array<Seen, kColorVisionCount> found =
                measure(drawings[static_cast<std::size_t>(check.from)], drawings[static_cast<std::size_t>(check.to)], check.regions, scale);
            for (std::size_t v = 0; v < kColorVisionCount; ++v) {
                const Seen& f = found[v];
                char cell[80];
                std::snprintf(cell, sizeof(cell), " %s%.0f / %.0f%s |", f.reads() ? "" : "**", f.light, f.colour, f.reads() ? "" : "**");
                line += cell;
                byLight += f.light >= kMarkArea ? 1 : 0;
                byColour += f.light < kMarkArea && f.colour >= kMarkArea ? 1 : 0;
                if (!f.reads()) {
                    good = false;
                    char text[320];
                    std::snprintf(text, sizeof(text),
                                  "- %s: %s, for %s eyes: %.0f square dips change by 3:1 in light (the most %.1f:1), %.0f by %.0f in colour\n",
                                  subject.name.c_str(), check.what, std::string(colorVisionName(kVisions[v])).c_str(), f.light, f.most, f.colour,
                                  kColourApart);
                    hidden += text;
                    std::fprintf(stderr, "%s", text + 2);
                }
            }
            tables += line + "\n";
        }
        tables += "\n";
        char file[96];
        std::snprintf(file, sizeof(file), "%02zu-%s-seen.png", s, slugOf(subject.name).c_str());
        if (!sheet(subject, r, scale, out / file)) {
            std::fprintf(stderr, "%s: the sheet did not draw\n", subject.name.c_str());
            good = false;
        }
        std::printf("%s: checked\n", subject.name.c_str());
    }
    char summary[1024];
    std::snprintf(summary, sizeof(summary),
                  "Each state is drawn twice and compared pixel by pixel, over the parts of the card it changes, as each kind of eyes "
                  "sees the two (keel/ui/paint/color_vision.hpp). Each cell gives two areas in square dips: what changes by %.0f:1 or "
                  "more in light (WCAG 2's figure for a state), and what changes by a CIEDE2000 difference of %.0f or more in colour. "
                  "A state reads for a kind of eyes when either area reaches %.0f square dips, a mark 2 dips by 6. Of every state "
                  "for every kind of eyes, %zu read by light and %zu by colour alone.\n\n",
                  kApart, kColourApart, kMarkArea, byLight, byColour);
    std::string report = "# Colour vision (docs/VISUAL_SYSTEM.md §13)\n\n" + std::string(summary) +
                         (hidden.empty() ? std::string("Every state of every card reads for every kind of eyes.\n\n")
                                         : "## States that do not read\n\n" + hidden + "\n") +
                         "## Every state\n\n" + tables;
    std::FILE* file = nullptr;
#if defined(_WIN32)
    file = _wfopen((out / "colour-vision.md").wstring().c_str(), L"wb");
#else
    file = std::fopen((out / "colour-vision.md").string().c_str(), "wb");
#endif
    const bool written = file != nullptr && std::fwrite(report.data(), 1, report.size(), file) == report.size();
    if (file != nullptr) {
        std::fclose(file);
    }
    return good && written;
}

} // namespace keel::showcase
