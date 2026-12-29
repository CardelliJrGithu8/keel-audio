// The preset bar: navigation through the buttons, the modified marker from parameter edits,
// saving into the user directory, and the label after external library changes; the owner's order
// (Browse before Save, then KEEP and the bank buttons), the fold into a menu and down to the preset
// buttons as the room goes, KEEP into Favourites, the banks through the host's file dialogs, and
// where the bar's messages go.

#include <keel/base/file.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/bind/preset_bar.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/text/font.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

using namespace keel;
using namespace keel::ui;
using keel::processor::testing::GainModel;

namespace {

namespace fs = std::filesystem;

struct TempDir {
    fs::path path;
    TempDir() {
        std::error_code ec;
        static int made = 0; // two in one test would otherwise share a tick of the clock
        path = fs::temp_directory_path(ec) / ("keel-preset-bar-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                                              "-" + std::to_string(++made));
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

struct Rig {
    base::NonRealtime nrt;
    processor::HostLink link;
    processor::testing::Host host;
    std::unique_ptr<text::FontLibrary> fonts;
    Scene scene;
    std::uint32_t gain = 0;

    Rig() : host(nrt, processor::Instance::create<GainModel>(nrt, link)) {
        static_cast<void>(host.configure(48000.0, 256));
        gain = host.instance().parameters().indexOf(GainModel::kGainId).value_or(0);
        auto created = text::FontLibrary::create(nrt);
        if (created.ok()) {
            fonts = std::move(created.value());
            scene.setFonts(fonts.get());
        }
        scene.setSize({480.0f, 120.0f});
    }
    [[nodiscard]] processor::Instance& instance() noexcept { return host.instance(); }
};

std::span<const presets::FactoryPreset> factory(Rig& rig) {
    static std::vector<std::string> texts;
    static std::vector<presets::FactoryPreset> table;
    if (table.empty()) {
        rig.instance().values().set(rig.gain, 0.5f);
        texts.push_back(presets::encode(rig.instance(), presets::metadataFor(rig.instance(), "Half")));
        rig.instance().values().set(rig.gain, 1.5f);
        texts.push_back(presets::encode(rig.instance(), presets::metadataFor(rig.instance(), "Loud")));
        rig.instance().values().set(rig.gain, 1.0f);
        rig.instance().bridge().markClean();
        for (const std::string& text : texts) {
            table.push_back(presets::FactoryPreset{text == texts[0] ? "Half" : "Loud", "",
                                                   std::as_bytes(std::span<const char>(text.data(), text.size()))});
        }
    }
    return table;
}

/// A host with file dialogs whose answers the test supplies, as a window would from a later turn
/// of its message loop.
class DialogHost final : public SceneHost {
public:
    void requestFrame() override {}
    void cursorChanged(Cursor) override {}
    bool supportsFileDialogs() const override { return true; }
    bool requestFileDialog(const FileDialogRequest& request, FileDialogCallback done) override {
        requests.push_back(request);
        pending.push_back(std::move(done));
        return true;
    }
    void answer(std::vector<std::string> paths) {
        FileDialogResult result;
        result.paths = std::move(paths);
        FileDialogCallback done = std::move(pending.front());
        pending.erase(pending.begin());
        done(result);
    }
    std::vector<FileDialogRequest> requests;
    std::vector<FileDialogCallback> pending;
};

/// Whether the bar's children that show sit left to right, none over another, all inside the bar.
[[nodiscard]] bool laidOutApart(PresetBar& bar) {
    float right = 0.0f;
    for (const std::unique_ptr<Element>& child : bar.children()) {
        if (!child->visible()) {
            continue;
        }
        const Rect& box = child->bounds();
        if (box.x < right - 0.01f || box.width < 1.0f) {
            return false;
        }
        right = box.x + box.width;
    }
    return right <= bar.bounds().width + 0.01f;
}

[[nodiscard]] std::size_t filesIn(const fs::path& dir) {
    std::error_code ec;
    std::size_t count = 0;
    for (fs::directory_iterator it(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        ++count;
    }
    return count;
}

[[nodiscard]] std::string fileText(const base::NonRealtime& nrt, const fs::path& path) {
    auto bytes = base::readFile(nrt, path.string().c_str());
    return bytes.ok() ? std::string(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()) : std::string();
}

} // namespace

KEEL_TEST(ui_preset_bar_name_click_opens_the_bank_without_changing_the_sound) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    TempDir dir;
    rig.scene.setSize({1100.0f, 600.0f});
    PresetBar& bar = rig.scene.root().emplace<PresetBar>(
        rig.instance(), presets::Library::Config{factory(rig), dir.path.string(), true});
    rig.scene.layoutIfNeeded();
    const auto click = [&](PointerKind kind, Point point, PointerButton button = PointerButton::Primary) {
        PointerEvent event;
        event.kind = kind;
        event.button = button;
        event.scenePosition = point;
        rig.scene.pointer(event);
    };
    const Rect bounds = bar.nameLabel().sceneBounds();
    const Point point{bounds.x + bounds.width * 0.5f, bounds.y + bounds.height * 0.5f};
    KEEL_REQUIRE(rig.scene.hitTest(point) == &bar.nameLabel());
    click(PointerKind::Move, point);
    KEEL_CHECK(rig.scene.cursor() == Cursor::Hand);
    click(PointerKind::Down, point);
    KEEL_CHECK_FALSE(bar.browserOpen());
    click(PointerKind::Up, point);
    KEEL_REQUIRE(bar.browserOpen());
    KEEL_REQUIRE(bar.browser() != nullptr);
    PresetBrowser* browser = bar.browser();
    KEEL_CHECK(rig.scene.focused() == &browser->list());
    KEEL_CHECK_EQ(bar.library().size(), 2u);
    KEEL_CHECK_EQ(rig.instance().bridge().get(rig.gain), 1.0f);
    KEEL_CHECK_FALSE(rig.instance().bridge().dirty());
    KEEL_CHECK(bar.nameLabel().text() == "(no preset)");

    // A second click keeps the same bank open; a name is an opener, not a toggle.
    click(PointerKind::Down, point);
    click(PointerKind::Up, point);
    KEEL_CHECK(bar.browserOpen());
    KEEL_CHECK(bar.browser() == browser);
    bar.closeBrowser();
    KEEL_CHECK(rig.scene.focused() == &bar.nameLabel());
    KEEL_REQUIRE(bar.library().load(0).ok());
    click(PointerKind::Down, point);
    click(PointerKind::Up, point);
    KEEL_CHECK(bar.browserOpen());
    KEEL_CHECK(bar.nameLabel().text() == "Half");
    KEEL_CHECK_EQ(rig.instance().bridge().get(rig.gain), 0.5f);
}

KEEL_TEST(ui_preset_bar_name_opens_by_keyboard_and_accessibility_even_without_presets) {
    Rig rig;
    TempDir dir;
    rig.scene.setSize({1100.0f, 600.0f});
    PresetBar& bar = rig.scene.root().emplace<PresetBar>(
        rig.instance(), presets::Library::Config{{}, dir.path.string(), true});
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(bar.nameLabel().text() == "No presets");
    KEEL_CHECK(bar.nameLabel().focusable());
    SemanticNode node;
    bar.nameLabel().describe(node);
    KEEL_CHECK(node.role == SemanticRole::Button);
    KEEL_CHECK(node.actions.has(SemanticAction::Invoke));
    for (Key key : {Key::Enter, Key::Space}) {
        rig.scene.setFocus(&bar.nameLabel());
        KeyEvent event;
        event.kind = KeyKind::Down;
        event.key = key;
        event.repeat = true;
        rig.scene.key(event);
        KEEL_CHECK_FALSE(bar.browserOpen());
        event.repeat = false;
        rig.scene.key(event);
        KEEL_REQUIRE(bar.browserOpen());
        event.key = Key::Escape;
        rig.scene.key(event);
        KEEL_CHECK_FALSE(bar.browserOpen());
        KEEL_CHECK(rig.scene.focused() == &bar.nameLabel());
    }
    SemanticRequest invoke;
    invoke.action = SemanticAction::Invoke;
    KEEL_CHECK(bar.nameLabel().perform(invoke).ok());
    KEEL_CHECK(bar.browserOpen());
    bar.closeBrowser();
    bar.nameLabel().setEnabled(false);
    SemanticNode disabled;
    bar.nameLabel().describe(disabled);
    KEEL_CHECK_FALSE(disabled.actions.has(SemanticAction::Invoke));
    static_cast<void>(bar.nameLabel().perform(invoke));
    KEEL_CHECK_FALSE(bar.browserOpen());
}

KEEL_TEST(ui_preset_bar_name_cancelled_or_secondary_press_does_not_open_the_bank) {
    Rig rig;
    TempDir dir;
    rig.scene.setSize({1100.0f, 600.0f});
    PresetBar& bar = rig.scene.root().emplace<PresetBar>(
        rig.instance(), presets::Library::Config{{}, dir.path.string(), true});
    rig.scene.layoutIfNeeded();
    const Rect bounds = bar.nameLabel().sceneBounds();
    PointerEvent event;
    event.scenePosition = {bounds.x + bounds.width * 0.5f, bounds.y + bounds.height * 0.5f};
    event.button = PointerButton::Secondary;
    event.kind = PointerKind::Down;
    rig.scene.pointer(event);
    event.kind = PointerKind::Up;
    rig.scene.pointer(event);
    KEEL_CHECK_FALSE(bar.browserOpen());
    event.button = PointerButton::Primary;
    event.kind = PointerKind::Down;
    rig.scene.pointer(event);
    rig.scene.cancelPointer();
    event.kind = PointerKind::Up;
    rig.scene.pointer(event);
    KEEL_CHECK_FALSE(bar.browserOpen());
    event.kind = PointerKind::Down;
    rig.scene.pointer(event);
    event.scenePosition = {bounds.right() + 2.0f, bounds.y + bounds.height * 0.5f};
    event.kind = PointerKind::Up;
    rig.scene.pointer(event);
    KEEL_CHECK_FALSE(bar.browserOpen());
}

KEEL_TEST(ui_preset_bar_navigates_marks_edits_and_saves) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    TempDir dir;
    PresetBar& bar = rig.scene.root().emplace<PresetBar>(
        rig.instance(), presets::Library::Config{factory(rig), dir.path.string(), true});
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(bar.nameLabel().text() == "(no preset)");
    KEEL_CHECK_EQ(bar.library().size(), std::size_t{2});

    bar.nextButton().activate();
    KEEL_CHECK(bar.nameLabel().text() == "Half");
    KEEL_CHECK_NEAR(rig.instance().values().get(rig.gain), 0.5f, 1e-6f);
    bar.previousButton().activate();
    KEEL_CHECK(bar.nameLabel().text() == "Loud"); // wraps

    // An edit through the bridge (what a knob does) marks the preset modified.
    rig.instance().bridge().set(rig.gain, 0.9f);
    KEEL_CHECK(bar.nameLabel().text() == "Loud *");

    // Save makes a user copy of the factory preset and clears the marker.
    bar.saveButton().activate();
    KEEL_CHECK(bar.nameLabel().text() == "Loud copy");
    KEEL_CHECK_EQ(bar.library().size(), std::size_t{3});
    std::error_code ec;
    KEEL_CHECK(fs::exists(dir.path / "Loud copy.keelpreset", ec));
    KEEL_CHECK_FALSE(bar.library().modified());

    // A change made through the library itself reaches the label.
    KEEL_CHECK(bar.library().load(0).ok());
    KEEL_CHECK(bar.nameLabel().text() == "Half");
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(bar.nameLabel().text().size() > 0);
}

KEEL_TEST(ui_preset_bar_puts_browse_beside_the_preset_and_save_after_it) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    TempDir dir;
    rig.scene.setSize({1400.0f, 120.0f});
    PresetBar& bar = rig.scene.root().emplace<PresetBar>(
        rig.instance(), presets::Library::Config{factory(rig), dir.path.string(), true});
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(bar.fold() == PresetBar::Fold::None);

    // The owner's order, 2026-10-02: < name > Browse Save, then KEEP, EXPORT BANK, IMPORT BANK.
    const Element* order[] = {&bar.previousButton(), &bar.nameLabel(),   &bar.nextButton(),       &bar.browseButton(),
                              &bar.saveButton(),     &bar.keepButton(),  &bar.exportBankButton(), &bar.importBankButton()};
    for (std::size_t i = 0; i < std::size(order); ++i) {
        KEEL_CHECK(&bar.child(i) == order[i]);
        KEEL_CHECK(order[i]->visible());
    }
    KEEL_CHECK_FALSE(bar.moreButton().visible());
    KEEL_CHECK(bar.browseButton().text() == "Browse");
    KEEL_CHECK(bar.saveButton().text() == "Save");
    KEEL_CHECK(bar.keepButton().text() == "KEEP");
    KEEL_CHECK(bar.exportBankButton().text() == "EXPORT BANK");
    KEEL_CHECK(bar.importBankButton().text() == "IMPORT BANK");
    // The preset buttons sit close; the three after them stand apart, as High Wired Nerves spaced them.
    for (std::size_t i = 1; i < std::size(order); ++i) {
        const Rect& before = order[i - 1]->bounds();
        const float gap = order[i]->bounds().x - (before.x + before.width);
        KEEL_CHECK_NEAR(gap, i < 5 ? PresetBar::kGap : PresetBar::kGroupGap, 0.01f);
    }
    KEEL_CHECK(laidOutApart(bar));
}

KEEL_TEST(ui_preset_bar_folds_into_a_menu_then_to_its_preset_buttons_and_back) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    TempDir dir;
    rig.scene.setSize({1600.0f, 120.0f});
    // A header as the editors build theirs: a title, then the bar.
    Element& header = rig.scene.root().emplace<Element>();
    header.layoutStyle().alignItems = Align::Center;
    header.layoutStyle().gap = 14.0f;
    Label& title = header.emplace<Label>("A product's title", theme::kFontTitle);
    PresetBar& bar = header.emplace<PresetBar>(rig.instance(), presets::Library::Config{factory(rig), dir.path.string(), true});
    rig.scene.layoutIfNeeded();
    const float titleWidth = title.measure(BoxConstraints{}).width;
    // What the bar asks for: by default its preset buttons and the "..." menu, so that an editor at
    // its preferred size has every action in reach. The room of every button is the most it grows to.
    const float menu = bar.measure(BoxConstraints{}).width;
    KEEL_REQUIRE(bar.layout().maxWidth.has_value());
    const float every = *bar.layout().maxWidth;
    bar.setPreferredFold(PresetBar::Fold::Hidden); // what it asked before 2026-10-02
    const float floor = bar.measure(BoxConstraints{}).width;
    bar.setPreferredFold(PresetBar::Fold::None);
    KEEL_CHECK_NEAR(bar.measure(BoxConstraints{}).width, every, 0.01f);
    bar.setPreferredFold(PresetBar::Fold::Menu);
    KEEL_CHECK_NEAR(menu - floor, bar.moreButton().measure(BoxConstraints{}).width + PresetBar::kGroupGap, 0.01f);
    KEEL_CHECK(floor > 300.0f && floor < menu && menu < every);
    std::printf("preset bar: every button %.1f dip, folded into its menu %.1f, its preset buttons alone %.1f\n",
                static_cast<double>(every), static_cast<double>(menu), static_cast<double>(floor));

    struct Case {
        float room; // what the header leaves the bar
        PresetBar::Fold fold;
    };
    for (const Case& c : {Case{every + 40.0f, PresetBar::Fold::None}, Case{menu + 2.0f, PresetBar::Fold::Menu},
                          Case{every - 2.0f, PresetBar::Fold::Menu}, Case{floor + 2.0f, PresetBar::Fold::Hidden},
                          Case{menu - 2.0f, PresetBar::Fold::Hidden}, Case{every, PresetBar::Fold::None}}) {
        header.layoutStyle().width = titleWidth + 14.0f + c.room;
        header.requestLayout();
        rig.scene.layoutIfNeeded();
        KEEL_CHECK(bar.fold() == c.fold);
        KEEL_CHECK(bar.keepButton().visible() == (c.fold == PresetBar::Fold::None));
        KEEL_CHECK(bar.exportBankButton().visible() == (c.fold == PresetBar::Fold::None));
        KEEL_CHECK(bar.importBankButton().visible() == (c.fold == PresetBar::Fold::None));
        KEEL_CHECK(bar.moreButton().visible() == (c.fold == PresetBar::Fold::Menu));
        KEEL_CHECK(laidOutApart(bar));
        // Spare room went to the bar, up to every button's, and a shortfall came out of the bar: the
        // title kept its own either way, to within a weight of 1 against the bar's 1000.
        KEEL_CHECK_NEAR(bar.bounds().width, std::min(c.room, every), 0.5f);
        KEEL_CHECK_NEAR(title.bounds().width, titleWidth, 0.5f);
        // What it asks for never follows its fold, so a parent cannot chase it.
        KEEL_CHECK_NEAR(bar.measure(BoxConstraints{}).width, menu, 0.01f);
    }

    // Short even of its preset buttons' room, the bar still gives up the room before the title: its
    // buttons crowd, as they did below their own room before, and the title stays whole.
    header.layoutStyle().width = titleWidth + 14.0f + floor - 40.0f;
    header.requestLayout();
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(bar.fold() == PresetBar::Fold::Hidden);
    KEEL_CHECK_NEAR(bar.bounds().width, floor - 40.0f, 0.5f);
    KEEL_CHECK_NEAR(title.bounds().width, titleWidth, 0.5f);

    // A product's own maximum is its own.
    bar.layoutStyle().maxWidth = menu + 4.0f;
    header.layoutStyle().width = titleWidth + 14.0f + every + 40.0f;
    header.requestLayout();
    rig.scene.layoutIfNeeded();
    KEEL_CHECK_NEAR(*bar.layout().maxWidth, menu + 4.0f, 0.01f);
    KEEL_CHECK_NEAR(bar.bounds().width, menu + 4.0f, 0.01f);
    KEEL_CHECK(bar.fold() == PresetBar::Fold::Menu);
}

KEEL_TEST(ui_preset_bar_keeps_the_sound_in_favourites_and_never_over_a_file) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    TempDir dir;
    rig.scene.setSize({1400.0f, 300.0f});
    PresetBar& bar = rig.scene.root().emplace<PresetBar>(
        rig.instance(), presets::Library::Config{factory(rig), dir.path.string(), true});
    std::vector<std::string> said;
    bar.setOnReport([&said](std::string_view text) { said.emplace_back(text); });
    rig.scene.layoutIfNeeded();

    bar.nextButton().activate();
    KEEL_REQUIRE(bar.nameLabel().text() == "Half"); // a factory preset
    bar.keepButton().activate();
    // Named after the preset it came from, numbered past that preset's own name, filed in Favourites.
    KEEL_CHECK(bar.nameLabel().text() == "Half 2");
    const presets::Entry* kept = bar.library().currentEntry();
    KEEL_REQUIRE(kept != nullptr);
    KEEL_CHECK(kept->origin == presets::Origin::User);
    KEEL_CHECK(kept->category == "Favourites");
    std::error_code ec;
    KEEL_CHECK(fs::exists(dir.path / "Half 2.keelpreset", ec));
    KEEL_REQUIRE_EQ(said.size(), std::size_t{1});
    KEEL_CHECK(said.back() == "Kept \"Half 2\" in Favourites.");

    // Pressed again before anything changed, it is kept already, and nothing is written.
    KEEL_CHECK_FALSE(bar.keep());
    KEEL_CHECK(said.back() == "\"Half 2\" is kept already.");
    KEEL_CHECK_EQ(filesIn(dir.path), std::size_t{1});

    // Changed, the sound is a new preset beside the first, which stays as it was.
    const std::string first = fileText(rig.nrt, dir.path / "Half 2.keelpreset");
    rig.instance().bridge().set(rig.gain, 0.8f);
    KEEL_CHECK(bar.keep());
    KEEL_CHECK(bar.nameLabel().text() == "Half 3");
    KEEL_CHECK(fileText(rig.nrt, dir.path / "Half 2.keelpreset") == first);

    // Through the "..." menu, as a narrow editor offers it; "Half 3" counts on from "Half".
    rig.instance().bridge().set(rig.gain, 0.7f);
    bar.openMore();
    KEEL_REQUIRE(bar.moreMenu() != nullptr);
    KEEL_CHECK(bar.moreOpen());
    KEEL_REQUIRE_EQ(bar.moreMenu()->items().size(), std::size_t{3});
    KEEL_CHECK(bar.moreMenu()->items()[0].text == "Keep");
    KEEL_CHECK(bar.moreMenu()->items()[1].text == "Export bank");
    KEEL_CHECK(bar.moreMenu()->items()[2].text == "Import bank");
    bar.moreMenu()->activate(0);
    KEEL_CHECK_FALSE(bar.moreOpen());
    KEEL_CHECK(bar.nameLabel().text() == "Half 4");

    // A product names and tags what it keeps; a number that is part of a name stays part of it.
    bar.setKeeping([] { return PresetBar::Keeping{"Glass 7", {"Favourites", "Keys"}}; });
    rig.instance().bridge().set(rig.gain, 0.6f);
    KEEL_CHECK(bar.keep());
    KEEL_CHECK(bar.nameLabel().text() == "Glass 7");
    kept = bar.library().currentEntry();
    KEEL_REQUIRE(kept != nullptr);
    KEEL_CHECK(kept->category == "Favourites");
    KEEL_CHECK(std::find(kept->tags.begin(), kept->tags.end(), "Keys") != kept->tags.end());
    bar.setKeeping({});
    rig.instance().bridge().set(rig.gain, 0.65f);
    KEEL_CHECK(bar.keep());
    KEEL_CHECK(bar.nameLabel().text() == "Glass 7 2");
    KEEL_CHECK_EQ(filesIn(dir.path), std::size_t{5});

    // With no preset to name it after.
    TempDir empty;
    PresetBar& bare = rig.scene.root().emplace<PresetBar>(rig.instance(), presets::Library::Config{{}, empty.path.string(), true});
    KEEL_CHECK(bare.nameLabel().text() == "No presets");
    KEEL_CHECK(bare.keep());
    KEEL_CHECK(bare.nameLabel().text() == "Kept sound");
}

KEEL_TEST(ui_preset_bar_exports_and_imports_a_bank_through_the_dialogs) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    DialogHost host;
    rig.scene.setHost(&host);
    TempDir mine;
    TempDir theirs;
    TempDir outside; // where the person keeps the bank: not a preset folder
    PresetBar& bar = rig.scene.root().emplace<PresetBar>(
        rig.instance(), presets::Library::Config{factory(rig), mine.path.string(), true});
    std::vector<std::string> said;
    bar.setOnReport([&said](std::string_view text) { said.emplace_back(text); });
    rig.scene.layoutIfNeeded();
    bar.nextButton().activate();
    KEEL_REQUIRE(bar.keep());
    rig.instance().bridge().set(rig.gain, 0.8f);
    KEEL_REQUIRE(bar.keep());

    bar.exportBankButton().activate();
    KEEL_REQUIRE_EQ(host.requests.size(), std::size_t{1});
    const FileDialogRequest& save = host.requests[0];
    KEEL_CHECK(save.kind == FileDialogKind::SaveFile);
    KEEL_CHECK(save.suggestedName == "Keel Gain bank.keelbank"); // the product's name
    KEEL_REQUIRE_EQ(save.filters.size(), std::size_t{1});
    KEEL_CHECK(save.filters[0].name == "Keel Gain preset banks");
    KEEL_CHECK(save.filters[0].extensions == std::vector<std::string>{"keelbank"});
    KEEL_CHECK(save.defaultExtension == "keelbank");
    const fs::path bank = outside.path / "Mine.keelbank";
    host.answer({bank.string()});
    std::error_code ec;
    KEEL_CHECK(fs::exists(bank, ec));
    KEEL_CHECK(said.back() == "Exported 2 presets to Mine.keelbank.");

    // Another person's copy of the product takes the bank in through its own bar.
    PresetBar& other = rig.scene.root().emplace<PresetBar>(rig.instance(), presets::Library::Config{{}, theirs.path.string(), true});
    std::vector<std::string> heard;
    other.setOnReport([&heard](std::string_view text) { heard.emplace_back(text); });
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(other.nameLabel().text() == "No presets");
    other.importBankButton().activate();
    KEEL_REQUIRE_EQ(host.requests.size(), std::size_t{2});
    KEEL_CHECK(host.requests[1].kind == FileDialogKind::OpenFile);
    KEEL_CHECK(host.requests[1].filters[0].extensions == std::vector<std::string>{"keelbank"});
    host.answer({bank.string()});
    KEEL_REQUIRE_EQ(heard.size(), std::size_t{1});
    KEEL_CHECK(heard.back() == "Imported 2 presets.");
    KEEL_CHECK_EQ(other.library().size(), std::size_t{2});
    KEEL_CHECK(other.nameLabel().text() == "(no preset)"); // the bar heard of the rescan
    for (const char* name : {"Half 2.keelpreset", "Half 3.keelpreset"}) {
        KEEL_CHECK(fileText(rig.nrt, theirs.path / name) == fileText(rig.nrt, mine.path / name));
    }

    // Cancelled, nothing happens and nothing is said.
    other.importBankButton().activate();
    host.answer({});
    KEEL_CHECK_EQ(heard.size(), std::size_t{1});

    // The bank again: everything is here already. A file that is not a bank is refused.
    other.importBankButton().activate();
    host.answer({bank.string()});
    KEEL_CHECK(heard.back() == "Imported 0 presets, 2 already here.");
    other.importBankButton().activate();
    host.answer({(mine.path / "Half 2.keelpreset").string()});
    KEEL_CHECK(heard.back() == "Could not import the bank: the file is not a preset bank.");

    // A host without file dialogs: the buttons say so.
    rig.scene.setHost(nullptr);
    bar.exportBankButton().activate();
    KEEL_CHECK(said.back() == "This host gives the plug-in no file dialogs, so a bank cannot be exported here.");
    bar.importBankButton().activate();
    KEEL_CHECK(said.back() == "This host gives the plug-in no file dialogs, so a bank cannot be imported here.");
}

KEEL_TEST(ui_preset_bar_shows_its_messages_in_the_browser_unless_a_product_takes_them) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    TempDir dir;
    rig.scene.setSize({1400.0f, 500.0f});
    PresetBar& bar = rig.scene.root().emplace<PresetBar>(
        rig.instance(), presets::Library::Config{factory(rig), dir.path.string(), true});
    rig.scene.layoutIfNeeded();

    // A kept sound shows by its name in the label; the browser stays shut.
    bar.nextButton().activate();
    KEEL_CHECK(bar.keep());
    KEEL_CHECK_FALSE(bar.browserOpen());

    // Anything else opens the browser with the message in its status line: this scene has no host,
    // so no file dialogs.
    bar.exportBankButton().activate();
    KEEL_CHECK(bar.browserOpen());
    KEEL_REQUIRE(bar.browser() != nullptr);
    KEEL_CHECK(bar.browser()->statusLabel().text() ==
               "This host gives the plug-in no file dialogs, so a bank cannot be exported here.");
    KEEL_CHECK_FALSE(bar.keep()); // kept already, which the browser says
    KEEL_CHECK(bar.browser()->statusLabel().text() == "\"Half 2\" is kept already.");
}
