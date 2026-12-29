// Readability, theme JSON and generated systems (docs/VISUAL_SYSTEM.md §9):
// - every system's look meets WCAG AA, pair by pair, for typical eyes and each dichromacy (§13);
// - a theme's JSON carries every token it holds, and reads back the same;
// - readable() moves what falls short and nothing else;
// - a knob's pointer takes its own colour, whatever its shape;
// - each pair of a field, tab, menu row and tooltip reads the ink that part is drawn on;
// - a textured panel's range, and a button's faces in every state, hold the pixels painted;
// - high contrast holds every pair at its rule and takes away what cannot be read flat (§11);
// - generated systems repeat for a seed, meet the rule for every seed, vary, and read as a pitch;
// - a label's line box is where its text goes.

#include <keel/image/image.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/core/visual_design.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/text/font.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/list_view.hpp>
#include <keel/ui/widgets/looks.hpp>
#include <keel/ui/widgets/meter.hpp>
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
#include <utility>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

struct Rig {
    base::NonRealtime nrt;
    std::unique_ptr<text::FontLibrary> fonts;
    Scene scene;

    Rig() {
        auto created = text::FontLibrary::create(nrt);
        if (created.ok()) {
            fonts = std::move(created.value());
            scene.setFonts(fonts.get());
        }
        scene.setSize({300.0f, 200.0f});
    }
};

void place(Element& e, Rect b) {
    LayoutStyle& l = e.layoutStyle();
    l.position = Positioning::Absolute;
    l.offset = {b.x, b.y};
    l.width = b.width;
    l.height = b.height;
}

void print(std::string_view name, const visual::LookContrast& c) {
    std::printf("    %-24.*s text %5.1f  muted %4.1f  lit %4.1f  lit/unlit %4.1f  pointer %4.1f  button %5.1f  meter %4.1f  field %4.1f"
                "  placeholder %4.1f  tab %4.1f  idle tab %4.1f  highlight %4.1f  tooltip %4.1f  tab shows %4.1f  highlight shows %4.1f"
                "  popup %4.1f  popup muted %4.1f  row %4.1f  row muted %4.1f  thumb %4.1f\n",
                static_cast<int>(name.size()), name.data(), c.text, c.muted, c.lit, c.value, c.indicator, c.button, c.meter, c.field,
                c.placeholder, c.tab, c.tabIdle, c.highlight, c.tooltip, c.tabShows, c.highlightShows, c.popup, c.popupMuted, c.row,
                c.rowMuted, c.scrollbar);
}

/// Every figure a LookContrast holds, for checks that walk them all.
constexpr std::array<double visual::LookContrast::*, 20> kPairs{
    &visual::LookContrast::text,        &visual::LookContrast::muted,     &visual::LookContrast::lit,
    &visual::LookContrast::value,       &visual::LookContrast::indicator, &visual::LookContrast::button,
    &visual::LookContrast::meter,       &visual::LookContrast::field,     &visual::LookContrast::placeholder,
    &visual::LookContrast::tab,         &visual::LookContrast::tabIdle,   &visual::LookContrast::highlight,
    &visual::LookContrast::tooltip,     &visual::LookContrast::tabShows,  &visual::LookContrast::highlightShows,
    &visual::LookContrast::popup,       &visual::LookContrast::popupMuted, &visual::LookContrast::row,
    &visual::LookContrast::rowMuted,    &visual::LookContrast::scrollbar};

bool near(Color a, Color b, float tolerance) {
    return std::abs(a.r - b.r) <= tolerance && std::abs(a.g - b.g) <= tolerance && std::abs(a.b - b.b) <= tolerance &&
           std::abs(a.a - b.a) <= tolerance;
}

/// A ground of one colour.
class Backing final : public Element {
public:
    explicit Backing(Color colour) : colour_(colour) {}
    void paint(Painter& painter) override { painter.fillRect(localBounds(), colour_); }

private:
    Color colour_;
};

/// How many commands of `list` are drawn in exactly `color`.
std::size_t drawnIn(const DisplayList& list, Color color) {
    return static_cast<std::size_t>(std::count_if(list.commands().begin(), list.commands().end(), [&](const Command& c) {
        return c.kind != CommandKind::PushLayer && c.kind != CommandKind::PopLayer && c.kind != CommandKind::DrawImage &&
               c.kind != CommandKind::Backdrop && list.paints()[c.paint].kind == PaintKind::Solid && list.paints()[c.paint].color == color;
    }));
}

} // namespace

/// The pairs some dichromacy sees closer than typical vision does, by more than a twentieth, each
/// with the eyes that see it closest: where a system leans on hue.
void printWhoSeesLess(const Theme& theme) {
    const visual::LookContrast typical = visual::lookContrast(theme, ColorVision::Typical);
    constexpr std::array<const char*, 20> kNames{"text",      "muted",     "lit",         "lit/unlit",      "pointer",
                                                 "button",    "meter",     "field",       "placeholder",    "tab",
                                                 "idle tab",  "highlight", "tooltip",     "tab shows",      "highlight shows",
                                                 "popup",     "popup muted", "row",       "row muted",      "thumb"};
    std::string line;
    for (std::size_t p = 0; p < kPairs.size(); ++p) {
        double lowest = typical.*kPairs[p];
        ColorVision who = ColorVision::Typical;
        for (const ColorVision vision : {ColorVision::Protanopia, ColorVision::Deuteranopia, ColorVision::Tritanopia}) {
            const double seen = visual::lookContrast(theme, vision).*kPairs[p];
            if (seen < lowest - 0.05) {
                lowest = seen;
                who = vision;
            }
        }
        if (who != ColorVision::Typical) {
            char part[96];
            std::snprintf(part, sizeof part, "  %s %.1f for %s (typical %.1f)", kNames[p], lowest, std::string(colorVisionName(who)).c_str(),
                          typical.*kPairs[p]);
            line += part;
        }
    }
    if (!line.empty()) {
        std::printf("    %24s%s\n", "", line.c_str());
    }
}

KEEL_TEST(ui_visual_systems_meet_wcag_aa) {
    // Pair by pair, as the look draws them (visual::lookContrast), for typical vision and each of
    // the three dichromacies (§13). Classic names no look: its widgets paint themselves, and its
    // text is checked in looks_test.cpp.
    for (int i = 0; i < static_cast<int>(visual::System::Count); ++i) {
        const auto system = static_cast<visual::System>(i);
        if (system == visual::System::Classic) {
            continue;
        }
        const Theme theme = visual::systemTheme(system);
        const visual::LookContrast c = visual::lookContrast(theme);
        print(visual::systemName(system), c);
        printWhoSeesLess(theme);
        KEEL_CHECK(visual::meets(c, visual::kWcagAA));
        KEEL_CHECK(c.showsValue);
    }
}

KEEL_TEST(ui_readability_holds_for_every_colour_vision) {
    // Typical eyes see what visual::contrast says, to the last bit; every figure the rule holds is
    // the lowest any of the four kinds of eyes sees (§13).
    for (int i = 0; i < 512; ++i) {
        const Color a{static_cast<float>(i % 8) / 7.0f, static_cast<float>((i / 8) % 8) / 7.0f, static_cast<float>(i / 64) / 7.0f,
                      i % 3 == 0 ? 0.6f : 1.0f};
        const Color b{0.12f + 0.1f * static_cast<float>(i % 5), 0.3f, 0.75f - 0.1f * static_cast<float>(i % 7), 1.0f};
        KEEL_CHECK_EQ(contrastSeenWith(a, b, ColorVision::Typical), visual::contrast(a, b));
    }
    for (const visual::System system : {visual::System::Toy, visual::System::Neon, visual::System::Glass, visual::System::Street}) {
        const Theme theme = visual::systemTheme(system);
        const visual::LookContrast all = visual::lookContrast(theme);
        for (double visual::LookContrast::*pair : kPairs) {
            double lowest = visual::lookContrast(theme, ColorVision::Typical).*pair;
            for (const ColorVision vision : {ColorVision::Protanopia, ColorVision::Deuteranopia, ColorVision::Tritanopia}) {
                lowest = std::min(lowest, visual::lookContrast(theme, vision).*pair);
            }
            KEEL_CHECK_NEAR(all.*pair, lowest, 1.0e-9);
        }
    }
    // A red arc on a near-black panel stands 4.6:1 for typical eyes, and a protanope, whose long-
    // wavelength cones carry most of red's light, sees it at 2.9:1. The rule asks 3:1 of everyone,
    // so readable() lifts the red until a protanope sees it too.
    Theme t = visual::systemTheme(visual::System::Neon);
    t.setColor(theme::kColorSurface, Color::hexRgb(0x121216));
    t.setColor(theme::kColorBackground, Color::hexRgb(0x121216));
    t.setName(look::part::kPanelSurface, "flat");
    t.setColor(look::ink::kLit, Color::hexRgb(0xff0000));
    const double typical = visual::lookContrast(t, ColorVision::Typical).lit;
    const double protan = visual::lookContrast(t, ColorVision::Protanopia).lit;
    std::printf("    red on near-black: typical %.2f, protanopia %.2f\n", typical, protan);
    KEEL_CHECK(typical >= 4.5);
    KEEL_CHECK(protan < 3.0);
    KEEL_CHECK(!visual::meets(visual::lookContrast(t), visual::kWcagAA));
    const Theme lifted = visual::readable(t, visual::kWcagAA);
    const Color red = lifted.color(look::ink::kLit);
    std::printf("    after readable(): #%02x%02x%02x, protanopia %.2f\n", static_cast<int>(red.r * 255.0f + 0.5f),
                static_cast<int>(red.g * 255.0f + 0.5f), static_cast<int>(red.b * 255.0f + 0.5f),
                visual::lookContrast(lifted, ColorVision::Protanopia).lit);
    KEEL_CHECK(visual::lookContrast(lifted, ColorVision::Protanopia).lit >= 3.0);
    KEEL_CHECK(visual::meets(visual::lookContrast(lifted), visual::kWcagAA));
}

KEEL_TEST(ui_readability_rule_holds_every_pair_to_its_figure) {
    visual::LookContrast c;
    c.text = 7.0;
    c.muted = 4.5;
    c.lit = 3.0;
    c.value = 3.0;
    c.indicator = 3.0;
    c.button = 4.5;
    c.meter = 3.0;
    c.field = 4.5;
    c.placeholder = 4.5;
    c.tab = 4.5;
    c.tabIdle = 4.5;
    c.highlight = 4.5;
    c.tooltip = 4.5;
    c.tabShows = 10.0;
    c.highlightShows = 10.0;
    c.popup = 4.5;
    c.popupMuted = 4.5;
    c.row = 4.5;
    c.rowMuted = 4.5;
    c.scrollbar = 3.0;
    KEEL_CHECK(visual::meets(c));
    // Each pair a hair short fails the rule on its own.
    for (double visual::LookContrast::*pair : kPairs) {
        visual::LookContrast short_ = c;
        short_.*pair -= 0.01;
        KEEL_CHECK(!visual::meets(short_));
    }
    // A knob with no pointer is judged by its scale alone; a knob that shows no value fails.
    visual::LookContrast bare = c;
    bare.pointer = false;
    bare.indicator = 0.0;
    KEEL_CHECK(visual::meets(bare));
    bare.showsValue = false;
    KEEL_CHECK(!visual::meets(bare));
    // WCAG AA asks less of text than the generator does.
    visual::LookContrast aa = c;
    aa.text = 4.5;
    KEEL_CHECK(!visual::meets(aa));
    KEEL_CHECK(visual::meets(aa, visual::kWcagAA));
}

KEEL_TEST(ui_theme_json_carries_every_token_back) {
    std::vector<Theme> themes;
    for (int i = 0; i < static_cast<int>(visual::System::Count); ++i) {
        themes.push_back(visual::systemTheme(static_cast<visual::System>(i)));
    }
    themes.push_back(visual::generateSystem(7).theme);
    for (const Theme& t : themes) {
        const std::string json = visual::themeJson(t);
        Theme back;
        KEEL_REQUIRE(back.mergeJson(json).ok());
        // Every token the theme holds was written, and read into an empty theme: nothing missing.
        KEEL_CHECK_EQ(back.size(), t.size());
        // Written again, it reads the same: colours at eight bits, numbers at six digits.
        KEEL_CHECK(visual::themeJson(back) == json);
        for (const ThemeKey key : {theme::kColorText, theme::kColorSurface, theme::kColorAccent, theme::kColorMeterPeak, look::ink::kLit}) {
            if (t.has(key)) {
                KEEL_CHECK(near(back.color(key), t.color(key), 1.0f / 255.0f + 1e-6f));
            }
        }
        KEEL_CHECK(back.name(look::kAll) == t.name(look::kAll));
        KEEL_CHECK(back.name(look::part::kKnobCap) == t.name(look::part::kKnobCap));
    }
}

KEEL_TEST(ui_theme_json_changes_carry_what_changed_and_nothing_else) {
    // A product keeps its departures from a system as changes, and the explorer saves them so
    // (docs/VISUAL_SYSTEM.md §12): merged onto the system they give back the edited theme as its
    // JSON writes it, and a theme against itself has nothing to say.
    for (int i = 0; i < static_cast<int>(visual::System::Count); ++i) {
        const Theme system = visual::systemTheme(static_cast<visual::System>(i));
        Theme none;
        KEEL_REQUIRE(none.mergeJson(visual::themeJsonChanges(system, system)).ok());
        KEEL_CHECK_EQ(none.size(), std::size_t{0});

        Theme edited = system;
        edited.setName(look::part::kKnobCap, "polygon");
        edited.setColor(theme::kColorAccent, Color::hexRgb(0x2b9f6a));
        edited.setMetric(look::metric::kGlowRadius, 11.5f);
        ThemeFont title = edited.font(theme::kFontTitle);
        title.tracking = 0.12f;
        title.upper = !title.upper;
        edited.setFont(theme::kFontTitle, title);
        const std::string changes = visual::themeJsonChanges(system, edited);
        Theme only;
        KEEL_REQUIRE(only.mergeJson(changes).ok());
        // The four edits, or three when the system already had that cap.
        const std::size_t expected = system.name(look::part::kKnobCap) == "polygon" ? 3u : 4u;
        if (only.size() != expected) {
            std::printf("    %s: %zu changes written, %zu expected:\n%s", std::string(visual::systemName(static_cast<visual::System>(i))).c_str(),
                        only.size(), expected, changes.c_str());
        }
        KEEL_CHECK_EQ(only.size(), expected);
        Theme rebuilt = system;
        KEEL_REQUIRE(rebuilt.mergeJson(changes).ok());
        KEEL_CHECK(visual::themeJson(rebuilt) == visual::themeJson(edited));
    }
    // From Keel's own dark theme, which names no look, to a whole system: everything the system
    // adds or changes, and the system back again.
    const Theme classic = visual::systemTheme(visual::System::Classic);
    const Theme neon = visual::systemTheme(visual::System::Neon);
    Theme rebuilt = classic;
    KEEL_REQUIRE(rebuilt.mergeJson(visual::themeJsonChanges(classic, neon)).ok());
    KEEL_CHECK(visual::themeJson(rebuilt) == visual::themeJson(neon));
}

KEEL_TEST(ui_keel_tokens_are_every_one_keel_names_and_none_a_product_adds) {
    // What a visual system keeps to itself when a product's theme fills it in (visualSystemChoices,
    // docs/VISUAL_SYSTEM.md §16). Counted from the headers' own constants and the looks' vocabularies,
    // not from the list the answer is read from.
    std::vector<ThemeKey> keel = {
        theme::kColorBackground, theme::kColorSurface, theme::kColorSurfaceRaised, theme::kColorBorder, theme::kColorText,
        theme::kColorTextMuted, theme::kColorAccent, theme::kColorAccentText, theme::kColorHover, theme::kColorPressed,
        theme::kColorFocus, theme::kColorTrack, theme::kColorMeterLow, theme::kColorMeterHigh, theme::kColorMeterPeak,
        theme::kColorSelection, theme::kColorScrim, theme::kColorShadow, theme::kColorBevelLight, theme::kColorBevelDark,
        theme::kColorSpecular, theme::kMetricRadius, theme::kMetricBorder, theme::kMetricSpacing, theme::kMetricControlHeight,
        theme::kMetricFocusRing, theme::kMetricDepth, theme::kMetricTooltipWidth, theme::kMetricTrackOutline, theme::kFontLabel,
        theme::kFontValue, theme::kFontTitle, theme::kFontSmall, visual::token::enabled, visual::token::material,
        visual::token::dial, visual::token::motif, visual::token::texture, visual::token::opacity, visual::token::glow,
        visual::token::glowRadius, visual::token::shadow, visual::token::highlight, visual::token::padding,
        visual::token::dialStroke, visual::token::toggleSeconds, visual::token::reducedMotion, visual::token::secondary,
        visual::token::tertiary, visual::token::disabled, visual::token::modulation, visual::token::automation,
        visual::token::warning, visual::token::error, visual::token::success, visual::token::meterMid, look::kAll,
        look::kKnob, look::kSlider, look::kToggle, look::kButton, look::kPanel, look::kMeter, look::kField, look::kDropdown,
        look::kTab, look::kMenu, look::kTooltip, look::kPopup, look::kList, look::kScrollbar, look::kGround, visual::kScenery,
        visual::kVeil, visual::kVeilAmount};
    for (const look::PartVocabulary& part : look::partVocabulary()) {
        keel.push_back(part.token);
    }
    for (const look::MetricVocabulary& metric : look::metricVocabulary()) {
        keel.push_back(metric.token);
    }
    for (const look::InkVocabulary& ink : look::inkVocabulary()) {
        keel.push_back(ink.token);
    }
    std::sort(keel.begin(), keel.end());
    keel.erase(std::unique(keel.begin(), keel.end()), keel.end());
    std::size_t known = 0;
    for (const ThemeKey key : keel) {
        known += visual::isKeelToken(key) ? 1u : 0u;
    }
    std::printf("    %zu of %zu tokens Keel names are Keel's\n", known, keel.size());
    KEEL_CHECK_EQ(known, keel.size());
    // Everything a system or Keel's own themes hold is Keel's: a system sets nothing a product would carry.
    std::vector<Theme> themes = {Theme::defaultDark(), Theme::defaultLight(), visual::generateSystem(7).theme};
    for (int i = 0; i < static_cast<int>(visual::System::Count); ++i) {
        themes.push_back(visual::systemTheme(static_cast<visual::System>(i)));
    }
    for (const Theme& t : themes) {
        Theme own;
        own.fillFrom(t, [](ThemeKey key) noexcept { return !visual::isKeelToken(key); });
        KEEL_CHECK_EQ(own.size(), std::size_t{0});
    }

    // What a product adds is its own, a product's look's tokens among them, and a name is Keel's only
    // under its section: "surface" alone is no colour of Keel's.
    for (const char* name : {"color.budl.well", "color.look.budlWell", "metric.product.width", "font.product.display",
                             "look.budl", "look.knob.budl", "surface", "radius", "look.cap", "color.surface "}) {
        if (visual::isKeelToken(themeKey(name))) {
            std::printf("    %s is taken for Keel's\n", name);
        }
        KEEL_CHECK(!visual::isKeelToken(themeKey(name)));
    }
}

KEEL_TEST(ui_readable_moves_what_falls_short_and_nothing_else) {
    // A system that meets the rule comes back exactly as it was.
    const Theme studio = visual::systemTheme(visual::System::Studio);
    KEEL_CHECK(visual::themeJson(visual::readable(studio, visual::kWcagAA)) == visual::themeJson(studio));

    // Three pairs broken: the lit colour the panel's own, the pointer white on the white dome, and
    // a button's face the colour of its label.
    Theme broken = studio;
    broken.setColor(look::ink::kLit, studio.color(theme::kColorSurface));
    broken.setColor(look::ink::kPointer, Color::hexRgb(0xf4f4f4));
    broken.setColor(look::ink::kKey, studio.color(theme::kColorText));
    const visual::LookContrast before = visual::lookContrast(broken);
    print("broken", before);
    KEEL_CHECK(before.lit < 1.1);
    KEEL_CHECK(before.indicator < 1.2);
    KEEL_CHECK(before.button < 1.1);
    const Theme fixed = visual::readable(broken, visual::kWcagAA);
    const visual::LookContrast after = visual::lookContrast(fixed);
    print("broken, then readable()", after);
    KEEL_CHECK(visual::meets(after, visual::kWcagAA));
    // What already reached the rule is untouched. (The track may move: the lit colour broke its pair.)
    for (const ThemeKey key : {theme::kColorText, theme::kColorTextMuted, theme::kColorSurface, look::ink::kCap}) {
        KEEL_CHECK(fixed.color(key) == studio.color(key));
    }
    // And the track still shows the knob's range against the panel.
    KEEL_CHECK(visual::contrast(fixed.color(look::ink::kUnlit), fixed.color(theme::kColorSurface)) >= 1.2);
    // Each colour moved keeps its side: the lit colour darkens on white, the key pales under dark type.
    KEEL_CHECK(fixed.color(look::ink::kLit).r < 0.8f);
    KEEL_CHECK(fixed.color(look::ink::kKey).r > studio.color(theme::kColorText).r);

    // A mid-grey panel leaves text no room for 7:1 in white or in black, so the panel moves first.
    Theme grey = studio;
    grey.setColor(theme::kColorSurface, Color::hexRgb(0x777777));
    KEEL_CHECK(!visual::meets(visual::lookContrast(grey)));
    const Theme readable = visual::readable(grey);
    print("mid-grey, then readable()", visual::lookContrast(readable));
    KEEL_CHECK(visual::meets(visual::lookContrast(readable)));
    KEEL_CHECK(readable.color(theme::kColorSurface).r > 0.6f); // paled, under dark type
}

KEEL_TEST(ui_readable_deepens_a_panel_an_outline_button_tints) {
    // An outline button's face is the panel itself, tinted with the lit colour when it is pressed.
    // Words already white can go no further, so when they fall short there only the panel can make
    // room. Blueprint, whose type is white, on a blue a third paler than its own.
    Theme t = visual::systemTheme(visual::System::Blueprint);
    KEEL_REQUIRE(t.name(look::part::kButtonShape) == "outline");
    KEEL_REQUIRE(t.color(theme::kColorText) == Color::white());
    const Color paler = Color::lerp(t.color(theme::kColorSurface), Color::white(), 0.3f);
    t.setColor(theme::kColorSurface, paler);
    const visual::LookContrast before = visual::lookContrast(t);
    print("Blueprint, paler", before);
    KEEL_CHECK(before.button < visual::kWcagAA.button);
    const Theme fixed = visual::readable(t, visual::kWcagAA);
    print("paler, then readable()", visual::lookContrast(fixed));
    KEEL_CHECK(visual::meets(visual::lookContrast(fixed), visual::kWcagAA));
    KEEL_CHECK(visual::contrast(Color::white(), fixed.color(theme::kColorSurface)) > visual::contrast(Color::white(), paler));
}

KEEL_TEST(ui_a_knob_s_pointer_takes_its_own_colour_whatever_its_shape) {
    const Color lit = Color::hexRgb(0xff00ff);
    const Color own = Color::hexRgb(0x00ff00);
    for (const char* shape : {"dot", "glow", "line", "notch", "needle"}) {
        Rig rig;
        Theme t = visual::systemTheme(visual::System::Studio);
        t.setName(look::part::kKnobIndicator, shape);
        t.setName(look::part::kKnobScale, "none"); // the lit colour then draws the pointer alone, if anything
        t.setColor(look::ink::kLit, lit);
        rig.scene.setTheme(t);
        Knob& knob = rig.scene.root().emplace<Knob>("K");
        knob.setValue(0.4f);
        place(knob, {20.0f, 20.0f, 100.0f, 120.0f});
        DisplayList list;
        static_cast<void>(rig.scene.paint(list));
        // By default a dot or a glowing line is a light, in the lit colour; the others are marks.
        const bool light = std::string_view(shape) == "dot" || std::string_view(shape) == "glow";
        KEEL_CHECK_EQ(drawnIn(list, lit) > 0, light);
        // Given a colour of its own, every pointer takes it, and the lit colour draws nothing.
        t.setColor(look::ink::kPointer, own);
        rig.scene.setTheme(t);
        list.clear();
        static_cast<void>(rig.scene.paint(list));
        KEEL_CHECK(drawnIn(list, own) > 0);
        KEEL_CHECK_EQ(drawnIn(list, lit), std::size_t{0});
    }
}

KEEL_TEST(ui_look_contrast_measures_each_part_on_the_ink_it_is_drawn_on) {
    // Each of §10's pairs reads the ink its part lays down under its words. Give that ink the words'
    // own colour and the pair falls to 1:1, whatever the panel. A pair that read the panel, or
    // another ink, would stay high, and readable() and the generator would trust a face nobody
    // draws: on 2026-09-30 a tooltip modelled on the panel passed every other test and the showcase,
    // because in those systems the two read alike. A part with no face of its own - an underline
    // field or tab - keeps its words on the panel; glass lays the ink down at 55 %.
    const Theme base = visual::systemTheme(visual::System::Studio);
    const Color text = base.color(theme::kColorText);
    const Color muted = base.color(theme::kColorTextMuted);
    enum class Expect : std::uint8_t { OneToOne, OnPanel, Partly };
    struct Case {
        const char* what;
        ThemeKey part;
        std::string_view choice;
        ThemeKey ink;
        Color colour;
        double visual::LookContrast::*pair;
        Expect expect;
    };
    const std::array<Case, 14> cases{{
        {"a box field's text", look::part::kFieldShape, "box", look::ink::kWell, text, &visual::LookContrast::field, Expect::OneToOne},
        {"a pill field's text", look::part::kFieldShape, "pill", look::ink::kWell, text, &visual::LookContrast::field, Expect::OneToOne},
        {"an inset field's placeholder", look::part::kFieldShape, "inset", look::ink::kWell, muted, &visual::LookContrast::placeholder,
         Expect::OneToOne},
        {"an underline field's text", look::part::kFieldShape, "underline", look::ink::kWell, text, &visual::LookContrast::field,
         Expect::OnPanel},
        {"a glass field's text", look::part::kFieldShape, "glass", look::ink::kWell, text, &visual::LookContrast::field, Expect::Partly},
        {"a pill tab's title", look::part::kTabStyle, "pill", look::ink::kKey, text, &visual::LookContrast::tab, Expect::OneToOne},
        {"a folder tab's title", look::part::kTabStyle, "folder", look::ink::kKey, text, &visual::LookContrast::tab, Expect::OneToOne},
        {"an underline tab's title", look::part::kTabStyle, "underline", look::ink::kKey, text, &visual::LookContrast::tab, Expect::OnPanel},
        {"a segmented strip's idle title", look::part::kTabStyle, "segmented", look::ink::kWell, muted, &visual::LookContrast::tabIdle,
         Expect::OneToOne},
        {"a filled highlight's row", look::part::kMenuHighlight, "fill", look::ink::kHighlight, text, &visual::LookContrast::highlight,
         Expect::OneToOne},
        {"a box tooltip", look::part::kTooltipShape, "box", look::ink::kTip, text, &visual::LookContrast::tooltip, Expect::OneToOne},
        {"a sketched tooltip", look::part::kTooltipShape, "sketch", look::ink::kTip, text, &visual::LookContrast::tooltip, Expect::OneToOne},
        {"a card tooltip", look::part::kTooltipShape, "card", look::ink::kTip, text, &visual::LookContrast::tooltip, Expect::OneToOne},
        {"a glass tooltip", look::part::kTooltipShape, "glass", look::ink::kTip, text, &visual::LookContrast::tooltip, Expect::Partly},
    }};
    const double onPanel = visual::lookContrast(base).text;
    for (const Case& c : cases) {
        Theme t = base;
        t.setName(c.part, c.choice);
        t.setColor(c.ink, c.colour);
        const double measured = visual::lookContrast(t).*c.pair;
        const bool right = c.expect == Expect::OneToOne ? measured < 1.05
                           : c.expect == Expect::OnPanel ? measured > 4.5
                                                         : measured > 1.05 && measured < 0.9 * onPanel;
        if (!right) {
            std::printf("    %s, drawn in its words' colour, measures %.2f\n", c.what, measured);
        }
        KEEL_CHECK(right);
    }
}

KEEL_TEST(ui_a_textured_panel_s_range_holds_every_pixel_it_paints) {
    // Words on a textured panel are judged against the lightest and the darkest the panel is drawn
    // (docs/VISUAL_SYSTEM.md §9). That is sound only if no pixel the surface paints lies outside the
    // two, and worth having only if the pixels reach toward them. Every surface, pale and deep, at a
    // strong texture, rendered and read back pixel by pixel. The model's ends come through the text
    // pair: with black words it is the darkest end's contrast with black, with white the lightest's.
    base::NonRealtime nrt;
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(nrt, options);
    KEEL_REQUIRE(renderer.ok());
    const auto luminance = [](Color c) { return visual::contrast(c, Color::black()) * 0.05 - 0.05; };
    struct Tone {
        const char* name;
        Color surface;
        Color background;
        Color pattern;
    };
    const std::array<Tone, 2> tones{{{"pale", Color::hexRgb(0xd9dde6), Color::hexRgb(0xc4c9d4), Color::hexRgb(0x3a4458)},
                                     {"deep", Color::hexRgb(0x2b303c), Color::hexRgb(0x1b1f27), Color::hexRgb(0xc8d6f0)}}};
    constexpr std::array<std::string_view, 11> kSurfaces{"flat",      "gradient", "glass", "brushed", "paper", "grid",
                                                         "scanlines", "noise",    "cells", "dots",    "hatch"};
    // A step of 8-bit colour, in luminance, at its widest.
    constexpr double kStep = 0.006;
    int measured = 0;
    for (const Tone& tone : tones) {
        for (const std::string_view surface : kSurfaces) {
            Theme theme = visual::systemTheme(visual::System::Studio);
            theme.setName(look::part::kPanelSurface, surface);
            theme.setName(look::part::kPanelEdge, "none");
            // A pane casts its shadow on what it frosts; an opaque surface covers its own.
            theme.setMetric(look::metric::kShadow, surface == "glass" ? 0.6f : 0.0f);
            theme.setMetric(look::metric::kTexture, 0.8f);
            theme.setMetric(look::metric::kSheen, 0.8f);
            theme.setColor(theme::kColorSurface, tone.surface);
            theme.setColor(theme::kColorBackground, tone.background);
            theme.setColor(look::ink::kPattern, tone.pattern);
            // The pixels are read with typical eyes, and so is the model.
            Theme words = theme;
            words.setColor(theme::kColorText, Color::black());
            const double darkest = visual::lookContrast(words, ColorVision::Typical).text * 0.05 - 0.05;
            words.setColor(theme::kColorText, Color::white());
            const double lightest = 1.05 / visual::lookContrast(words, ColorVision::Typical).text - 0.05;

            Scene scene;
            scene.setSize({320.0f, 240.0f});
            scene.setTheme(theme);
            if (surface == "glass") {
                // Glass is read over its background moved as far as a fifth toward white or black
                // (panel::kGlassScenery): frost scenery at both edges, lifted above and deepened below.
                Backing& above = scene.root().emplace<Backing>(Color::lerp(tone.background, Color::white(), 0.2f));
                place(above, {0.0f, 0.0f, 320.0f, 120.0f});
                Backing& below = scene.root().emplace<Backing>(Color::lerp(tone.background, Color::black(), 0.2f));
                place(below, {0.0f, 120.0f, 320.0f, 120.0f});
            } else {
                Backing& ground = scene.root().emplace<Backing>(tone.background);
                place(ground, {0.0f, 0.0f, 320.0f, 240.0f});
            }
            Panel& panel = scene.root().emplace<Panel>();
            place(panel, {60.0f, 60.0f, 200.0f, 120.0f});
            DisplayList list;
            static_cast<void>(scene.paint(list));
            auto target = renderer.value()->createOffscreenTarget(320, 240);
            KEEL_REQUIRE(target.ok());
            gpu::RenderParams params;
            params.clearColor = tone.background;
            KEEL_REQUIRE(renderer.value()->render(list, *target.value(), params).ok());
            auto pixels = renderer.value()->readback(*target.value());
            KEEL_REQUIRE(pixels.ok());
            // The panel from 2 dips inside its top and foot, where a glass pane is out of its own shadow, to
            // 24 inside its sides, clear of its rounded corners.
            double low = 1.0;
            double high = 0.0;
            for (std::uint32_t y = 62; y < 178; ++y) {
                for (std::uint32_t x = 84; x < 236; ++x) {
                    const std::uint8_t* p = pixels.value().pixel(x, y);
                    const double l = luminance(Color(static_cast<float>(p[0]) / 255.0f, static_cast<float>(p[1]) / 255.0f,
                                                     static_cast<float>(p[2]) / 255.0f));
                    low = std::min(low, l);
                    high = std::max(high, l);
                }
            }
            const bool sound = low >= darkest - kStep && high <= lightest + kStep;
            const bool reaches = (high - low) >= 0.5 * (lightest - darkest) - kStep;
            std::printf("    %s %-9.*s  drawn %.3f..%.3f  model %.3f..%.3f%s%s\n", tone.name, static_cast<int>(surface.size()), surface.data(), low,
                        high, darkest, lightest, sound ? "" : "  OUTSIDE THE MODEL", reaches ? "" : "  THE MODEL IS FAR WIDER");
            KEEL_CHECK(sound);
            KEEL_CHECK(reaches);
            ++measured;
        }
    }
    KEEL_CHECK_EQ(measured, 22);
}

KEEL_TEST(ui_a_button_s_faces_hold_every_state_it_paints) {
    // A button's label is judged on its face in every state it shows it (docs/VISUAL_SYSTEM.md §11):
    // at rest, hovered and pressed, a raised face's gradient, a keycap's lit top, an outline's tint,
    // glass's gleam. That is sound only if no pixel a face is painted in, where the label goes, lies
    // outside the lightest and darkest the model takes. Each shape, on a pale and a deep panel, in
    // each state, rendered without its label and read back across the middle of the button. The
    // model's ends come through the button pair: black words find its darkest, white its lightest.
    base::NonRealtime nrt;
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(nrt, options);
    KEEL_REQUIRE(renderer.ok());
    const auto luminance = [](Color c) { return visual::contrast(c, Color::black()) * 0.05 - 0.05; };
    struct Tone {
        const char* name;
        Color surface;
        Color key;
        Color lit;
    };
    const std::array<Tone, 2> tones{{{"pale", Color::hexRgb(0xd9dde6), Color::hexRgb(0x3b5bdb), Color::hexRgb(0x1f3fbf)},
                                     {"deep", Color::hexRgb(0x2b303c), Color::hexRgb(0xe0b040), Color::hexRgb(0xffd24a)}}};
    constexpr std::array<std::string_view, 8> kShapes{"flat", "raised", "pill", "key", "outline", "glass", "sketch", "sticker"};
    constexpr std::array<const char*, 3> kStates{"at rest", "hovered", "pressed"};
    // A step of 8-bit colour, in luminance, at its widest.
    constexpr double kStep = 0.006;
    const Rect box{60.0f, 60.0f, 200.0f, 60.0f};
    int measured = 0;
    for (const Tone& tone : tones) {
        for (const std::string_view shape : kShapes) {
            Theme theme = visual::systemTheme(visual::System::Studio);
            theme.setName(look::part::kButtonShape, shape);
            theme.setName(look::part::kPanelSurface, "flat");
            theme.setMetric(look::metric::kTexture, 0.0f);
            theme.setMetric(look::metric::kSheen, 0.6f);
            theme.setColor(theme::kColorSurface, tone.surface);
            theme.setColor(theme::kColorBackground, tone.surface);
            theme.setColor(look::ink::kKey, tone.key);
            theme.setColor(look::ink::kLit, tone.lit);
            // The pixels are read with typical eyes, and so is the model.
            Theme words = theme;
            words.setColor(theme::kColorText, Color::black());
            const double darkest = visual::lookContrast(words, ColorVision::Typical).button * 0.05 - 0.05;
            words.setColor(theme::kColorText, Color::white());
            const double lightest = 1.05 / visual::lookContrast(words, ColorVision::Typical).button - 0.05;

            Scene scene;
            scene.setSize({320.0f, 180.0f});
            scene.setTheme(theme);
            Backing& ground = scene.root().emplace<Backing>(tone.surface);
            place(ground, {0.0f, 0.0f, 320.0f, 180.0f});
            Button& button = scene.root().emplace<Button>("Reset");
            place(button, box);
            for (std::size_t state = 0; state < kStates.size(); ++state) {
                PointerEvent event;
                event.kind = state == 2 ? PointerKind::Down : PointerKind::Move;
                event.scenePosition = state == 0 ? Point{5.0f, 5.0f} : box.center();
                event.button = state == 2 ? PointerButton::Primary : PointerButton::None;
                scene.pointer(event);
                DisplayList list;
                static_cast<void>(scene.paint(list));
                auto target = renderer.value()->createOffscreenTarget(320, 180);
                KEEL_REQUIRE(target.ok());
                gpu::RenderParams params;
                params.clearColor = tone.surface;
                params.text = false;
                KEEL_REQUIRE(renderer.value()->render(list, *target.value(), params).ok());
                auto pixels = renderer.value()->readback(*target.value());
                KEEL_REQUIRE(pixels.ok());
                // The middle of the button, where its label goes.
                double low = 1.0;
                double high = 0.0;
                for (std::uint32_t y = 80; y < 100; ++y) {
                    for (std::uint32_t x = 130; x < 190; ++x) {
                        const std::uint8_t* p = pixels.value().pixel(x, y);
                        const double l = luminance(Color(static_cast<float>(p[0]) / 255.0f, static_cast<float>(p[1]) / 255.0f,
                                                         static_cast<float>(p[2]) / 255.0f));
                        low = std::min(low, l);
                        high = std::max(high, l);
                    }
                }
                const bool sound = low >= darkest - kStep && high <= lightest + kStep;
                std::printf("    %s %-7.*s %-7s  drawn %.3f..%.3f  model %.3f..%.3f%s\n", tone.name, static_cast<int>(shape.size()), shape.data(),
                            kStates[state], low, high, darkest, lightest, sound ? "" : "  OUTSIDE THE MODEL");
                KEEL_CHECK(sound);
                ++measured;
            }
            KEEL_CHECK(button.pressed());
        }
    }
    KEEL_CHECK_EQ(measured, 48);
}

namespace {

/// A colour's hue in degrees, and how saturated it is (HSL).
std::pair<double, double> hueOf(Color c) {
    const double hi = std::max({c.r, c.g, c.b});
    const double lo = std::min({c.r, c.g, c.b});
    const double chroma = hi - lo;
    const double lightness = 0.5 * (hi + lo);
    const double saturation = chroma <= 1e-6 ? 0.0 : chroma / (1.0 - std::abs(2.0 * lightness - 1.0));
    double hue = 0.0;
    if (chroma > 1e-6) {
        if (hi == c.r) {
            hue = 60.0 * std::fmod((c.g - c.b) / chroma + 6.0, 6.0);
        } else if (hi == c.g) {
            hue = 60.0 * ((c.b - c.r) / chroma + 2.0);
        } else {
            hue = 60.0 * ((c.r - c.g) / chroma + 4.0);
        }
    }
    return {hue, saturation};
}

} // namespace

KEEL_TEST(ui_lit_and_unlit_parts_are_drawn_as_the_model_reads_them) {
    // What shows a meter's level and a lamp's state, as the readability model takes it, against the
    // pixels drawn (docs/VISUAL_SYSTEM.md §13). A segment or a dot lighter than its panel is a light
    // and adds part of the panel to itself; one darker is ink and covers. Each style, a light colour
    // and an ink, on a pale panel and a deep one: the centre of a lit cell and of an unlit one, read
    // back, stand as far apart as lookContrast's meter figure says. A lamp's lens, on and off, as its
    // lit-on-unlit figure says. Light is off, so no halo is drawn over the cells.
    base::NonRealtime nrt;
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(nrt, options);
    KEEL_REQUIRE(renderer.ok());
    const auto read = [&](Scene& scene, std::uint32_t w, std::uint32_t h) -> image::Image {
        DisplayList list;
        static_cast<void>(scene.paint(list));
        auto target = renderer.value()->createOffscreenTarget(w, h);
        gpu::RenderParams params;
        if (!target.ok() || !renderer.value()->render(list, *target.value(), params).ok()) {
            return {};
        }
        auto pixels = renderer.value()->readback(*target.value());
        return pixels.ok() ? std::move(pixels.value()) : image::Image{};
    };
    const auto at = [](const image::Image& img, float x, float y) {
        const std::uint8_t* p = img.pixel(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y));
        return Color::rgba8(p[0], p[1], p[2]);
    };
    struct Ground {
        const char* name;
        Color panel;
    };
    const std::array<Ground, 2> grounds{{{"pale", Color::hexRgb(0xf2efe8)}, {"deep", Color::hexRgb(0x1a1c22)}}};
    const std::array<Color, 2> colours{Color::hexRgb(0x2f5d8a), Color::hexRgb(0x7fe0ff)};
    int measured = 0;
    for (const Ground& g : grounds) {
        for (const std::string_view style : {"segments", "dots"}) {
            for (const Color colour : colours) {
                Theme theme = visual::systemTheme(visual::System::Studio);
                theme.setName(look::part::kMeterStyle, style);
                theme.setName(look::part::kPanelSurface, "flat");
                theme.setMetric(look::metric::kLight, 0.0f);
                theme.setColor(theme::kColorSurface, g.panel);
                theme.setColor(theme::kColorBackground, g.panel);
                for (const ThemeKey key : {theme::kColorMeterLow, theme::kColorMeterHigh, theme::kColorMeterPeak}) {
                    theme.setColor(key, colour);
                }
                Scene scene;
                scene.setSize({60.0f, 220.0f});
                scene.setTheme(theme);
                Backing& backing = scene.root().emplace<Backing>(g.panel);
                place(backing, {0.0f, 0.0f, 60.0f, 220.0f});
                Meter& meter = scene.root().emplace<Meter>(1, true);
                place(meter, {20.0f, 10.0f, 20.0f, 200.0f});
                const std::array<float, 1> level{0.05f}; // about halfway up
                meter.setLevels(level);
                meter.setAnimating(false);
                const image::Image img = read(scene, 60, 220);
                KEEL_REQUIRE(!img.empty());
                // The lowest cell is lit and the highest is not; their centres hold their colours.
                const Rect box = meter.sceneBounds();
                const double drawn = visual::contrast(at(img, box.center().x, box.bottom() - 4.0f), at(img, box.center().x, box.y + 4.0f));
                const double model = visual::lookContrast(theme, ColorVision::Typical).meter;
                std::printf("    %s %-8.*s #%06x: drawn %.2f, the model %.2f\n", g.name, static_cast<int>(style.size()), style.data(),
                            static_cast<unsigned>(colour.toRgba8() >> 8), drawn, model);
                KEEL_CHECK(std::abs(std::log(drawn / model)) < 0.05);
                ++measured;
            }
        }
        // A lamp switch, on and off, its lens at the key's centre.
        Theme theme = visual::systemTheme(visual::System::Studio);
        theme.setName(look::part::kToggleShape, "lamp");
        theme.setName(look::part::kPanelSurface, "flat");
        theme.setMetric(look::metric::kLight, 0.0f);
        theme.setMetric(look::metric::kShadow, 0.0f);
        theme.setColor(theme::kColorSurface, g.panel);
        theme.setColor(theme::kColorBackground, g.panel);
        // An unlit ink unlike the lit one darkened, which is what the lens off once was.
        theme.setColor(look::ink::kLit, colours[1]);
        theme.setColor(look::ink::kUnlit, Color::hexRgb(0x9aa8b8));
        std::array<image::Image, 2> drawn;
        for (const bool on : {false, true}) {
            Scene scene;
            scene.setSize({120.0f, 60.0f});
            scene.setTheme(theme);
            Backing& backing = scene.root().emplace<Backing>(g.panel);
            place(backing, {0.0f, 0.0f, 120.0f, 60.0f});
            Toggle& lamp = scene.root().emplace<Toggle>("", on);
            place(lamp, {10.0f, 10.0f, 100.0f, 40.0f});
            scene.layoutIfNeeded();
            for (int step = 0; step <= 10; ++step) {
                static_cast<void>(scene.frame(0.1 * step));
            }
            drawn[on ? 1 : 0] = read(scene, 120, 60);
            KEEL_REQUIRE(!drawn[on ? 1 : 0].empty());
        }
        // The lens is where the two drawings differ most: lit there when on, its unlit ink when off.
        int most = -1;
        float lx = 0.0f;
        float ly = 0.0f;
        for (std::uint32_t y = 0; y < 60; ++y) {
            for (std::uint32_t x = 0; x < 120; ++x) {
                const std::uint8_t* p = drawn[0].pixel(x, y);
                const std::uint8_t* q = drawn[1].pixel(x, y);
                const int d = std::abs(p[0] - q[0]) + std::abs(p[1] - q[1]) + std::abs(p[2] - q[2]);
                if (d > most) {
                    most = d;
                    lx = static_cast<float>(x);
                    ly = static_cast<float>(y);
                }
            }
        }
        const double lampDrawn = visual::contrast(at(drawn[1], lx, ly), at(drawn[0], lx, ly));
        const double lampModel = visual::lookContrast(theme, ColorVision::Typical).value;
        std::printf("    %s lamp: drawn %.2f, the model %.2f\n", g.name, lampDrawn, lampModel);
        KEEL_CHECK(std::abs(std::log(lampDrawn / lampModel)) < 0.05);
        ++measured;
    }
    KEEL_CHECK_EQ(measured, 10);
}

KEEL_TEST(ui_a_scroll_thumb_is_drawn_as_the_model_reads_it) {
    // A scroll bar's thumb against what it lies on, read back from its pixels, stands as far as the
    // model says (docs/VISUAL_SYSTEM.md §14): a thumb floating at six tenths; one lit in its groove,
    // which is the unlit colour laid on the panel opaque, though the ink here is not; one lit and
    // glowing (unlit, so no halo); one solid across a rail. The list has no box and the popup frame
    // is a panel, so the panel is every ground the figure reads.
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    base::NonRealtime nrt;
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(nrt, options);
    KEEL_REQUIRE(renderer.ok());
    const auto read = [&](Scene& scene, std::uint32_t w, std::uint32_t h) -> image::Image {
        DisplayList list;
        static_cast<void>(scene.paint(list));
        auto target = renderer.value()->createOffscreenTarget(w, h);
        gpu::RenderParams params;
        if (!target.ok() || !renderer.value()->render(list, *target.value(), params).ok()) {
            return {};
        }
        auto pixels = renderer.value()->readback(*target.value());
        return pixels.ok() ? std::move(pixels.value()) : image::Image{};
    };
    const auto at = [](const image::Image& img, float x, float y) {
        const std::uint8_t* p = img.pixel(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y));
        return Color::rgba8(p[0], p[1], p[2]);
    };
    int measured = 0;
    for (const bool pale : {true, false}) {
        const Color panel = pale ? Color::hexRgb(0xf2efe8) : Color::hexRgb(0x1a1c22);
        for (const std::string_view style : {"overlay", "groove", "glow", "rail"}) {
            Theme theme = visual::systemTheme(visual::System::Studio);
            theme.setName(look::part::kPanelSurface, "flat");
            // A groove lies in a list's well, unlike the panel, so a groove drawn in its own
            // translucent ink would not be the opaque one the model reads; the others need no well.
            theme.setName(look::part::kFieldShape, style == "groove" ? "box" : "underline");
            theme.setColor(look::ink::kWell, pale ? Color::hexRgb(0xc8ccd4) : Color::hexRgb(0x3a4050));
            theme.setName(look::part::kPopupFrame, "panel");
            theme.setName(look::part::kScrollbarStyle, style);
            theme.setMetric(look::metric::kLight, 0.0f);
            theme.setMetric(look::metric::kShadow, 0.0f);
            theme.setColor(theme::kColorSurface, panel);
            theme.setColor(theme::kColorBackground, panel);
            theme.setColor(look::ink::kUnlit, pale ? Color(0.0f, 0.0f, 0.0f, 0.25f) : Color(1.0f, 1.0f, 1.0f, 0.25f));
            theme.setColor(look::ink::kLit, pale ? Color::hexRgb(0x2f5d8a) : Color::hexRgb(0x7fe0ff));
            theme.setColor(look::ink::kMark, pale ? Color::hexRgb(0x20242c) : Color::hexRgb(0xe8ecf2));
            Scene scene;
            scene.setFonts(rig.fonts.get());
            scene.setSize({120.0f, 200.0f});
            scene.setTheme(theme);
            Backing& backing = scene.root().emplace<Backing>(panel);
            place(backing, {0.0f, 0.0f, 120.0f, 200.0f});
            ListView& list = scene.root().emplace<ListView>();
            list.setRows(std::vector<ListRow>(30));
            place(list, {20.0f, 10.0f, 80.0f, 180.0f});
            scene.layoutIfNeeded();
            const image::Image img = read(scene, 120, 200);
            KEEL_REQUIRE(!img.empty());
            // The thumb at the top of its track, a share of it as long as the rows in view.
            const Rect box = list.sceneBounds();
            const float track = box.height - 4.0f;
            const float thumb = std::clamp(track * box.height / list.contentHeight(), 20.0f, track);
            const float x = box.right() - 2.0f - 0.5f * ListView::kScrollbarWidth;
            const Color onThumb = at(img, x, box.y + 2.0f + 0.5f * thumb);
            // What it stands on: its groove, below it; otherwise the panel beside the bar.
            const Color under = style == "groove" ? at(img, x, box.y + 2.0f + thumb + 30.0f) : at(img, box.right() - 14.0f, box.y + 2.0f + 0.5f * thumb);
            const double drawn = visual::contrast(onThumb, under);
            const double model = visual::lookContrast(theme, ColorVision::Typical).scrollbar;
            std::printf("    %s %-7.*s: drawn %.2f, the model %.2f\n", pale ? "pale" : "deep", static_cast<int>(style.size()), style.data(),
                        drawn, model);
            KEEL_CHECK(std::abs(std::log(drawn / model)) < 0.05);
            ++measured;
        }
    }
    KEEL_CHECK_EQ(measured, 8);
}

KEEL_TEST(ui_state_marks_take_a_hairline_at_half_and_glass_at_both_ends) {
    // A selected tab marked only by its outline: at 100 % a hairline can fall across two pixels, half
    // in each, so the figure is the outline at half strength (§13), for the eyes that see it least.
    Theme outlined = visual::systemTheme(visual::System::Studio);
    outlined.setName(look::part::kTabStyle, "pill");
    outlined.setName(look::part::kPanelSurface, "flat");
    const Color panel = Color::hexRgb(0xe9edf3);
    outlined.setColor(theme::kColorSurface, panel);
    outlined.setColor(theme::kColorBackground, panel);
    outlined.setColor(look::ink::kKey, panel); // the face marks nothing
    const Color edge = Color::hexRgb(0x5b6475);
    outlined.setColor(look::ink::kEdge, edge);
    const double half = leastDifferenceSeen(Color::lerp(panel, edge, 0.5f), panel);
    const double full = leastDifferenceSeen(edge, panel);
    std::printf("    an outline alone: %.2f in the model; at half strength %.2f, at full %.2f\n", visual::lookContrast(outlined).tabShows, half, full);
    KEEL_CHECK_NEAR(visual::lookContrast(outlined).tabShows, half, 1.0e-6);
    KEEL_CHECK(full > half + 5.0);
    // A highlighted row on glass: the pane shows whatever lies behind it, so the row's fill is taken
    // against the pane at its lightest and its darkest. A fill a plain colour apart from the pane's
    // flat colour, toward white, comes close to its lightest.
    Theme glass = visual::systemTheme(visual::System::Glass);
    glass.setName(look::part::kMenuHighlight, "fill");
    // The pane flat, as the look lays it down: its colour at 55 % of its opacity over the background.
    const Color surface = glass.color(theme::kColorSurface);
    const Color pane = Color::lerp(glass.color(theme::kColorBackground).withAlpha(1.0f), surface.withAlpha(1.0f), surface.a * 0.55f);
    const Color fill = Color::lerp(pane, Color::white(), 0.3f);
    glass.setColor(look::ink::kHighlight, fill);
    const double flat = leastDifferenceSeen(fill, pane);
    std::printf("    a fill on glass: %.2f in the model, %.2f against the pane's flat colour\n", visual::lookContrast(glass).highlightShows, flat);
    KEEL_CHECK(flat >= 10.0);
    KEEL_CHECK(visual::lookContrast(glass).highlightShows < flat - 1.0);
}

KEEL_TEST(ui_high_contrast_holds_every_pair_at_the_higher_rule_and_keeps_the_hues) {
    // Every appearance Keel can hand a product - its dark and light, the eighteen systems, a hundred
    // generated ones - made high-contrast. The look's pairs meet kHighContrast, and so do the pairs
    // Keel's widgets draw when no look draws them, read straight from the tokens they paint with:
    // words on every ground, the accent on every ground (the lit part of a scale on its track among
    // them), outlines at 3:1, the focus ring, a meter's colours on its track, words on a selection.
    // Secondary text, which is also a disabled control's words and a placeholder, stays apart from
    // the text. And the theme is still itself: a saturated accent keeps its hue.
    std::vector<std::pair<std::string, Theme>> themes;
    themes.emplace_back("Keel dark", Theme::defaultDark());
    themes.emplace_back("Keel light", Theme::defaultLight());
    for (int i = 0; i < static_cast<int>(visual::System::Count); ++i) {
        const auto system = static_cast<visual::System>(i);
        themes.emplace_back(std::string(visual::systemName(system)), visual::systemTheme(system));
    }
    for (std::uint32_t seed = 1; seed <= 100; ++seed) {
        visual::Concept c = visual::generateSystem(seed);
        themes.emplace_back(c.name + " (seed " + std::to_string(seed) + ")", std::move(c.theme));
    }
    const std::array<ThemeKey, 4> grounds{theme::kColorBackground, theme::kColorSurface, theme::kColorSurfaceRaised, theme::kColorTrack};
    const visual::ReadabilityRule& rule = visual::kHighContrast;
    int failing = 0;
    double worstWords = 99.0;
    double worstAccent = 99.0;
    double worstBorder = 99.0;
    double worstApart = 99.0;
    int unsettled = 0;
    for (const auto& [name, original] : themes) {
        const Theme t = visual::highContrast(original);
        // Settled: made high-contrast again, a high-contrast theme is itself. One whose passes ran out
        // mid-way would move again.
        if (visual::themeJson(visual::highContrast(t)) != visual::themeJson(t)) {
            std::printf("    %s: made high-contrast again, it moves\n", name.c_str());
            ++unsettled;
        }
        // Each ground as words meet it: as it is, and under the hover and pressed overlays; and every
        // figure as the eyes that see it closest see it, typical or one of the dichromacies (§13).
        const auto least = [&](Color ink) {
            double l = 99.0;
            for (const ThemeKey g : grounds) {
                const Color ground = t.color(g);
                for (const ThemeKey state : {theme::kColorHover, theme::kColorPressed}) {
                    const Color overlay = t.color(state, Color::transparent());
                    l = std::min(l, leastContrastSeen(ink, Color::lerp(ground, overlay.withAlpha(1.0f), overlay.a)));
                }
                l = std::min(l, leastContrastSeen(ink, ground));
            }
            return l;
        };
        const double words = std::min(least(t.color(theme::kColorText)), least(t.color(theme::kColorTextMuted)));
        const double accent = least(t.color(theme::kColorAccent));
        const double border = least(t.color(theme::kColorBorder));
        const double focus = least(t.color(theme::kColorFocus));
        double meters = 99.0;
        for (const ThemeKey m : {theme::kColorMeterLow, theme::kColorMeterHigh, theme::kColorMeterPeak}) {
            meters = std::min(meters, leastContrastSeen(t.color(m), t.color(theme::kColorTrack)));
        }
        // Words over a selection laid on each ground (the grounds are opaque).
        const Color selection = t.color(theme::kColorSelection);
        double selected = 99.0;
        for (const ThemeKey g : grounds) {
            const Color under = Color::lerp(t.color(g), selection.withAlpha(1.0f), selection.a);
            selected = std::min(selected, leastContrastSeen(t.color(theme::kColorText), under));
        }
        const double apart = leastContrastSeen(t.color(theme::kColorText), t.color(theme::kColorTextMuted));
        const bool look = !t.name(look::kAll).empty() ? visual::meets(visual::lookContrast(t), rule) : true;
        const bool classic = words >= rule.text && accent >= rule.graphics && border >= 3.0 && focus >= rule.graphics &&
                             meters >= rule.graphics && selected >= rule.text && apart >= visual::kHighContrastApart;
        worstWords = std::min(worstWords, words);
        worstAccent = std::min(worstAccent, accent);
        worstBorder = std::min(worstBorder, border);
        worstApart = std::min(worstApart, apart);
        if (!look || !classic) {
            ++failing;
            std::printf("    %s: words %.2f accent %.2f border %.2f focus %.2f meters %.2f selected %.2f secondary apart %.2f, look %s\n",
                        name.c_str(), words, accent, border, focus, meters, selected, apart, look ? "meets" : "short");
            if (!look) {
                print("  its look's pairs", visual::lookContrast(t));
            }
        }
        // Still itself: a saturated accent keeps its hue within 20 degrees.
        const auto [hueBefore, saturation] = hueOf(original.color(theme::kColorAccent));
        const auto [hueAfter, saturationAfter] = hueOf(t.color(theme::kColorAccent));
        if (saturation > 0.3 && saturationAfter > 0.1) {
            const double shift = std::abs(std::fmod(hueAfter - hueBefore + 540.0, 360.0) - 180.0);
            if (shift > 20.0) {
                std::printf("    %s: the accent's hue moved %.0f degrees\n", name.c_str(), shift);
                ++failing;
            }
        }
    }
    std::printf("    %zu themes made high-contrast: the worst words %.2f, accent %.2f, outline %.2f, secondary text from text %.2f\n",
                themes.size(), worstWords, worstAccent, worstBorder, worstApart);
    KEEL_CHECK_EQ(failing, 0);
    KEEL_CHECK_EQ(unsettled, 0);
    // The figure comes from Keel's own dark theme, which keeps its secondary text this far apart.
    KEEL_CHECK(visual::contrast(Theme::defaultDark().color(theme::kColorText), Theme::defaultDark().color(theme::kColorTextMuted)) >=
               visual::kHighContrastApart);
    KEEL_CHECK_EQ(themes.size(), std::size_t{2 + static_cast<std::size_t>(visual::System::Count) + 100});
}

KEEL_TEST(ui_high_contrast_takes_away_what_cannot_be_read_flat) {
    // Glass over scenery, a texture, a glow: each can be answered by measuring on the pixels, but not
    // held to 7:1 on every pixel. A high-contrast theme draws without them and keeps the shapes.
    const Theme glass = visual::highContrast(visual::systemTheme(visual::System::Glass));
    KEEL_CHECK(glass.name(look::part::kPanelSurface) == "flat");
    KEEL_CHECK(glass.name(look::part::kFieldShape) == "box");
    KEEL_CHECK(glass.name(look::part::kButtonShape) == "flat");
    KEEL_CHECK(glass.name(look::part::kTooltipShape) == "box");
    KEEL_CHECK(glass.name(look::part::kKnobCap) == "flat");
    KEEL_CHECK_EQ(glass.metric(look::metric::kTexture, -1.0f), 0.0f);
    KEEL_CHECK_EQ(glass.metric(look::metric::kLight, -1.0f), 0.0f);
    KEEL_CHECK_EQ(glass.color(theme::kColorSurface).a, 1.0f);
    // Shapes that were not glass are left as they were.
    const Theme lab = visual::highContrast(visual::systemTheme(visual::System::Laboratory));
    KEEL_CHECK(lab.name(look::part::kKnobCap) == visual::systemTheme(visual::System::Laboratory).name(look::part::kKnobCap));
    KEEL_CHECK(lab.name(look::part::kTabStyle) == "folder");
    // The focus ring and the outlines drawn wider, and a track, as deep as its panel, outlined.
    KEEL_CHECK(lab.metric(theme::kMetricFocusRing, 0.0f) >= 3.0f);
    KEEL_CHECK(lab.metric(theme::kMetricBorder, 0.0f) >= 1.5f);
    KEEL_CHECK(lab.metric(theme::kMetricTrackOutline, 0.0f) >= 1.5f);
    KEEL_CHECK_EQ(visual::systemTheme(visual::System::Laboratory).metric(theme::kMetricTrackOutline, 0.0f), 0.0f);
}

KEEL_TEST(ui_a_high_contrast_meter_shows_its_empty_range) {
    // Made high-contrast, a meter's empty range is a ground as deep as its panel (docs/VISUAL_SYSTEM.md
    // §15). Each appearance's meter, one channel lit to three tenths on its panel, read back at 200 %:
    // the empty range's most distinct pixel against the panel. Keel's own meter and a look's both
    // outline the range in the border colour, held 3:1 from every ground. Before a look's did, its
    // empty range stood 1.00:1 from the panel in six of the twenty-four concepts, 1.64:1 at best.
    base::NonRealtime nrt;
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(nrt, options);
    KEEL_REQUIRE(renderer.ok());
    std::vector<std::pair<std::string, Theme>> themes;
    themes.emplace_back("Keel dark", Theme::defaultDark());
    themes.emplace_back("Keel light", Theme::defaultLight());
    for (int i = 0; i < static_cast<int>(visual::System::Count); ++i) {
        const auto system = static_cast<visual::System>(i);
        themes.emplace_back(std::string(visual::systemName(system)), visual::systemTheme(system));
    }
    for (std::uint32_t seed = 1; seed <= 24; ++seed) {
        visual::Concept c = visual::generateSystem(seed);
        themes.emplace_back(c.name + " (seed " + std::to_string(seed) + ")", std::move(c.theme));
    }
    double worstOwn = 99.0;
    double worstLook = 99.0;
    std::string worstLookName;
    int own = 0;
    for (const auto& [name, original] : themes) {
        const Theme t = visual::highContrast(original);
        Scene scene;
        scene.setSize({60.0f, 140.0f});
        scene.setTheme(t);
        const Color panel = t.color(theme::kColorSurface);
        Backing& backing = scene.root().emplace<Backing>(panel);
        place(backing, {0.0f, 0.0f, 60.0f, 140.0f});
        Meter& meter = scene.root().emplace<Meter>(1, true);
        place(meter, {20.0f, 10.0f, 20.0f, 120.0f});
        meter.setLevels(std::array<float, 1>{0.01f}); // -40 dB: three tenths lit
        meter.setAnimating(false);
        DisplayList list;
        static_cast<void>(scene.paint(list));
        auto target = renderer.value()->createOffscreenTarget(120, 280);
        KEEL_REQUIRE(target.ok());
        gpu::RenderParams params;
        params.scale = 2.0f;
        params.clearColor = panel;
        KEEL_REQUIRE(renderer.value()->render(list, *target.value(), params).ok());
        auto pixels = renderer.value()->readback(*target.value());
        KEEL_REQUIRE(pixels.ok());
        const image::Image& img = pixels.value();
        const Rect box = meter.sceneBounds();
        double shows = 1.0;
        for (float y = box.y + box.height * 0.15f; y < box.y + box.height * 0.45f; y += 2.0f) {
            for (float x = box.x; x < box.right(); x += 0.5f) {
                const std::uint8_t* p = img.pixel(static_cast<std::uint32_t>(x * 2.0f), static_cast<std::uint32_t>(y * 2.0f));
                shows = std::max(shows, visual::contrast(Color::rgba8(p[0], p[1], p[2]), panel));
            }
        }
        const bool looked = !t.name(look::kAll).empty() || !t.name(look::kMeter).empty();
        if (looked) {
            if (shows < worstLook) {
                worstLook = shows;
                worstLookName = name;
            }
        } else {
            worstOwn = std::min(worstOwn, shows);
            ++own;
        }
        std::printf("    %-34s %s, its empty range %.2f:1 from the panel\n", name.c_str(), looked ? "a look's meter" : "Keel's own meter", shows);
    }
    std::printf("    the least: Keel's own meter %.2f:1 (%d themes), a look's %.2f:1 (%s)\n", worstOwn, own, worstLook, worstLookName.c_str());
    KEEL_CHECK(own >= 3);
    KEEL_CHECK(worstOwn >= 3.0);
    KEEL_CHECK(worstLook >= 3.0);
}

KEEL_TEST(ui_generated_systems_repeat_meet_the_rule_and_vary) {
    // The same seed, the same concept: its name, its pitch and every token.
    for (std::uint32_t seed = 1; seed <= 6; ++seed) {
        const visual::Concept a = visual::generateSystem(seed);
        const visual::Concept b = visual::generateSystem(seed);
        KEEL_CHECK(a.name == b.name);
        KEEL_CHECK(a.description == b.description);
        KEEL_CHECK(visual::themeJson(a.theme) == visual::themeJson(b.theme));
    }
    // Popups, lists and scroll bars came later, drawn after every earlier choice, so a seed still
    // names the concept it named before them (docs/VISUAL_SYSTEM.md §14): these are the names the
    // first seeds gave on 2026-10-01, before them.
    for (const auto& [seed, name] : std::array<std::pair<std::uint32_t, std::string_view>, 3>{
             {{1u, "Brushed Instrument"}, {2u, "Field Archive"}, {3u, "Scrawled Wall"}}}) {
        const std::string named = visual::generateSystem(seed).name;
        if (named != name) {
            std::printf("    seed %u is named \"%s\", not \"%.*s\"\n", seed, named.c_str(), static_cast<int>(name.size()), name.data());
        }
        KEEL_CHECK(named == name);
    }
    // A thousand seeds: every concept meets the rule, and the worst of each pair is printed.
    constexpr std::uint32_t kSeeds = 1000;
    visual::LookContrast worst;
    for (double visual::LookContrast::*pair : kPairs) {
        worst.*pair = 99.0;
    }
    int failing = 0;
    std::set<std::string> names;
    std::set<std::string> materials;
    std::set<std::string> grounds;
    std::set<std::uint64_t> parts;
    constexpr std::array<std::string_view, 10> kAspects{"Palette: ", "Material: ", "Knobs: ", "Faders: ", "Switches and buttons: ",
                                                        "Tabs, fields and menus: ", "Lists: ", "Meters: ", "Panel: ", "Type: "};
    int malformed = 0;
    for (std::uint32_t seed = 1; seed <= kSeeds; ++seed) {
        const visual::Concept c = visual::generateSystem(seed);
        const visual::LookContrast k = visual::lookContrast(c.theme);
        if (!visual::meets(k)) {
            ++failing;
            char name[48];
            std::snprintf(name, sizeof(name), "seed %u fails", seed);
            print(name, k);
        }
        for (double visual::LookContrast::*pair : kPairs) {
            if (pair != &visual::LookContrast::indicator || k.pointer) { // a knob with no pointer has no pointer's figure
                worst.*pair = std::min(worst.*pair, k.*pair);
            }
        }
        // The pitch: one line per aspect, in order, each with words after its heading and no gap
        // where a choice had no words.
        std::vector<std::string> lines;
        for (std::size_t at = 0; at <= c.description.size();) {
            const std::size_t end = std::min(c.description.find('\n', at), c.description.size());
            lines.push_back(c.description.substr(at, end - at));
            at = end + 1;
        }
        bool wellFormed = lines.size() == kAspects.size();
        for (std::size_t i = 0; wellFormed && i < lines.size(); ++i) {
            wellFormed = lines[i].rfind(kAspects[i], 0) == 0 && lines[i].size() > kAspects[i].size() + 2 &&
                         lines[i].find("  ") == std::string::npos && lines[i].find(" ,") == std::string::npos && lines[i].back() != ' ';
        }
        malformed += wellFormed ? 0 : 1;
        if (wellFormed) {
            materials.insert(lines[1]);
            const std::string& panel = lines[8];
            const std::size_t on = panel.find(" on a ");
            grounds.insert(on == std::string::npos ? std::string() : panel.substr(on, panel.find(" ground") - on));
        }
        names.insert(c.name);
        std::uint64_t h = 1469598103934665603ull;
        for (const ThemeKey part : {look::part::kKnobCap, look::part::kKnobIndicator, look::part::kKnobScale, look::part::kSliderTrack,
                                    look::part::kSliderThumb, look::part::kToggleShape, look::part::kButtonShape,
                                    look::part::kPanelSurface, look::part::kPanelEdge, look::part::kMeterStyle}) {
            h = (h ^ c.theme.nameKey(part)) * 1099511628211ull;
        }
        parts.insert(h);
    }
    print("worst of 1000 seeds", worst);
    std::printf("    %zu names, %zu choices of parts, %zu materials, %zu grounds in %u seeds\n", names.size(), parts.size(), materials.size(),
                grounds.size(), kSeeds);
    KEEL_CHECK_EQ(failing, 0);
    KEEL_CHECK_EQ(malformed, 0);
    // Seeds a run of 20,000 found short (docs/VISUAL_SYSTEM.md §14): three from before lists, whose
    // key went to black for the selected tab's mark and took the secondary text with it, and one
    // whose text went to the other pole for a list's sake.
    for (const std::uint32_t seed : {5316u, 7307u, 10209u, 19691u}) {
        const visual::LookContrast found = visual::lookContrast(visual::generateSystem(seed).theme);
        if (!visual::meets(found)) {
            char name[48];
            std::snprintf(name, sizeof(name), "seed %u fails", seed);
            print(name, found);
        }
        KEEL_CHECK(visual::meets(found));
    }
    // Variety: every family's material and every mood's ground turn up, and names and combinations
    // of parts rarely repeat.
    KEEL_CHECK_EQ(materials.size(), std::size_t{6});
    KEEL_CHECK_EQ(grounds.size(), std::size_t{3});
    KEEL_CHECK(names.size() >= 400);
    KEEL_CHECK(parts.size() >= 800);
}

KEEL_TEST(ui_lists_popups_and_scroll_bars_read_the_faces_they_are_drawn_on) {
    // Each figure of docs/VISUAL_SYSTEM.md §14 reads the ink its part is drawn on, shown as the
    // pairs above are: that ink painted in its words' own colour takes the figure to 1:1.
    const Theme base = visual::systemTheme(visual::System::Studio);
    const Color text = base.color(theme::kColorText);
    const Color muted = base.color(theme::kColorTextMuted);
    // A menu's words on its popup: on the popup's own face for a card, an outline or a sketch, on the
    // panel for a panel frame, and on glass partly, since it frosts the editor under it.
    for (const char* frame : {"card", "outline", "sketch"}) {
        Theme t = base;
        t.setName(look::part::kPopupFrame, frame);
        t.setColor(look::ink::kPopup, text);
        KEEL_CHECK(visual::lookContrast(t).popup < 1.05);
        t.setColor(look::ink::kPopup, muted);
        KEEL_CHECK(visual::lookContrast(t).popupMuted < 1.05);
    }
    Theme panelFrame = base;
    panelFrame.setName(look::part::kPopupFrame, "panel");
    panelFrame.setColor(look::ink::kPopup, text);
    KEEL_CHECK_NEAR(visual::lookContrast(panelFrame).popup, visual::lookContrast(panelFrame).text, 1.0e-9);
    Theme glassFrame = base;
    glassFrame.setName(look::part::kPopupFrame, "glass");
    glassFrame.setColor(look::ink::kPopup, text);
    const double frosted = visual::lookContrast(glassFrame).popup;
    std::printf("    a glass popup in its words' colour: %.2f\n", frosted);
    KEEL_CHECK(frosted > 1.05 && frosted < 0.9 * visual::lookContrast(base).text);
    // A list's words on its well, on every other row's shade of it, and its titles on their band.
    Theme well = base;
    well.setColor(look::ink::kWell, text);
    KEEL_CHECK(visual::lookContrast(well).row < 1.05);
    Theme striped = base;
    striped.setName(look::part::kListRows, "stripes");
    KEEL_CHECK(visual::lookContrast(striped).row < visual::lookContrast(base).row);
    Theme banded = base;
    banded.setName(look::part::kListHeader, "band");
    KEEL_CHECK(visual::lookContrast(banded).rowMuted < visual::lookContrast(base).rowMuted);
    // A scroll bar's thumb: drawn in the colour it lies on, it is not there. A groove is the unlit
    // colour laid on the panel; the others lie on the panel itself among their grounds.
    const Color panel = base.color(theme::kColorSurface);
    const Color groove = base.color(look::ink::kUnlit);
    for (const char* style : {"overlay", "groove", "glow", "rail", "sketch"}) {
        Theme t = base;
        t.setName(look::part::kScrollbarStyle, style);
        t.setColor(look::ink::kThumb, std::string_view(style) == "groove" ? groove : panel);
        const double figure = visual::lookContrast(t).scrollbar;
        if (figure >= 1.05) {
            std::printf("    a %s thumb in its ground's colour measures %.2f\n", style, figure);
        }
        KEEL_CHECK(figure < 1.05);
    }
    // Every ground counts, not the panel alone: in a list's well's colour, or a menu popup's, a
    // thumb is not there for the list or the menu, whatever it does on the panel.
    Theme grounds = base;
    grounds.setColor(look::ink::kWell, Color::hexRgb(0xc9d3e0));
    grounds.setName(look::part::kPopupFrame, "card");
    grounds.setColor(look::ink::kPopup, Color::hexRgb(0xdde4ee));
    for (const char* style : {"overlay", "rail"}) {
        for (const Color ground : {Color::hexRgb(0xc9d3e0), Color::hexRgb(0xdde4ee)}) {
            Theme t = grounds;
            t.setName(look::part::kScrollbarStyle, style);
            t.setColor(look::ink::kThumb, ground);
            KEEL_CHECK(visual::lookContrast(t).scrollbar < 1.05);
        }
    }
    // A thumb that falls short is given an ink of its own, and nothing else moves: the system meets
    // WCAG AA in every other pair.
    Theme faint = base;
    faint.setName(look::part::kScrollbarStyle, "rail");
    faint.setColor(look::ink::kThumb, Color::hexRgb(0xe8eaee));
    KEEL_REQUIRE(visual::lookContrast(faint).scrollbar < 3.0);
    const Theme fixed = visual::readable(faint, visual::kWcagAA);
    std::printf("    a faint rail thumb: %.2f, then %.2f; changed: %s\n", visual::lookContrast(faint).scrollbar,
                visual::lookContrast(fixed).scrollbar, visual::themeJsonChanges(faint, fixed).c_str());
    KEEL_CHECK(visual::lookContrast(fixed).scrollbar >= 3.0);
    Theme undone = fixed;
    undone.setColor(look::ink::kThumb, faint.color(look::ink::kThumb));
    KEEL_CHECK(visual::themeJsonChanges(faint, undone) == visual::themeJsonChanges(faint, faint));
    // High contrast: a popup stands off the editor by an outline, and a thumb is solid.
    const Theme studio = visual::highContrast(base);
    KEEL_CHECK(studio.name(look::part::kPopupFrame) == "outline");
    KEEL_CHECK(studio.name(look::part::kScrollbarStyle) == "rail");
    const Theme glassy = visual::highContrast(visual::systemTheme(visual::System::Glass));
    KEEL_CHECK(glassy.name(look::part::kPopupFrame) == "outline");
    const Theme lab = visual::highContrast(visual::systemTheme(visual::System::Laboratory));
    KEEL_CHECK(lab.name(look::part::kPopupFrame) == "panel");
    KEEL_CHECK(lab.name(look::part::kScrollbarStyle) == "rail");
}

KEEL_TEST(ui_label_line_box_is_where_its_text_goes) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    Label& label = rig.scene.root().emplace<Label>("Level", theme::kFontLabel);
    place(label, {10.0f, 10.0f, 200.0f, 40.0f});
    rig.scene.layoutIfNeeded();
    const float width = label.textWidth();
    KEEL_REQUIRE(width > 10.0f);
    const Rect start = label.textBounds();
    KEEL_CHECK_NEAR(start.x, 0.0f, 1e-4f);
    KEEL_CHECK_NEAR(start.width, width, 1e-4f);
    KEEL_CHECK_NEAR(start.y + start.height * 0.5f, 20.0f, 1e-4f); // centred in the label's height
    KEEL_CHECK(start.height > 8.0f && start.height < 40.0f);
    label.setAlign(TextAlign::Center);
    KEEL_CHECK_NEAR(label.textBounds().x, (200.0f - width) * 0.5f, 1e-4f);
    label.setAlign(TextAlign::End);
    KEEL_CHECK_NEAR(label.textBounds().x, 200.0f - width, 1e-4f);
    KEEL_CHECK_NEAR(label.textBounds().y, start.y, 1e-4f);
}
