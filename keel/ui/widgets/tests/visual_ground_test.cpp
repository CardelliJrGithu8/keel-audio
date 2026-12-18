// A visual system as an editor's ground (docs/VISUAL_SYSTEM.md §16):
// - every system but Classic stands on its scenery, named by an id that finds the system again;
// - a ground panel paints the scenery and its veil, pixel for pixel; a panel that is not the ground,
//   and a ground in a theme that names no look for grounds, paint as they did;
// - words, secondary text included, read at 4.5:1 and a lit part at 3:1 on every pixel of every
//   system's ground, at three sizes and at 200 %, for every kind of eyes;
// - a ground records without allocating once its scratch has grown;
// - high contrast takes the scenery away, and a theme's JSON carries the ground.

#include <keel/base/rt_guard.hpp>
#include <keel/image/image.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/core/visual_design.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/paint/color_vision.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/looks.hpp>
#include <keel/ui/widgets/visual_systems.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

void fill(Element& e, Size size) {
    LayoutStyle& l = e.layoutStyle();
    l.position = Positioning::Absolute;
    l.offset = {0.0f, 0.0f};
    l.width = size.width;
    l.height = size.height;
}

/// What a ground in `theme` should be, painted by hand: the scenery its theme names, then the veil.
class Expected final : public Element {
public:
    explicit Expected(visual::System system) : system_(system) {}
    void paint(Painter& painter) override {
        const Rect b = localBounds();
        painter.save();
        painter.clipRect(b);
        visual::paintScenery(painter, b, system_);
        painter.restore();
        const float amount = theme().metric(visual::kVeilAmount, 0.0f);
        if (amount > 0.0f) {
            painter.fillRect(b, theme().color(visual::kVeil, theme().color(theme::kColorBackground)).withAlpha(amount));
        }
    }

private:
    visual::System system_;
};

std::unique_ptr<gpu::Renderer> softwareRenderer(const base::NonRealtime& nrt) {
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(nrt, options);
    return renderer.ok() ? std::move(renderer.value()) : nullptr;
}

/// The scene rendered at `scale`, each pixel as 0xRRGGBB; empty if the renderer fails.
std::vector<std::uint32_t> render(gpu::Renderer& renderer, Scene& scene, float scale = 1.0f) {
    DisplayList list;
    static_cast<void>(scene.paint(list));
    const auto w = static_cast<std::uint32_t>(scene.size().width * scale);
    const auto h = static_cast<std::uint32_t>(scene.size().height * scale);
    auto target = renderer.createOffscreenTarget(w, h);
    if (!target.ok()) {
        return {};
    }
    gpu::RenderParams params;
    params.scale = scale;
    params.clearColor = Color::black();
    if (!renderer.render(list, *target.value(), params).ok()) {
        return {};
    }
    auto pixels = renderer.readback(*target.value());
    if (!pixels.ok()) {
        return {};
    }
    std::vector<std::uint32_t> out;
    out.reserve(static_cast<std::size_t>(w) * h);
    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::uint8_t* p = pixels.value().pixel(x, y);
            out.push_back((static_cast<std::uint32_t>(p[0]) << 16) | (static_cast<std::uint32_t>(p[1]) << 8) | p[2]);
        }
    }
    return out;
}

/// A scene of `size` in `theme` holding one panel over all of it, the ground or not.
std::vector<std::uint32_t> renderPanel(gpu::Renderer& renderer, const Theme& theme, Size size, bool ground, float scale = 1.0f) {
    Scene scene;
    scene.setSize(size);
    scene.setTheme(theme);
    Panel& panel = scene.root().emplace<Panel>();
    panel.setBorder(false);
    panel.setRadius(0.0f);
    panel.setBackground(theme::kColorBackground);
    panel.setGround(ground);
    fill(panel, size);
    return render(renderer, scene, scale);
}

/// `theme` without anything it says about grounds.
Theme withoutGround(Theme theme) {
    theme.setName(look::kGround, "");
    theme.setName(visual::kScenery, "");
    return theme;
}

} // namespace

KEEL_TEST(ui_every_system_but_classic_stands_on_its_scenery) {
    base::NonRealtime nrt;
    const std::unique_ptr<gpu::Renderer> renderer = softwareRenderer(nrt);
    KEEL_REQUIRE(renderer != nullptr);
    std::set<std::string_view> ids;
    const Size size{360.0f, 240.0f};
    for (int i = 0; i < static_cast<int>(visual::System::Count); ++i) {
        const auto system = static_cast<visual::System>(i);
        const std::string_view id = visual::systemId(system);
        ids.insert(id);
        KEEL_CHECK(visual::systemWithId(id) == system);
        const Theme theme = visual::systemTheme(system);
        if (system == visual::System::Classic) {
            KEEL_CHECK(theme.name(look::kGround).empty());
            continue;
        }
        KEEL_CHECK(theme.name(look::kGround) == visual::kSceneryLook);
        KEEL_CHECK(theme.name(visual::kScenery) == id);
        const float amount = theme.metric(visual::kVeilAmount, 0.0f);
        KEEL_CHECK(amount >= 0.0f && amount <= 0.8f);

        // The ground is the scenery and its veil, pixel for pixel.
        Scene expected;
        expected.setSize(size);
        expected.setTheme(theme);
        fill(expected.root().emplace<Expected>(system), size);
        const std::vector<std::uint32_t> drawn = renderPanel(*renderer, theme, size, true);
        const std::vector<std::uint32_t> wanted = render(*renderer, expected);
        KEEL_REQUIRE(!drawn.empty());
        KEEL_CHECK(drawn == wanted);
        // It differs from the panel the look would otherwise draw there.
        KEEL_CHECK(drawn != renderPanel(*renderer, theme, size, false));
        // A panel that is not the ground pays the ground's tokens no heed.
        KEEL_CHECK(renderPanel(*renderer, theme, size, false) == renderPanel(*renderer, withoutGround(theme), size, false));
        std::printf("    %-18s %-11.*s veil %.2f\n", std::string(visual::systemName(system)).c_str(), static_cast<int>(id.size()), id.data(),
                    static_cast<double>(amount));
    }
    KEEL_CHECK_EQ(ids.size(), static_cast<std::size_t>(visual::System::Count));
    // Ids are what a person's choice keeps: exact, lower case.
    KEEL_CHECK(!visual::systemWithId("Toy").has_value());
    KEEL_CHECK(!visual::systemWithId("").has_value());
    KEEL_CHECK(!visual::systemWithId("toy ").has_value());
}

KEEL_TEST(ui_a_ground_no_look_paints_is_painted_as_any_panel) {
    // Keel's own themes name no look for grounds, and a system's "look.all" does not cover one: a
    // product's own look, written before grounds, is never asked to paint one.
    base::NonRealtime nrt;
    const std::unique_ptr<gpu::Renderer> renderer = softwareRenderer(nrt);
    KEEL_REQUIRE(renderer != nullptr);
    const Size size{240.0f, 160.0f};
    for (const Theme& theme : {Theme::defaultDark(), Theme::defaultLight(), visual::systemTheme(visual::System::Classic),
                               withoutGround(visual::systemTheme(visual::System::Glass))}) {
        const std::vector<std::uint32_t> ground = renderPanel(*renderer, theme, size, true);
        KEEL_REQUIRE(!ground.empty());
        KEEL_CHECK(ground == renderPanel(*renderer, theme, size, false));
    }
    // A product's own look on "look.all" that answers for every family - written before grounds -
    // is asked for the panel, and never for the ground.
    class Everything final : public Look {
    public:
        [[nodiscard]] bool paints(LookPart) const noexcept override { return true; }
        void paint(Painter& p, LookPart part, const Rect& box, const LookState&, const Theme&, LookScratch&) const override {
            p.fillRect(box, part == LookPart::Panel ? Color::hexRgb(0x2040c0) : Color::hexRgb(0xff00ff));
        }
    };
    Scene owned;
    owned.setSize(size);
    owned.addLook("product.everything", std::make_shared<Everything>());
    Theme everything = Theme::defaultDark();
    everything.setName(look::kAll, "product.everything");
    owned.setTheme(everything);
    Panel& root = owned.root().emplace<Panel>();
    root.setGround(true);
    fill(root, size);
    const std::vector<std::uint32_t> asked = render(*renderer, owned);
    KEEL_REQUIRE(!asked.empty());
    KEEL_CHECK(std::all_of(asked.begin(), asked.end(), [](std::uint32_t p) { return p == 0x2040c0u; }));

    // A scenery the look does not know paints the ground flat, in the panel's colour.
    Theme unknown = visual::systemTheme(visual::System::Neon);
    unknown.setName(visual::kScenery, "nowhere");
    const std::vector<std::uint32_t> flat = renderPanel(*renderer, unknown, size, true);
    KEEL_REQUIRE(!flat.empty());
    const std::uint32_t background = unknown.color(theme::kColorBackground).toRgba8() >> 8;
    KEEL_CHECK(std::all_of(flat.begin(), flat.end(), [&](std::uint32_t p) { return p == background; }));
}

KEEL_TEST(ui_words_read_on_every_system_s_ground) {
    // Products put words straight on their editor's ground - a title, the preset bar's name, a
    // status line - and controls whose lit parts must show. So every pixel of every system's ground,
    // rendered at three sizes and at 200 %, holds text and secondary text at 4.5:1 and the lit
    // colour at 3:1 (kWcagAA), for typical eyes and each dichromacy (§13). The scenery under the
    // veil is what makes it a system's, so the veil is the least that holds, with a little to spare:
    // the scenery is rendered bare too, the veil laid over it here as the renderer lays it, and the
    // least amount that would hold is found and printed beside the one each system sets.
    base::NonRealtime nrt;
    const std::unique_ptr<gpu::Renderer> renderer = softwareRenderer(nrt);
    KEEL_REQUIRE(renderer != nullptr);
    struct Shot {
        Size size;
        float scale;
    };
    constexpr std::array<Shot, 5> kShots{{{{480.0f, 320.0f}, 1.0f},
                                          {{900.0f, 600.0f}, 1.0f},
                                          {{1500.0f, 950.0f}, 1.0f},
                                          {{640.0f, 420.0f}, 2.0f},
                                          {{1280.0f, 800.0f}, 2.0f}}};
    // A step of 8-bit colour either way, and what the veil may spare beyond the least that holds.
    constexpr float kSpare = 0.05f;
    int grounds = 0;
    for (int i = 0; i < static_cast<int>(visual::System::Count); ++i) {
        const auto system = static_cast<visual::System>(i);
        if (system == visual::System::Classic) {
            continue;
        }
        const Theme theme = visual::systemTheme(system);
        Theme bare = theme;
        bare.setMetric(visual::kVeilAmount, 0.0f);
        const Color text = theme.color(theme::kColorText).withAlpha(1.0f);
        const Color muted = theme.color(theme::kColorTextMuted).withAlpha(1.0f);
        const Color lit = look::effectiveInk(theme, look::ink::kLit).withAlpha(1.0f);
        std::set<std::uint32_t> seen;
        std::set<std::uint32_t> scenery;
        for (const Shot& shot : kShots) {
            const std::vector<std::uint32_t> pixels = renderPanel(*renderer, theme, shot.size, true, shot.scale);
            const std::vector<std::uint32_t> under = renderPanel(*renderer, bare, shot.size, true, shot.scale);
            KEEL_REQUIRE(!pixels.empty() && !under.empty());
            seen.insert(pixels.begin(), pixels.end());
            scenery.insert(under.begin(), under.end());
        }
        double leastText = 1e9;
        double leastMuted = 1e9;
        double leastLit = 1e9;
        for (const std::uint32_t p : seen) {
            const Color ground = Color::hexRgb(p);
            leastText = std::min(leastText, leastContrastSeen(text, ground));
            leastMuted = std::min(leastMuted, leastContrastSeen(muted, ground));
            leastLit = std::min(leastLit, leastContrastSeen(lit, ground));
        }
        // The least veil that would hold, to a hundredth, on the bare scenery.
        const Color veil = theme.color(visual::kVeil, theme.color(theme::kColorBackground)).withAlpha(1.0f);
        const auto holds = [&](float amount) {
            for (const std::uint32_t p : scenery) {
                const Color s = Color::hexRgb(p);
                const Color q{s.r + (veil.r - s.r) * amount, s.g + (veil.g - s.g) * amount, s.b + (veil.b - s.b) * amount, 1.0f};
                if (leastContrastSeen(text, q) < visual::kWcagAA.text || leastContrastSeen(muted, q) < visual::kWcagAA.muted ||
                    leastContrastSeen(lit, q) < visual::kWcagAA.graphics) {
                    return false;
                }
            }
            return true;
        };
        int low = -1; // fails, in hundredths
        int high = 100;
        if (holds(0.0f)) {
            high = 0;
        }
        while (high - low > 1) {
            const int middle = (low + high) / 2;
            (holds(static_cast<float>(middle) / 100.0f) ? high : low) = middle;
        }
        const float least = static_cast<float>(high) / 100.0f;
        const float amount = theme.metric(visual::kVeilAmount, 0.0f);
        double bareText = 1e9;
        double bareMuted = 1e9;
        double bareLit = 1e9;
        for (const std::uint32_t p : scenery) {
            bareText = std::min(bareText, leastContrastSeen(text, Color::hexRgb(p)));
            bareMuted = std::min(bareMuted, leastContrastSeen(muted, Color::hexRgb(p)));
            bareLit = std::min(bareLit, leastContrastSeen(lit, Color::hexRgb(p)));
        }
        std::printf("    %-18s %6zu colours  veil %.2f (least %.2f)  text %5.2f  muted %5.2f  lit %5.2f   bare: text %5.2f  muted %5.2f  lit %5.2f\n",
                    std::string(visual::systemName(system)).c_str(), seen.size(), static_cast<double>(amount), static_cast<double>(least),
                    leastText, leastMuted, leastLit, bareText, bareMuted, bareLit);
        KEEL_CHECK(leastText >= visual::kWcagAA.text);
        KEEL_CHECK(leastMuted >= visual::kWcagAA.muted);
        KEEL_CHECK(leastLit >= visual::kWcagAA.graphics);
        KEEL_CHECK(amount - least <= kSpare);
        ++grounds;
    }
    KEEL_CHECK_EQ(grounds, static_cast<int>(visual::System::Count) - 1);
}

KEEL_TEST(ui_a_ground_records_without_allocating_once_warm) {
    // A meter that animates repaints the ground under it every frame. Art Brut draws its paint by
    // hand, Glass its glows: once the ground's scratch has grown, a frame records with no allocation.
    for (const visual::System system : {visual::System::Brut, visual::System::Glass, visual::System::Psychedelic}) {
        Scene scene;
        scene.setSize({520.0f, 360.0f});
        scene.setTheme(visual::systemTheme(system));
        Panel& ground = scene.root().emplace<Panel>();
        ground.setGround(true);
        fill(ground, {520.0f, 360.0f});
        DisplayList list;
        static_cast<void>(scene.paint(list));
        scene.root().requestPaint();
        static_cast<void>(scene.paint(list));
        scene.root().requestPaint();
        const std::uint64_t before = base::guard::allocationCount();
        static_cast<void>(scene.paint(list));
        KEEL_CHECK_EQ(base::guard::allocationCount() - before, std::uint64_t{0});
        KEEL_CHECK(!list.commands().empty());
    }
}

KEEL_TEST(ui_high_contrast_puts_the_ground_back_to_a_panel) {
    // What cannot be read flat goes (§11), and scenery cannot, however veiled.
    base::NonRealtime nrt;
    const std::unique_ptr<gpu::Renderer> renderer = softwareRenderer(nrt);
    KEEL_REQUIRE(renderer != nullptr);
    for (int i = 0; i < static_cast<int>(visual::System::Count); ++i) {
        const Theme contrast = visual::highContrast(visual::systemTheme(static_cast<visual::System>(i)));
        KEEL_CHECK(contrast.name(look::kGround).empty());
        const std::vector<std::uint32_t> ground = renderPanel(*renderer, contrast, {200.0f, 120.0f}, true);
        KEEL_REQUIRE(!ground.empty());
        KEEL_CHECK(ground == renderPanel(*renderer, contrast, {200.0f, 120.0f}, false));
    }
}

KEEL_TEST(ui_theme_json_carries_the_ground) {
    // A system copied into a product as JSON stands on the same ground.
    const Theme toy = visual::systemTheme(visual::System::Toy);
    const std::string json = visual::themeJson(toy);
    KEEL_CHECK(json.find("\"look.ground\": \"keel.scenery\"") != std::string::npos);
    KEEL_CHECK(json.find("\"look.ground.scenery\": \"toy\"") != std::string::npos);
    Theme back = Theme::defaultDark();
    KEEL_REQUIRE(back.mergeJson(json).ok());
    KEEL_CHECK(back.name(look::kGround) == visual::kSceneryLook);
    KEEL_CHECK(back.name(visual::kScenery) == "toy");
    KEEL_CHECK_NEAR(back.metric(visual::kVeilAmount, 0.0f), toy.metric(visual::kVeilAmount, 0.0f), 1e-6f);
    KEEL_CHECK(back.color(visual::kVeil).toRgba8() == toy.color(visual::kVeil).toRgba8());
    // Only what changed: a ground is a change from Keel's dark theme, and none from itself.
    KEEL_CHECK(visual::themeJsonChanges(Theme::defaultDark(), toy).find("look.ground.scenery") != std::string::npos);
    KEEL_CHECK(visual::themeJsonChanges(toy, toy).find("look.ground") == std::string::npos);
}

KEEL_TEST(ui_a_product_s_own_ink_is_held_readable_on_every_ground) {
    // Spectral Scrambler's pastel tints fell to 1.5-2:1 on the paler systems' grounds (2026-10-07).
    // visual::readableInk moves a product's own colour toward the theme's text until it stands at the
    // figure asked on the editor's ground - its background under the system's veil - and on its panels, for
    // every kind of eyes; no further than that, and not at all where it holds already.
    std::vector<Theme> themes{Theme::defaultDark(), Theme::defaultLight()};
    for (int i = 1; i < static_cast<int>(visual::System::Count); ++i) {
        themes.push_back(visual::systemTheme(static_cast<visual::System>(i)));
    }
    const std::array<Color, 5> inks{Color::hexRgb(0xb8e6ff), Color::hexRgb(0xffd1dc), Color::hexRgb(0xd4f5c4),
                                    Color::hexRgb(0x2a2a2a), Color::hexRgb(0xff9f1c)};
    const auto onto = [](Color top, Color below) { return Color::lerp(below, top.withAlpha(1.0f), top.a).withAlpha(1.0f); };
    int held = 0;
    int moved = 0;
    for (const Theme& theme : themes) {
        const Color background = theme.color(theme::kColorBackground).withAlpha(1.0f);
        const Color ground = theme.name(look::kGround).empty()
                                 ? background
                                 : Color::lerp(background, theme.color(visual::kVeil, background).withAlpha(1.0f),
                                               theme.metric(visual::kVeilAmount, 0.0f));
        const Color surface = onto(theme.color(theme::kColorSurface), background);
        const auto least = [&](Color c) { return std::min(leastContrastSeen(c, ground), leastContrastSeen(c, surface)); };
        for (const double ratio : {3.0, 4.5}) {
            for (const Color ink : inks) {
                const Color out = visual::readableInk(ink, theme, ratio);
                KEEL_CHECK(least(out) >= ratio);
                if (least(ink) >= ratio) {
                    KEEL_CHECK(out == ink); // it held already
                } else {
                    ++moved;
                    // No further than it must: a hundredth less of the way does not hold.
                    const Color text = theme.color(theme::kColorText).withAlpha(ink.a);
                    int step = 0;
                    while (step <= 100 && !(Color::lerp(ink, text, static_cast<float>(step) / 100.0f) == out)) {
                        ++step;
                    }
                    KEEL_CHECK(step > 0 && step <= 100);
                    KEEL_CHECK(least(Color::lerp(ink, text, static_cast<float>(step - 1) / 100.0f)) < ratio);
                }
                held += least(out) >= ratio ? 1 : 0;
            }
        }
    }
    std::printf("    %d inks on %zu themes held, %d of them moved\n", held, themes.size(), moved);
    KEEL_CHECK_EQ(held, static_cast<int>(themes.size() * inks.size() * 2));
    KEEL_CHECK(moved > 0);
}
