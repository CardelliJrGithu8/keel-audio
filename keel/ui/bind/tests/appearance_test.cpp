// A product's choice of appearance (docs/VISUAL_SYSTEM.md §11):
// - what it offers goes on the scene, its default first, and the person's choice at once;
// - the choice is kept per person and product, in a file beside the product's presets, which a
//   foreign or broken file never disturbs;
// - every open editor of the product follows a choice made in one of them, and no other does;
// - the picker shows the choice, makes it, and follows a choice made elsewhere;
// - an editor offers before it builds, and only the side that opens it for a person remembers.
// Every file here lives in a folder of the test's own; nothing reads or writes a person's choice.

#include <keel/base/file.hpp>
#include <keel/base/path.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/bind/appearance.hpp>
#include <keel/ui/bind/binding.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/core/visual_design.hpp>
#include <keel/ui/text/font.hpp>
#include <keel/ui/widgets/looks.hpp>
#include <keel/ui/widgets/menu.hpp>
#include <keel/ui/widgets/visual_systems.hpp>

#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#if KEEL_OS_WINDOWS
#include <windows.h>
#endif

using namespace keel;
using namespace keel::ui;
using keel::processor::testing::GainModel;

namespace {

namespace fs = std::filesystem;

struct TempDir {
    fs::path path;
    TempDir() {
        std::error_code ec;
        path = fs::temp_directory_path(ec) / ("keel-appearance-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    [[nodiscard]] std::string file(const char* name) const { return base::utf8FromPath(path / name); }
};

const Color kDarkInk = Color::hexRgb(0x101418);
const Color kLightInk = Color::hexRgb(0xf4f6f8);
const Color kNightInk = Color::hexRgb(0x05060a);

/// Three choices a person can tell apart by one token: the background.
std::vector<Appearance::Choice> threeChoices() {
    std::vector<Appearance::Choice> choices(3);
    const std::array<std::pair<const char*, Color>, 3> kinds{{{"dark", kDarkInk}, {"light", kLightInk}, {"night", kNightInk}}};
    for (std::size_t i = 0; i < choices.size(); ++i) {
        choices[i].id = kinds[i].first;
        choices[i].name = std::string(1, static_cast<char>(kinds[i].first[0] - 'a' + 'A')) + (kinds[i].first + 1);
        choices[i].theme = Theme::defaultDark();
        choices[i].theme.setColor(theme::kColorBackground, kinds[i].second);
    }
    return choices;
}

Color background(const Scene& scene) { return scene.theme().color(theme::kColorBackground); }

std::string read(const base::NonRealtime& nrt, const std::string& file) {
    base::Result<std::vector<std::byte>> bytes = base::readFile(nrt, file.c_str());
    return bytes.ok() ? std::string(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()) : std::string();
}

void write(const base::NonRealtime& nrt, const std::string& file, std::string_view text) {
    static_cast<void>(base::writeFile(nrt, file.c_str(), std::as_bytes(std::span<const char>(text.data(), text.size()))));
}

std::string kept(const base::NonRealtime& nrt, const std::string& file, std::string_view key = "appearance") {
    base::Result<state::Tree> tree = state::json::decode(read(nrt, file));
    return tree.ok() ? tree.value().get<std::string>(key, std::string()) : std::string();
}

/// The three choices, with night marked as the product's high-contrast one.
std::vector<Appearance::Choice> markedChoices() {
    std::vector<Appearance::Choice> choices = threeChoices();
    choices[2].highContrast = true;
    return choices;
}

SystemPreferences asking(bool highContrast) {
    SystemPreferences preferences;
    preferences.highContrast = highContrast;
    return preferences;
}

} // namespace

KEEL_TEST(ui_appearance_puts_the_default_on_and_the_chosen_one_at_once) {
    Scene scene;
    Appearance appearance(scene);
    KEEL_CHECK_EQ(appearance.current(), std::size_t{0});
    KEEL_CHECK(!appearance.choose(0)); // nothing offered: nothing to choose
    appearance.offer(threeChoices());
    KEEL_CHECK(background(scene) == kDarkInk); // the default, on at once
    int told = 0;
    const Appearance::Observer token = appearance.addObserver([&told] { ++told; });
    KEEL_CHECK(appearance.choose(2));
    KEEL_CHECK_EQ(appearance.current(), std::size_t{2});
    KEEL_CHECK(background(scene) == kNightInk);
    KEEL_CHECK_EQ(told, 1);
    KEEL_CHECK(appearance.choose("light"));
    KEEL_CHECK(background(scene) == kLightInk);
    // Out of range, or not offered: nothing changes and nobody is told.
    KEEL_CHECK(!appearance.choose(3));
    KEEL_CHECK(!appearance.choose("sepia"));
    KEEL_CHECK_EQ(appearance.current(), std::size_t{1});
    KEEL_CHECK_EQ(told, 2);
    appearance.removeObserver(token);
    KEEL_CHECK(appearance.choose(0));
    KEEL_CHECK_EQ(told, 2);
    // Offered again with the chosen id still there: the choice stays, wherever it moved to.
    KEEL_CHECK(appearance.choose("night"));
    std::vector<Appearance::Choice> reordered = threeChoices();
    std::swap(reordered[0], reordered[2]);
    appearance.offer(std::move(reordered));
    KEEL_CHECK_EQ(appearance.current(), std::size_t{0});
    KEEL_CHECK(background(scene) == kNightInk);
}

KEEL_TEST(ui_appearance_keeps_the_choice_per_person_and_product) {
    const base::NonRealtime nrt;
    const TempDir dir;
    const std::string file = base::utf8FromPath(dir.path / "Vendor" / "Product" / "Interface.json");
    {
        // No file yet: the default, and nothing written until the person chooses.
        Scene scene;
        Appearance appearance(scene);
        appearance.offer(threeChoices());
        appearance.remember(nrt, file);
        KEEL_CHECK_EQ(appearance.current(), std::size_t{0});
        KEEL_CHECK(!fs::exists(file));
        KEEL_CHECK(appearance.choose("night")); // makes the product's folders
        KEEL_CHECK(kept(nrt, file) == "night");
    }
    {
        // The next editor opens in it, whether it remembers before or after it offers.
        Scene first;
        Appearance offeredFirst(first);
        offeredFirst.offer(threeChoices());
        offeredFirst.remember(nrt, file);
        KEEL_CHECK_EQ(offeredFirst.current(), std::size_t{2});
        KEEL_CHECK(background(first) == kNightInk);
        Scene second;
        Appearance rememberedFirst(second);
        rememberedFirst.remember(nrt, file);
        rememberedFirst.offer(threeChoices());
        KEEL_CHECK(background(second) == kNightInk);
    }
    // What else the file keeps stays: only the choice is written.
    write(nrt, file, R"({"appearance": "dark", "zoom": 1.25})");
    {
        Scene scene;
        Appearance appearance(scene);
        appearance.offer(threeChoices());
        appearance.remember(nrt, file);
        KEEL_CHECK(appearance.choose("light"));
        base::Result<state::Tree> tree = state::json::decode(read(nrt, file));
        KEEL_REQUIRE(tree.ok());
        KEEL_CHECK(tree.value().get<std::string>("appearance", std::string()) == "light");
        KEEL_CHECK_NEAR(tree.value().get<double>("zoom", 0.0), 1.25, 1e-9);
    }
    // A choice the product no longer offers, or a file that is not JSON: the default, and the file
    // left exactly as it was until the person chooses.
    for (const std::string_view text : {std::string_view(R"({"appearance": "sepia"})"), std::string_view("not json {")}) {
        write(nrt, file, text);
        Scene scene;
        Appearance appearance(scene);
        appearance.offer(threeChoices());
        appearance.remember(nrt, file);
        KEEL_CHECK_EQ(appearance.current(), std::size_t{0});
        KEEL_CHECK(background(scene) == kDarkInk);
        KEEL_CHECK(read(nrt, file) == text);
    }
    // The place a product keeps it: beside its presets, under its vendor and its name.
    const std::string where = interfacePreferencesFileFor("Cardelli Plugins", "Test Product");
    if (!where.empty()) {
        const fs::path path(where);
        KEEL_CHECK(path.filename() == "Interface.json");
        KEEL_CHECK(path.parent_path().filename() == "Test Product");
        KEEL_CHECK(path.parent_path().parent_path().filename() == "Cardelli Plugins");
    }
}

KEEL_TEST(ui_appearance_open_editors_of_a_product_follow_one_another) {
    const base::NonRealtime nrt;
    const TempDir dir;
    const std::string mine = dir.file("Mine.json");
    const std::string theirs = dir.file("Theirs.json");
    Scene a;
    Scene b;
    Scene c;
    Scene d;
    Scene e;
    Appearance first(a);
    Appearance second(b);
    Appearance otherProduct(c);
    Appearance unremembered(d);
    Appearance fewer(e);
    for (Appearance* appearance : {&first, &second, &otherProduct, &unremembered}) {
        appearance->offer(threeChoices());
    }
    std::vector<Appearance::Choice> two = threeChoices();
    two.pop_back(); // offers no "night"
    fewer.offer(std::move(two));
    first.remember(nrt, mine);
    second.remember(nrt, mine);
    fewer.remember(nrt, mine);
    otherProduct.remember(nrt, theirs);
    int secondTold = 0;
    static_cast<void>(second.addObserver([&secondTold] { ++secondTold; }));

    KEEL_REQUIRE(first.choose("light"));
    KEEL_CHECK(background(b) == kLightInk); // the other editor of the product follows
    KEEL_CHECK_EQ(second.current(), std::size_t{1});
    KEEL_CHECK_EQ(secondTold, 1);
    KEEL_CHECK(background(e) == kLightInk);
    KEEL_CHECK(background(c) == kDarkInk); // another product does not
    KEEL_CHECK(background(d) == kDarkInk); // nor an editor that keeps nothing
    // A choice one editor does not offer leaves it as it was.
    KEEL_REQUIRE(second.choose("night"));
    KEEL_CHECK(background(a) == kNightInk);
    KEEL_CHECK(background(e) == kLightInk);
    KEEL_CHECK_EQ(fewer.current(), std::size_t{1});
    // One that has closed is not told.
    {
        Scene f;
        Appearance closing(f);
        closing.offer(threeChoices());
        closing.remember(nrt, mine);
    }
    KEEL_CHECK(first.choose("dark"));
    KEEL_CHECK(background(b) == kDarkInk);
}

KEEL_TEST(ui_appearance_follows_the_system_s_high_contrast_and_keeps_a_choice_for_it) {
    // Windows' high contrast (docs/VISUAL_SYSTEM.md §15): while the system asks for it, the
    // product's high-contrast choice is on, or the one the person chose at such a time, kept under a
    // key of its own; when it stops asking, the person's other choice comes back.
    const base::NonRealtime nrt;
    const TempDir dir;
    const std::string file = dir.file("Interface.json");
    Scene scene;
    Appearance appearance(scene);
    appearance.offer(markedChoices());
    appearance.remember(nrt, file);
    KEEL_REQUIRE(appearance.choose("light"));
    int told = 0;
    static_cast<void>(appearance.addObserver([&told] { ++told; }));
    KEEL_CHECK(!appearance.followingHighContrast());
    appearance.followSystem(asking(true));
    KEEL_CHECK(appearance.followingHighContrast());
    KEEL_CHECK(background(scene) == kNightInk); // the product's own, at once
    KEEL_CHECK_EQ(told, 1);
    appearance.followSystem(asking(true)); // asked again: nothing changes
    KEEL_CHECK_EQ(told, 1);
    // A choice made now is for these times: written under its own key, the other left as it was.
    KEEL_REQUIRE(appearance.choose("dark"));
    KEEL_CHECK(kept(nrt, file) == "light");
    KEEL_CHECK(kept(nrt, file, "appearanceHighContrast") == "dark");
    // The system stops asking, and asks again: each time the choice kept for it.
    appearance.followSystem(asking(false));
    KEEL_CHECK(background(scene) == kLightInk);
    appearance.followSystem(asking(true));
    KEEL_CHECK(background(scene) == kDarkInk);
    KEEL_CHECK_EQ(told, 4);
    {
        // An editor opened while the system asks comes up in the choice kept for it, whether it hears
        // before it offers or after.
        Scene second;
        Appearance next(second);
        next.followSystem(asking(true));
        next.offer(markedChoices());
        next.remember(nrt, file);
        KEEL_CHECK(background(second) == kDarkInk);
        Scene third;
        Appearance last(third);
        last.offer(markedChoices());
        last.remember(nrt, file);
        KEEL_CHECK(background(third) == kLightInk);
        last.followSystem(asking(true));
        KEEL_CHECK(background(third) == kDarkInk);
    }
    {
        // A product that marks no choice is untouched, and its choices go where they always did.
        Scene scene2;
        Appearance plain(scene2);
        plain.offer(threeChoices());
        int plainTold = 0;
        static_cast<void>(plain.addObserver([&plainTold] { ++plainTold; }));
        plain.followSystem(asking(true));
        KEEL_CHECK(!plain.followingHighContrast());
        KEEL_CHECK(background(scene2) == kDarkInk);
        KEEL_CHECK_EQ(plainTold, 0);
        KEEL_REQUIRE(plain.choose("night"));
        plain.followSystem(asking(false));
        KEEL_CHECK(background(scene2) == kNightInk);
        KEEL_CHECK_EQ(plainTold, 1);
    }
    {
        // Kept for the session only, without a file, the same way.
        Scene scene3;
        Appearance session(scene3);
        session.offer(markedChoices());
        KEEL_REQUIRE(session.choose("light"));
        session.followSystem(asking(true));
        KEEL_CHECK(background(scene3) == kNightInk);
        session.followSystem(asking(false));
        KEEL_CHECK(background(scene3) == kLightInk);
    }
}

KEEL_TEST(ui_appearance_an_editor_keeps_what_it_followed_from_another) {
    // Another editor's choice is kept as this one's, in the slot it was made for. Before 2026-10-02
    // an editor only put it on, and its product offering again took it back to the choice it had
    // read when it opened.
    const base::NonRealtime nrt;
    const TempDir dir;
    const std::string file = dir.file("Interface.json");
    write(nrt, file, R"({"appearance": "dark"})");
    Scene a;
    Scene b;
    Appearance first(a);
    Appearance second(b);
    for (Appearance* appearance : {&first, &second}) {
        appearance->offer(markedChoices());
        appearance->remember(nrt, file);
    }
    KEEL_REQUIRE(first.choose("light"));
    KEEL_CHECK(background(b) == kLightInk);
    second.offer(markedChoices());
    KEEL_CHECK(background(b) == kLightInk);
    // While the system asks for high contrast, a choice reaches the other editor for those times.
    first.followSystem(asking(true));
    second.followSystem(asking(true));
    KEEL_CHECK(background(b) == kNightInk);
    KEEL_REQUIRE(first.choose("dark"));
    KEEL_CHECK(background(b) == kDarkInk);
    second.followSystem(asking(false));
    KEEL_CHECK(background(b) == kLightInk);
    second.followSystem(asking(true));
    KEEL_CHECK(background(b) == kDarkInk);
}

KEEL_TEST(ui_appearance_picker_shows_makes_and_follows_the_choice) {
    const base::NonRealtime nrt;
    auto fonts = text::FontLibrary::create(nrt);
    KEEL_REQUIRE(fonts.ok());
    Scene scene;
    scene.setFonts(fonts.value().get());
    scene.setSize({320.0f, 200.0f});
    Appearance appearance(scene);
    AppearancePicker& picker = scene.root().emplace<AppearancePicker>(appearance);
    scene.layoutIfNeeded();
    KEEL_CHECK(!picker.visible()); // nothing to choose between
    appearance.offer(threeChoices());
    KEEL_CHECK(picker.visible());
    Dropdown& dropdown = picker.dropdown();
    KEEL_REQUIRE_EQ(dropdown.options().size(), std::size_t{3});
    KEEL_CHECK(dropdown.options()[1] == "Light");
    KEEL_CHECK_EQ(dropdown.selected(), std::size_t{0});
    // The person chooses in the picker: the scene takes it at once.
    dropdown.selectFromUser(2);
    KEEL_CHECK_EQ(appearance.current(), std::size_t{2});
    KEEL_CHECK(background(scene) == kNightInk);
    // A choice made elsewhere shows in the picker.
    KEEL_CHECK(appearance.choose("light"));
    KEEL_CHECK_EQ(dropdown.selected(), std::size_t{1});
    KEEL_CHECK(dropdown.title() == "Appearance");
    // Its semantics name it for a screen reader.
    SemanticTree tree;
    scene.semantics(tree);
    bool named = false;
    for (const SemanticNode& node : tree.nodes) {
        named = named || (node.role == SemanticRole::ComboBox && node.name == "Appearance" && node.value == "Light");
    }
    KEEL_CHECK(named);
    // A picker that has gone stops listening: a choice after it is not a call into it.
    static_cast<void>(scene.root().remove(picker));
    KEEL_CHECK(appearance.choose("dark"));
    KEEL_CHECK(background(scene) == kDarkInk);
}

namespace {

/// An editor that offers two appearances before it builds, as a product does.
class OfferingEditor final : public Editor {
public:
    using Editor::Editor;
    void build() override {
        std::vector<Appearance::Choice> choices(2);
        choices[0] = {"dark", "Dark", Theme::defaultDark()};
        choices[1] = {"light", "Light", Theme::defaultLight()};
        appearance().offer(std::move(choices));
        builtIn = scene().theme().color(theme::kColorBackground);
        picker = &scene().root().emplace<AppearancePicker>(appearance());
    }
    Color builtIn;
    AppearancePicker* picker = nullptr;
};

} // namespace

KEEL_TEST(ui_appearance_an_editor_offers_before_it_builds_and_a_host_remembers) {
    const base::NonRealtime nrt;
    processor::HostLink link;
    processor::testing::Host host(nrt, processor::Instance::create<GainModel>(nrt, link));
    auto fonts = text::FontLibrary::create(nrt);
    KEEL_REQUIRE(fonts.ok());
    std::unique_ptr<Editor> made = makeEditor<OfferingEditor>(nrt, host.instance(), *fonts.value());
    auto& editor = static_cast<OfferingEditor&>(*made);
    // Built in its default, and keeping nothing: a test never reads what a person chose.
    KEEL_CHECK(editor.builtIn == Theme::defaultDark().color(theme::kColorBackground));
    KEEL_CHECK(editor.appearance().file().empty());
    // What a host does when it opens the editor for a person: the product's own file, read and not
    // written (this test chooses nothing after it).
    editor.rememberAppearance(nrt);
    const processor::Spec& spec = host.instance().spec();
    KEEL_CHECK(editor.appearance().file() == interfacePreferencesFileFor(spec.vendor, spec.name));
    // A choice through an editor's own appearance, kept in a file of the test's.
    const TempDir dir;
    editor.appearance().remember(nrt, dir.file("Interface.json"));
    KEEL_CHECK(editor.appearance().choose("light"));
    KEEL_CHECK(editor.scene().theme().color(theme::kColorBackground) == Theme::defaultLight().color(theme::kColorBackground));
    KEEL_CHECK_EQ(editor.picker->dropdown().selected(), std::size_t{1});
    // The editor comes apart with its picker still observing: the appearance outlives the tree.
    made.reset();
}

namespace {

/// An editor whose product marks a high-contrast choice, with a picker in its tree.
class ContrastEditor final : public Editor {
public:
    using Editor::Editor;
    void build() override {
        appearance().offer(markedChoices());
        picker = &scene().root().emplace<AppearancePicker>(appearance());
    }
    AppearancePicker* picker = nullptr;
};

} // namespace

KEEL_TEST(ui_appearance_an_editor_follows_what_its_scene_hears_from_the_system) {
    // What a window hosting the editor's scene reads from the system reaches the editor's
    // appearance, and its picker shows it (docs/VISUAL_SYSTEM.md §15).
    const base::NonRealtime nrt;
    processor::HostLink link;
    processor::testing::Host host(nrt, processor::Instance::create<GainModel>(nrt, link));
    auto fonts = text::FontLibrary::create(nrt);
    KEEL_REQUIRE(fonts.ok());
    std::unique_ptr<Editor> made = makeEditor<ContrastEditor>(nrt, host.instance(), *fonts.value());
    auto& editor = static_cast<ContrastEditor&>(*made);
    KEEL_CHECK_EQ(editor.appearance().current(), std::size_t{0});
    editor.scene().setSystemPreferences(asking(true));
    KEEL_CHECK_EQ(editor.appearance().current(), std::size_t{2});
    KEEL_CHECK(background(editor.scene()) == kNightInk);
    KEEL_CHECK_EQ(editor.picker->dropdown().selected(), std::size_t{2});
    editor.scene().setSystemPreferences(asking(false));
    KEEL_CHECK_EQ(editor.appearance().current(), std::size_t{0});
    KEEL_CHECK_EQ(editor.picker->dropdown().selected(), std::size_t{0});
    // The scene, and the observer with it, comes apart before the appearance.
    made.reset();
}

KEEL_TEST(ui_appearance_every_visual_system_is_a_choice) {
    // The product's own look first, then every designed system, then high contrast
    // (docs/VISUAL_SYSTEM.md §16): a person can pick Toy or Art Brut for any product that offers them.
    const base::NonRealtime nrt;
    const TempDir dir;
    const ThemeKey ownTint = themeKey("color.product.tint");
    const ThemeKey ownWidth = themeKey("metric.product.width");
    Theme own = Theme::defaultDark();
    own.setColor(theme::kColorAccent, Color::hexRgb(0xff9f1c));
    own.setColor(ownTint, Color::hexRgb(0x12ab34));
    own.setMetric(ownWidth, 7.0f);
    // And Keel's own tokens tuned for the product's look, as Beef Up Down Low's theme tunes them: a
    // near-black well and key face, a cap, a part and a metric. They are its own look's, not a system's.
    for (const ThemeKey ink : {look::ink::kWell, look::ink::kKey, look::ink::kCap, look::ink::kPattern, look::ink::kTip}) {
        own.setColor(ink, Color::hexRgb(0x0b0c0e));
    }
    own.setName(look::part::kKnobCap, "polygon");
    own.setMetric(look::metric::kCapSize, 0.9f);
    own.setColor(visual::token::meterMid, Color::hexRgb(0x0b0c0e));
    const std::vector<Appearance::Choice> choices = visualSystemChoices({"mine", "Mine", own, true});
    KEEL_REQUIRE_EQ(choices.size(), static_cast<std::size_t>(visual::System::Count) + 1);
    KEEL_CHECK(choices.front().id == "mine" && choices.front().name == "Mine");
    KEEL_CHECK(!choices.front().highContrast); // the product's default is never the high-contrast one
    KEEL_CHECK(choices.front().theme.color(theme::kColorAccent) == own.color(theme::kColorAccent));
    std::size_t at = 1;
    for (int i = 0; i < static_cast<int>(visual::System::Count); ++i) {
        const auto system = static_cast<visual::System>(i);
        if (system == visual::System::Classic) {
            continue;
        }
        const Appearance::Choice& c = choices[at++];
        KEEL_CHECK(c.id == visual::systemId(system));
        KEEL_CHECK(c.name == visual::systemName(system));
        KEEL_CHECK(!c.highContrast);
        const Theme designed = visual::systemTheme(system);
        // Every token Keel knows by name is the system's, exactly: what it holds, and what it leaves to a
        // fallback stays left to it. Only the product's own tokens are added.
        KEEL_CHECK(visual::themeJson(c.theme) == visual::themeJson(designed));
        Theme whole = designed;
        whole.fillFrom(own);
        Theme leaked;
        KEEL_REQUIRE(leaked.mergeJson(visual::themeJsonChanges(designed, whole)).ok());
        std::printf("    %s: %zu of the product's Keel tokens kept out\n", std::string(visual::systemName(system)).c_str(), leaked.size());
        for (const ThemeKey key : {theme::kColorBackground, theme::kColorText, theme::kColorAccent, theme::kColorSurface}) {
            KEEL_CHECK(c.theme.color(key) == designed.color(key));
        }
        KEEL_CHECK(c.theme.name(look::kGround) == visual::kSceneryLook);
        KEEL_CHECK(c.theme.color(ownTint) == own.color(ownTint));
        KEEL_CHECK_EQ(c.theme.metric(ownWidth), 7.0f);
    }
    const Appearance::Choice& contrast = choices.back();
    KEEL_CHECK(contrast.id == "high-contrast" && contrast.highContrast);
    KEEL_CHECK(visual::themeJson(contrast.theme) == visual::themeJson(visual::highContrast(own)));
    std::set<std::string> ids;
    for (const Appearance::Choice& c : choices) {
        ids.insert(c.id);
    }
    KEEL_CHECK_EQ(ids.size(), choices.size());

    // Chosen like any other, kept by its id, and taken up again by the next editor of the product.
    const std::string file = dir.file("Interface.json");
    Scene scene;
    Appearance appearance(scene);
    appearance.offer(choices);
    appearance.remember(nrt, file);
    KEEL_CHECK(scene.theme().color(ownTint) == own.color(ownTint));
    KEEL_CHECK(scene.theme().name(look::kGround).empty()); // the product's own look stands on its own ground
    KEEL_CHECK(appearance.choose("brut"));
    KEEL_CHECK(scene.theme().name(visual::kScenery) == "brut");
    KEEL_CHECK(kept(nrt, file) == "brut");
    Scene next;
    Appearance again(next);
    again.offer(visualSystemChoices({"mine", "Mine", own}));
    again.remember(nrt, file);
    KEEL_CHECK(choices[again.current()].id == "brut");
    KEEL_CHECK(next.theme().name(visual::kScenery) == "brut");
}

KEEL_TEST(ui_appearance_picker_menu_chooses_the_row_painted_under_the_click) {
    // Spectral Scrambler, 2026-10-07, NOT VERIFIED there: in a real window a first click on "Toy" among the
    // picker's nineteen rows, opened upward, chose Art Brut, five rows above, and five later clicks chose Toy.
    // Not reproduced here. A menu opens above its picker when all its rows fit there, and does not scroll;
    // otherwise it covers the editor and scrolls, opening scrolled to show the current choice, so a point
    // measured in one opening can be another row in an opening with another current choice. Both are walked:
    // each row brought into view with the wheel as a person would, a frame painted, nothing moved by laying
    // out again, and the click in the middle of the row as painted chooses that row - on the first opening,
    // and after each style has changed the fonts every row is measured in.
    const base::NonRealtime nrt;
    auto fonts = text::FontLibrary::create(nrt);
    KEEL_REQUIRE(fonts.ok());
    const std::vector<Appearance::Choice> choices = visualSystemChoices({"own", "Own", Theme::defaultDark()});
    struct Room {
        float height;
        bool above; ///< the rows fit above the picker, which opens upward and does not scroll
    };
    int chosen = 0;
    for (const Room room : {Room{900.0f, true}, Room{300.0f, false}}) {
        Scene scene;
        scene.setFonts(fonts.value().get());
        scene.setSize({900.0f, room.height});
        Appearance appearance(scene);
        // Scene outlives Appearance, but its picker borrows Appearance. Clear the scene's
        // children FIRST, including on KEEL_REQUIRE's early return, as Editor teardown does.
        struct ClearPickers {
            Scene& scene;
            ~ClearPickers() { scene.root().clearChildren(); }
        } clearPickers{scene};
        appearance.offer(choices);
        AppearancePicker& picker = scene.root().emplace<AppearancePicker>(appearance, "");
        LayoutStyle& place = picker.layoutStyle();
        place.position = Positioning::Absolute;
        place.offset = {640.0f, room.height - 44.0f};
        Dropdown& dropdown = picker.dropdown();
        // A choice far down the list is on before the menu first opens: the first opening, whose menu has
        // no bounds of its own yet, shows it by the reveal its first layout makes.
        KEEL_REQUIRE(appearance.choose(choices[17].id));
        DisplayList list;
        const auto click = [&](Point at) {
            PointerEvent e;
            e.scenePosition = at;
            e.button = PointerButton::Primary;
            for (const PointerKind kind : {PointerKind::Move, PointerKind::Down, PointerKind::Up}) {
                e.kind = kind;
                scene.pointer(e);
            }
        };
        for (const std::size_t target : {std::size_t{15}, std::size_t{10}, std::size_t{1}, std::size_t{18}, std::size_t{0},
                                         std::size_t{7}, std::size_t{16}, std::size_t{11}}) {
            static_cast<void>(scene.paint(list));
            const Rect box = dropdown.sceneBounds();
            click(box.center());
            KEEL_REQUIRE(dropdown.isOpen());
            static_cast<void>(scene.paint(list));
            Menu& menu = *dropdown.menu();
            const Rect panel = dropdown.popup()->content().sceneBounds();
            if (room.above) {
                KEEL_CHECK(panel.bottom() <= box.y + 1.0f);
                KEEL_CHECK_EQ(menu.scrollOffset(), 0.0f);
            } else {
                KEEL_CHECK(menu.itemRect(choices.size() - 1).bottom() + menu.scrollOffset() > menu.bounds().height); // it scrolls
                const Rect current = menu.itemRect(appearance.current()); // opened showing the current choice
                KEEL_CHECK(current.y >= -0.5f && current.bottom() <= menu.bounds().height + 0.5f);
            }
            for (int turns = 0; turns < 60; ++turns) {
                const Rect row = menu.itemRect(target);
                if (row.y >= 0.0f && row.bottom() <= menu.bounds().height) {
                    break;
                }
                PointerEvent wheel;
                wheel.kind = PointerKind::Wheel;
                wheel.scenePosition = menu.sceneBounds().center();
                wheel.wheelY = row.y < 0.0f ? 1.0f : -1.0f;
                scene.pointer(wheel);
                static_cast<void>(scene.paint(list));
            }
            static_cast<void>(scene.paint(list));
            const float painted = menu.scrollOffset();
            const Rect row = menu.itemRect(target);
            scene.layoutIfNeeded(); // the frame painted is the geometry a click lands in
            KEEL_CHECK_EQ(menu.scrollOffset(), painted);
            click(menu.toScene(row.center()));
            KEEL_CHECK(!dropdown.isOpen());
            const bool right = appearance.choices()[appearance.current()].id == choices[target].id;
            KEEL_CHECK(right);
            chosen += right ? 1 : 0;
        }
    }
    KEEL_CHECK_EQ(chosen, 16);
}

KEEL_TEST(ui_appearance_walk_visits_every_choice_and_keeps_nothing) {
    // For a product's test of what must hold in every appearance (docs/VISUAL_SYSTEM.md §16): each choice
    // is on the scene, laid out at the size asked, when it is visited; afterwards the choice and the size
    // are as they were, and the person's file was never written.
    const base::NonRealtime nrt;
    const TempDir dir;
    const std::string file = dir.file("Interface.json");
    write(nrt, file, R"({"appearance": "light", "other": 7})");
    const std::string before = read(nrt, file);
    Scene scene;
    scene.setSize({320.0f, 200.0f});
    Appearance appearance(scene);
    appearance.offer(threeChoices());
    appearance.remember(nrt, file);
    KEEL_REQUIRE_EQ(appearance.current(), std::size_t{1});
    int told = 0;
    const Appearance::Observer token = appearance.addObserver([&told] { ++told; });
    std::vector<std::string> visited;
    appearance.walk({640.0f, 480.0f}, [&](const Appearance::Choice& choice) {
        visited.push_back(choice.id);
        KEEL_CHECK(background(scene) == choice.theme.color(theme::kColorBackground));
        KEEL_CHECK_EQ(scene.size().width, 640.0f);
        KEEL_CHECK_EQ(scene.size().height, 480.0f);
    });
    KEEL_CHECK((visited == std::vector<std::string>{"dark", "light", "night"}));
    KEEL_CHECK_EQ(appearance.current(), std::size_t{1});
    KEEL_CHECK(background(scene) == kLightInk);
    KEEL_CHECK_EQ(scene.size().width, 320.0f);
    KEEL_CHECK(read(nrt, file) == before);
    KEEL_CHECK(told >= 4); // a picker follows every step, and the last puts it back
    appearance.removeObserver(token);
    // Nothing offered: nothing visited, nothing changed.
    Scene empty;
    Appearance none(empty);
    int calls = 0;
    none.walk({100.0f, 100.0f}, [&calls](const Appearance::Choice&) { ++calls; });
    KEEL_CHECK_EQ(calls, 0);
}


KEEL_TEST(ui_appearance_explicit_defaults_preview_without_saving_or_broadcast) {
    const base::NonRealtime nrt;
    const TempDir dir;
    const std::string file = dir.file("Interface.json");
    write(nrt, file, R"({"appearance":"dark","appearanceHighContrast":"night","zoom":1.25})");
    const std::string original = read(nrt, file);
    Scene firstScene;
    Scene peerScene;
    Appearance first(firstScene);
    Appearance peer(peerScene);
    first.offer(markedChoices());
    peer.offer(markedChoices());
    first.remember(nrt, file);
    peer.remember(nrt, file);
    KEEL_CHECK(!first.explicitDefaults());
    first.setExplicitDefaults(true);
    KEEL_CHECK(first.explicitDefaults());
    KEEL_REQUIRE(first.choose("light"));
    KEEL_CHECK(background(firstScene) == kLightInk);
    KEEL_CHECK(background(peerScene) == kDarkInk);
    KEEL_CHECK(read(nrt, file) == original);
    {
        Scene reopenedScene;
        Appearance reopened(reopenedScene);
        reopened.setExplicitDefaults(true);
        reopened.remember(nrt, file);
        reopened.offer(markedChoices());
        KEEL_CHECK(background(reopenedScene) == kDarkInk);
    }
    KEEL_REQUIRE(first.saveCurrentAsDefault(nrt).ok());
    KEEL_CHECK(background(peerScene) == kLightInk);
    KEEL_CHECK(kept(nrt, file) == "light");
    KEEL_CHECK(kept(nrt, file, "appearanceHighContrast") == "night");
    auto tree = state::json::decode(read(nrt, file));
    KEEL_REQUIRE(tree.ok());
    KEEL_CHECK_NEAR(tree.value().get<double>("zoom", 0.0), 1.25, 1e-9);
    {
        Scene reopenedScene;
        Appearance reopened(reopenedScene);
        reopened.setExplicitDefaults(true);
        reopened.offer(markedChoices());
        reopened.remember(nrt, file);
        KEEL_CHECK(background(reopenedScene) == kLightInk);
    }
    first.setExplicitDefaults(false);
    KEEL_REQUIRE(first.choose("dark"));
    KEEL_CHECK(kept(nrt, file) == "dark");
    KEEL_CHECK(background(peerScene) == kDarkInk);
}

KEEL_TEST(ui_appearance_explicit_defaults_keep_high_contrast_slots_separate) {
    const base::NonRealtime nrt;
    const TempDir dir;
    const std::string file = dir.file("Interface.json");
    write(nrt, file, R"({"appearance":"light","appearanceHighContrast":"night"})");
    Scene scene;
    Appearance appearance(scene);
    appearance.setExplicitDefaults(true);
    appearance.offer(markedChoices());
    appearance.remember(nrt, file);
    appearance.followSystem(asking(true));
    KEEL_REQUIRE(appearance.choose("dark"));
    KEEL_CHECK(kept(nrt, file, "appearanceHighContrast") == "night");
    KEEL_REQUIRE(appearance.saveCurrentAsDefault(nrt).ok());
    KEEL_CHECK(kept(nrt, file) == "light");
    KEEL_CHECK(kept(nrt, file, "appearanceHighContrast") == "dark");
    appearance.followSystem(asking(false));
    KEEL_CHECK(background(scene) == kLightInk);
    appearance.followSystem(asking(true));
    KEEL_CHECK(background(scene) == kDarkInk);
    Scene futureScene;
    Appearance future(futureScene);
    future.setExplicitDefaults(true);
    future.followSystem(asking(true));
    future.remember(nrt, file);
    future.offer(markedChoices());
    KEEL_CHECK(background(futureScene) == kDarkInk);
    future.followSystem(asking(false));
    KEEL_CHECK(background(futureScene) == kLightInk);
}

KEEL_TEST(ui_appearance_explicit_defaults_refuse_missing_context_and_malformed_files) {
    const base::NonRealtime nrt;
    const TempDir dir;
    Scene scene;
    Appearance appearance(scene);
    appearance.setExplicitDefaults(true);
    KEEL_CHECK(!appearance.saveCurrentAsDefault(nrt).ok());
    appearance.offer(threeChoices());
    KEEL_CHECK(appearance.saveCurrentAsDefault(nrt).error().is(base::BaseError::NotPrepared));
    const std::string file = dir.file("Interface.json");
    for (const std::string_view invalid : {std::string_view("not json {"), std::string_view("[]"), std::string_view("")}) {
        write(nrt, file, invalid);
        appearance.remember(nrt, file);
        KEEL_REQUIRE(appearance.choose("light"));
        KEEL_CHECK(!appearance.saveCurrentAsDefault(nrt).ok());
        KEEL_CHECK(read(nrt, file) == invalid);
    }
    appearance.offer({{"", "Unnamed", Theme::defaultDark()}});
    KEEL_CHECK(!appearance.saveCurrentAsDefault(nrt).ok());
}

KEEL_TEST(ui_appearance_explicit_defaults_create_new_private_preferences_and_isolate_products) {
    const base::NonRealtime nrt;
    const TempDir dir;
    const std::string file = base::utf8FromPath(dir.path / "Vendor" / "Product" / "Interface.json");
    const std::string otherFile = dir.file("Other.json");
    Scene scene;
    Scene otherScene;
    Appearance appearance(scene);
    Appearance other(otherScene);
    appearance.setExplicitDefaults(true);
    appearance.offer(threeChoices());
    other.offer(threeChoices());
    appearance.remember(nrt, file);
    other.remember(nrt, otherFile);
    KEEL_REQUIRE(appearance.choose("night"));
    KEEL_CHECK(!fs::exists(base::pathFromUtf8(file)));
    KEEL_REQUIRE(appearance.saveCurrentAsDefault(nrt).ok());
    KEEL_CHECK(kept(nrt, file) == "night");
    KEEL_CHECK(!fs::exists(base::pathFromUtf8(otherFile)));
    KEEL_CHECK(background(otherScene) == kDarkInk);
    const std::string blocker = dir.file("Blocker");
    write(nrt, blocker, "preserved");
    appearance.remember(nrt, base::utf8FromPath(base::pathFromUtf8(blocker) / "Interface.json"));
    KEEL_CHECK(!appearance.saveCurrentAsDefault(nrt).ok());
    KEEL_CHECK(read(nrt, blocker) == "preserved");
}

#if KEEL_OS_WINDOWS
KEEL_TEST(ui_appearance_explicit_defaults_failed_atomic_replace_preserves_prior_and_peers) {
    const base::NonRealtime nrt;
    const TempDir dir;
    const std::string file = dir.file("Interface.json");
    write(nrt, file, R"({"appearance":"dark","other":7})");
    const std::string original = read(nrt, file);
    Scene scene;
    Scene peerScene;
    Appearance appearance(scene);
    Appearance peer(peerScene);
    appearance.setExplicitDefaults(true);
    appearance.offer(threeChoices());
    peer.offer(threeChoices());
    appearance.remember(nrt, file);
    peer.remember(nrt, file);
    KEEL_REQUIRE(appearance.choose("light"));
    const HANDLE held = CreateFileW(base::pathFromUtf8(file).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    KEEL_REQUIRE(held != INVALID_HANDLE_VALUE);
    const base::Status refused = appearance.saveCurrentAsDefault(nrt);
    KEEL_CHECK(CloseHandle(held) != 0);
    KEEL_CHECK(!refused.ok());
    KEEL_CHECK(read(nrt, file) == original);
    KEEL_CHECK(background(peerScene) == kDarkInk);
    std::size_t files = 0;
    for (const auto& entry : fs::directory_iterator(dir.path)) {
        static_cast<void>(entry);
        ++files;
    }
    KEEL_CHECK_EQ(files, std::size_t{1});
    KEEL_REQUIRE(appearance.saveCurrentAsDefault(nrt).ok());
    KEEL_CHECK(kept(nrt, file) == "light");
    KEEL_CHECK(background(peerScene) == kLightInk);
}
#endif


KEEL_TEST(ui_appearance_explicit_defaults_refuse_nested_peer_save_until_broadcast_finishes) {
    const base::NonRealtime nrt;
    const TempDir dir;
    const std::string file = dir.file("Interface.json");
    write(nrt, file, R"({"appearance":"dark","other":7})");
    Scene firstScene;
    Scene secondScene;
    Scene thirdScene;
    Appearance first(firstScene);
    Appearance second(secondScene);
    Appearance third(thirdScene);
    for (Appearance* appearance : {&first, &second, &third}) {
        appearance->setExplicitDefaults(true);
        appearance->offer(threeChoices());
        appearance->remember(nrt, file);
    }
    bool attempted = false;
    bool previewed = false;
    bool refusedBusy = false;
    bool unchanged = false;
    const auto observer = second.addObserver([&] {
        if (attempted) {
            return;
        }
        attempted = true;
        const std::string before = read(nrt, file);
        previewed = second.choose("night");
        const base::Status nested = second.saveCurrentAsDefault(nrt);
        refusedBusy = !nested.ok() && nested.error().is(base::BaseError::Busy);
        unchanged = read(nrt, file) == before;
    });
    KEEL_REQUIRE(first.choose("light"));
    KEEL_REQUIRE(first.saveCurrentAsDefault(nrt).ok());
    KEEL_CHECK(attempted && previewed && refusedBusy && unchanged);
    KEEL_CHECK(kept(nrt, file) == "light");
    KEEL_CHECK(background(firstScene) == kLightInk);
    KEEL_CHECK(background(secondScene) == kNightInk);
    KEEL_CHECK(background(thirdScene) == kLightInk);
    second.removeObserver(observer);
    KEEL_REQUIRE(second.saveCurrentAsDefault(nrt).ok());
    KEEL_CHECK(kept(nrt, file) == "night");
    KEEL_CHECK(background(firstScene) == kNightInk);
    KEEL_CHECK(background(secondScene) == kNightInk);
    KEEL_CHECK(background(thirdScene) == kNightInk);
}
