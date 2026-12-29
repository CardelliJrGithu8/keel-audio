// The preset browser: opened from the bar under the scene root, its rows mirror the library
// (factory presets, then the user's), loading by activation, save as from the name field, rename,
// delete with its confirmation, importing and exporting preset files through the host's dialogs
// or a dropped file, closing by Escape, the Close button or a press outside, and a tooltip on
// every control, with a picture of one showing.

#include <keel/image/image.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/bind/preset_bar.hpp>
#include <keel/ui/bind/preset_browser.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/text/font.hpp>

#include <keel/base/file.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <span>
#include <memory>
#include <optional>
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
        path = fs::temp_directory_path(ec) /
               ("keel-preset-browser-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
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
        scene.setSize({600.0f, 500.0f});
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
            table.push_back(presets::FactoryPreset{text == texts[0] ? "Half" : "Loud", "Basics",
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

DropEvent dragging(DropKind kind, Point scene, std::span<const std::string> paths) {
    DropEvent e;
    e.kind = kind;
    e.scenePosition = scene;
    e.paths = paths;
    return e;
}

PointerEvent at(PointerKind kind, Point scene, PointerButton button = PointerButton::Primary) {
    PointerEvent e;
    e.kind = kind;
    e.scenePosition = scene;
    e.button = button;
    return e;
}

KeyEvent key(Key k) {
    KeyEvent e;
    e.kind = KeyKind::Down;
    e.key = k;
    return e;
}

bool hasGroup(Scene& scene) {
    SemanticTree tree;
    scene.semantics(tree);
    for (const SemanticNode& node : tree.nodes) {
        if (node.role == SemanticRole::Group) {
            return true;
        }
    }
    return false;
}

} // namespace

KEEL_TEST(ui_preset_browser_lists_loads_saves_renames_and_deletes) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    TempDir dir;
    Element& header = rig.scene.root().emplace<Element>(); // the bar sits in a header row, as in the editors
    header.layoutStyle().alignItems = Align::Center;
    PresetBar& bar = header.emplace<PresetBar>(rig.instance(), presets::Library::Config{factory(rig), dir.path.string(), true});
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(bar.browser() == nullptr);
    KEEL_CHECK_FALSE(bar.browserOpen());

    // Browse creates the browser under the root, dropped below the bar, with the list focused.
    bar.browseButton().activate();
    KEEL_REQUIRE(bar.browser() != nullptr);
    PresetBrowser& browser = *bar.browser();
    KEEL_CHECK(bar.browserOpen());
    KEEL_CHECK(browser.parent() == &rig.scene.root());
    KEEL_CHECK(rig.scene.focused() == &browser.list());
    rig.scene.layoutIfNeeded();
    KEEL_CHECK_NEAR(browser.bounds().width, 600.0f, 1e-3f);
    KEEL_CHECK_NEAR(browser.bounds().height, 500.0f, 1e-3f);
    KEEL_CHECK(browser.panel().bounds().y >= bar.sceneBounds().bottom());
    KEEL_CHECK(browser.panel().bounds().width > 300.0f);
    KEEL_CHECK(browser.panel().bounds().bottom() <= 500.0f);

    // Rows: "Factory", Half, Loud; no user presets yet, so no "User" header.
    KEEL_REQUIRE_EQ(browser.list().rowCount(), std::size_t{3});
    KEEL_CHECK(browser.list().rows()[0].header);
    KEEL_CHECK(browser.list().rows()[1].text == "Half");
    KEEL_CHECK(browser.list().rows()[1].detail == "Basics");
    KEEL_CHECK(browser.entryAt(1) == std::optional<std::size_t>{0});
    KEEL_CHECK_FALSE(browser.entryAt(0).has_value());
    KEEL_CHECK_FALSE(browser.loadButton().enabled()); // nothing selected
    KEEL_CHECK_FALSE(browser.renameButton().enabled());

    // Selecting fills the name field; activating loads; the bar's label follows the library.
    browser.list().selectFromUser(2);
    KEEL_CHECK(browser.nameField().text() == "Loud");
    KEEL_CHECK(browser.loadButton().enabled());
    KEEL_CHECK_FALSE(browser.renameButton().enabled()); // factory presets are neither renamed nor deleted
    KEEL_CHECK_FALSE(browser.deleteButton().enabled());
    browser.list().activate();
    KEEL_CHECK_NEAR(rig.instance().values().get(rig.gain), 1.5f, 1e-6f);
    KEEL_CHECK(bar.nameLabel().text() == "Loud");
    KEEL_CHECK(browser.statusLabel().text() == "Loaded");

    // Save as with a typed name: the user preset appears under its header, selected and current.
    rig.instance().bridge().set(rig.gain, 0.7f);
    KEEL_CHECK(bar.nameLabel().text() == "Loud *");
    browser.nameField().setText("My Lead");
    browser.saveAsButton().activate();
    KEEL_REQUIRE_EQ(browser.list().rowCount(), std::size_t{5}); // Factory, Half, Loud, User, My Lead
    KEEL_CHECK(browser.list().rows()[3].header);
    KEEL_CHECK(browser.list().rows()[3].text == "User");
    KEEL_CHECK(browser.list().rows()[4].text == "My Lead");
    KEEL_CHECK(browser.selectedEntry() == std::optional<std::size_t>{2});
    KEEL_CHECK(bar.nameLabel().text() == "My Lead");
    KEEL_CHECK(browser.renameButton().enabled());
    KEEL_CHECK(browser.statusLabel().text() == "Saved");
    std::error_code ec;
    KEEL_CHECK(fs::exists(dir.path / "My Lead.keelpreset", ec));

    // Enter in the name field saves as well; the new file becomes the selection.
    browser.nameField().setText("Second");
    rig.scene.setFocus(&browser.nameField());
    rig.scene.key(key(Key::Enter));
    KEEL_CHECK_EQ(browser.list().rowCount(), std::size_t{6});
    KEEL_CHECK(fs::exists(dir.path / "Second.keelpreset", ec));
    KEEL_CHECK(browser.nameField().text() == "Second");
    KEEL_REQUIRE(browser.selectedEntry().has_value());
    KEEL_CHECK(bar.library().entries()[*browser.selectedEntry()].name == "Second");

    // Rename the selected user preset to the field's text: the file moves, the current entry follows.
    browser.nameField().setText("Bright Lead");
    browser.renameButton().activate();
    KEEL_CHECK(browser.statusLabel().text() == "Renamed");
    KEEL_CHECK(fs::exists(dir.path / "Bright Lead.keelpreset", ec));
    KEEL_CHECK_FALSE(fs::exists(dir.path / "Second.keelpreset", ec));
    KEEL_CHECK(bar.nameLabel().text() == "Bright Lead");
    KEEL_REQUIRE(browser.selectedEntry().has_value());
    KEEL_CHECK(bar.library().entries()[*browser.selectedEntry()].name == "Bright Lead");
    KEEL_CHECK(browser.list().rows()[4].text == "Bright Lead"); // sorted before "My Lead"
    KEEL_CHECK(browser.list().rows()[5].text == "My Lead");

    // Delete wants a second press; changing the selection disarms it.
    browser.deleteButton().activate();
    KEEL_CHECK(browser.deleteArmed());
    KEEL_CHECK(browser.deleteButton().text() == "Confirm");
    browser.list().selectFromUser(5); // My Lead
    KEEL_CHECK_FALSE(browser.deleteArmed());
    KEEL_CHECK(browser.deleteButton().text() == "Delete");
    browser.deleteButton().activate();
    browser.deleteButton().activate();
    KEEL_CHECK_FALSE(fs::exists(dir.path / "My Lead.keelpreset", ec));
    KEEL_CHECK_EQ(browser.list().rowCount(), std::size_t{5});
    KEEL_CHECK(browser.statusLabel().text() == "Deleted");
    KEEL_CHECK_FALSE(browser.deleteArmed());

    // Escape from the list closes; the Browse button takes the focus back; Browse reopens the same element.
    rig.scene.setFocus(&browser.list());
    rig.scene.key(key(Key::Escape));
    KEEL_CHECK_FALSE(bar.browserOpen());
    KEEL_CHECK_FALSE(browser.visible());
    KEEL_CHECK(rig.scene.focused() == &bar.browseButton());
    KEEL_CHECK_FALSE(hasGroup(rig.scene)); // hidden: not described
    bar.browseButton().activate();
    KEEL_CHECK(bar.browserOpen());
    KEEL_CHECK(bar.browser() == &browser);
    KEEL_CHECK(hasGroup(rig.scene));

    // A press inside the panel keeps it open; one outside closes it; so does the Close button.
    rig.scene.layoutIfNeeded();
    const Rect panel = browser.panel().sceneBounds();
    const Point inside{panel.x + 5.0f, panel.y + 5.0f};
    rig.scene.pointer(at(PointerKind::Down, inside));
    rig.scene.pointer(at(PointerKind::Up, inside));
    KEEL_CHECK(bar.browserOpen());
    const Point outside{590.0f, 490.0f};
    rig.scene.pointer(at(PointerKind::Down, outside));
    rig.scene.pointer(at(PointerKind::Up, outside));
    KEEL_CHECK_FALSE(bar.browserOpen());
    bar.openBrowser();
    browser.closeButton().activate();
    KEEL_CHECK_FALSE(bar.browserOpen());

    // Removing the bar leaves a detached browser that does nothing; the tree tears down cleanly.
    bar.openBrowser();
    static_cast<void>(header.remove(bar));
    KEEL_CHECK(browser.library() == nullptr);
    KEEL_CHECK_FALSE(browser.visible());
    browser.refresh();
    browser.saveAs();
    browser.load();
    KEEL_CHECK_EQ(browser.list().rowCount(), std::size_t{0});
}

KEEL_TEST(ui_preset_browser_imports_and_exports_preset_files) {
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    DialogHost host;
    rig.scene.setHost(&host);
    TempDir dir;
    TempDir outside; // where the user's files live: not the library's directory
    Element& header = rig.scene.root().emplace<Element>();
    PresetBar& bar = header.emplace<PresetBar>(rig.instance(), presets::Library::Config{factory(rig), dir.path.string(), true});
    rig.scene.layoutIfNeeded();
    bar.openBrowser();
    PresetBrowser* browser = bar.browser();
    KEEL_REQUIRE(browser != nullptr);
    rig.scene.layoutIfNeeded();

    // A preset file written outside the library is what a downloaded one looks like.
    rig.instance().values().set(rig.gain, 1.75f);
    const std::string bytes = presets::encode(rig.instance(), presets::metadataFor(rig.instance(), "Gift", "A friend", {},
                                                                                  std::vector<std::string>{"Leads", "Bright"}));
    const fs::path gift = outside.path / "Gift.keelpreset";
    KEEL_REQUIRE(base::writeFile(rig.nrt, gift.string().c_str(),
                                 std::as_bytes(std::span<const char>(bytes.data(), bytes.size())))
                     .ok());
    rig.instance().values().set(rig.gain, 1.0f);

    // Import asks for a file, and the answer copies it into the library as a user preset that
    // carries the envelope's name and tags.
    const std::size_t before = browser->library()->entries().size();
    KEEL_CHECK(browser->importButton().enabled());
    browser->importButton().activate();
    KEEL_REQUIRE_EQ(host.requests.size(), std::size_t{1});
    KEEL_CHECK(host.requests[0].kind == FileDialogKind::OpenFile);
    KEEL_CHECK(host.requests[0].title == "Import preset");
    KEEL_REQUIRE_EQ(host.requests[0].filters.size(), std::size_t{1});
    KEEL_CHECK(host.requests[0].filters[0].extensions[0] == "keelpreset");
    host.answer({gift.string()});
    KEEL_CHECK_EQ(browser->library()->entries().size(), before + 1);
    KEEL_CHECK(browser->statusLabel().text() == "Imported");
    const auto imported = browser->selectedEntry();
    KEEL_REQUIRE(imported.has_value());
    const presets::Entry& entry = browser->library()->entries()[*imported];
    KEEL_CHECK(entry.name == "Gift");
    KEEL_CHECK(entry.origin == presets::Origin::User);
    KEEL_CHECK(entry.category == "Leads");
    KEEL_CHECK(std::fabs(rig.instance().values().get(rig.gain) - 1.75f) < 1e-6f); // the sound came with it

    // Cancelling the dialog imports nothing.
    browser->importButton().activate();
    host.answer({});
    KEEL_CHECK_EQ(browser->library()->entries().size(), before + 1);

    // Export writes the selected user preset's own bytes wherever the user says.
    KEEL_CHECK(browser->exportButton().enabled());
    browser->exportButton().activate();
    KEEL_REQUIRE_EQ(host.requests.size(), std::size_t{3});
    KEEL_CHECK(host.requests[2].kind == FileDialogKind::SaveFile);
    KEEL_CHECK(host.requests[2].suggestedName == "Gift.keelpreset");
    const fs::path copy = outside.path / "Copy.keelpreset";
    host.answer({copy.string()});
    KEEL_CHECK(browser->statusLabel().text() == "Exported");
    auto written = base::readFile(rig.nrt, copy.string().c_str());
    KEEL_REQUIRE(written.ok());
    auto decoded = presets::decode(written.value());
    KEEL_REQUIRE(decoded.ok());
    KEEL_CHECK(decoded.value().meta.name == "Gift");
    KEEL_CHECK(decoded.value().meta.author == "A friend");

    // A factory preset cannot be exported, and says so as Retag does.
    const auto factoryRow = browser->rowOf(0);
    KEEL_REQUIRE(factoryRow.has_value());
    browser->list().selectFromUser(*factoryRow);
    KEEL_CHECK_FALSE(browser->exportButton().enabled());
    browser->exportPreset();
    KEEL_CHECK(browser->statusLabel().text() == "Select a user preset");
    KEEL_CHECK_EQ(host.requests.size(), std::size_t{3}); // nothing was asked for

    // Importing the same file again writes over the preset it made, because the library keeps the
    // current preset's own file free for a save under the same name; two imports of one file leave
    // one preset, which is what a second drop of the same pack should do.
    browser->importFile(gift.string());
    KEEL_CHECK(browser->statusLabel().text() == "Imported");
    KEEL_CHECK_EQ(browser->library()->entries().size(), before + 1);

    // A preset file dropped on the browser takes the same path as Import; anything else is refused.
    rig.instance().values().set(rig.gain, 0.25f);
    const std::string other = presets::encode(rig.instance(), presets::metadataFor(rig.instance(), "Bell", {}, {},
                                                                                  std::vector<std::string>{"Keys"}));
    const fs::path bell = outside.path / "Bell.keelpreset";
    KEEL_REQUIRE(base::writeFile(rig.nrt, bell.string().c_str(),
                                 std::as_bytes(std::span<const char>(other.data(), other.size())))
                     .ok());
    const std::vector<std::string> notPresets{outside.path.string() + "\\Notes.txt"};
    const std::vector<std::string> presetFile{bell.string()};
    const Point over = browser->panel().sceneBounds().center();
    KEEL_CHECK_FALSE(rig.scene.drop(dragging(DropKind::Over, over, notPresets)));
    KEEL_CHECK(rig.scene.drop(dragging(DropKind::Over, over, presetFile)));
    KEEL_CHECK(rig.scene.dropTarget() == browser);
    KEEL_CHECK(browser->dropHovered());
    KEEL_CHECK(rig.scene.drop(dragging(DropKind::Drop, over, presetFile)));
    KEEL_CHECK_EQ(browser->library()->entries().size(), before + 2);
    KEEL_CHECK(browser->statusLabel().text() == "Imported");
    const auto dropped = browser->selectedEntry();
    KEEL_REQUIRE(dropped.has_value());
    KEEL_CHECK(browser->library()->entries()[*dropped].name == "Bell");

    // A file that is not a preset at all is refused by the decode, not by the extension alone.
    const fs::path fake = outside.path / "Broken.keelpreset";
    const char junk[] = "not a preset";
    KEEL_REQUIRE(base::writeFile(rig.nrt, fake.string().c_str(), std::as_bytes(std::span<const char>(junk, sizeof(junk) - 1))).ok());
    browser->importFile(fake.string());
    KEEL_CHECK_EQ(browser->library()->entries().size(), before + 2);
    KEEL_CHECK(browser->statusLabel().text() != "Imported");

    rig.scene.setHost(nullptr);
}

KEEL_TEST(ui_preset_browser_filters_by_search_and_category) {
    // The category pane lists All and the library's categories with counts; the search field
    // narrows the rows word by word as it is typed; the two combine; the tags field names the
    // tags a saved preset gets and Retag rewrites a user preset's (M34); a rename keeps them; a
    // selection that a filter hides is dropped.
    Rig rig;
    KEEL_REQUIRE(rig.fonts != nullptr);
    TempDir dir;
    Element& header = rig.scene.root().emplace<Element>();
    header.layoutStyle().alignItems = Align::Center;
    PresetBar& bar = header.emplace<PresetBar>(rig.instance(), presets::Library::Config{factory(rig), dir.path.string(), true});
    rig.scene.layoutIfNeeded();
    bar.browseButton().activate();
    KEEL_REQUIRE(bar.browser() != nullptr);
    PresetBrowser& browser = *bar.browser();
    rig.scene.layoutIfNeeded();
    KEEL_CHECK(browser.categoryList().bounds().width > 100.0f);
    KEEL_CHECK(browser.list().bounds().x > browser.categoryList().bounds().x);

    KEEL_REQUIRE_EQ(browser.categoryList().rowCount(), std::size_t{2});
    KEEL_CHECK(browser.categoryList().rows()[0].text == "All");
    KEEL_CHECK(browser.categoryList().rows()[0].detail == "2");
    KEEL_CHECK(browser.categoryList().rows()[1].text == "Basics");
    KEEL_CHECK(browser.categoryList().selected() == std::optional<std::size_t>{0});
    KEEL_CHECK(browser.selectedCategory().empty());

    // Typing narrows the rows; no match leaves one header saying so.
    browser.searchField().insertText("lou");
    KEEL_REQUIRE_EQ(browser.list().rowCount(), std::size_t{2}); // Factory, Loud
    KEEL_CHECK(browser.list().rows()[1].text == "Loud");
    browser.searchField().insertText("zz");
    KEEL_REQUIRE_EQ(browser.list().rowCount(), std::size_t{1});
    KEEL_CHECK(browser.list().rows()[0].text == "No matches");
    KEEL_CHECK(browser.list().rows()[0].header);
    browser.searchField().selectAll();
    browser.searchField().deleteBackward();
    KEEL_CHECK_EQ(browser.list().rowCount(), std::size_t{3});

    // Selecting fills the tags field (a factory preset's category when it has no tags); Save as
    // with a tag tags the file.
    browser.list().selectFromUser(1);
    KEEL_CHECK(browser.tagsField().text() == "Basics");
    KEEL_CHECK_FALSE(browser.retagButton().enabled());
    browser.nameField().setText("Soft Pad");
    browser.tagsField().setText("Pads");
    browser.saveAsButton().activate();
    KEEL_CHECK(browser.statusLabel().text() == "Saved");
    KEEL_REQUIRE_EQ(browser.categoryList().rowCount(), std::size_t{3}); // All, Basics, Pads
    KEEL_CHECK(browser.categoryList().rows()[2].text == "Pads");
    KEEL_CHECK(browser.categoryList().rows()[2].detail == "1");
    KEEL_REQUIRE(browser.selectedEntry().has_value());
    const presets::Entry& saved = bar.library().entries()[*browser.selectedEntry()];
    KEEL_CHECK(saved.name == "Soft Pad");
    KEEL_CHECK(saved.category == "Pads");
    KEEL_REQUIRE_EQ(saved.tags.size(), std::size_t{1});
    KEEL_CHECK(saved.tags[0] == "Pads");
    KEEL_CHECK(browser.list().rows()[4].detail == "Pads");

    // Retag rewrites a user preset's tags from the field (trimmed, empties and duplicates dropped);
    // the first is its category and the pane follows; Enter in the field retags too; a factory
    // preset cannot be retagged.
    KEEL_CHECK(browser.tagsField().text() == "Pads");
    KEEL_CHECK(browser.retagButton().enabled());
    browser.tagsField().setText(" Leads , Bright,, Leads ");
    browser.retagButton().activate();
    KEEL_CHECK(browser.statusLabel().text() == "Retagged");
    KEEL_REQUIRE(browser.selectedEntry().has_value());
    const presets::Entry& retagged = bar.library().entries()[*browser.selectedEntry()];
    KEEL_CHECK(retagged.name == "Soft Pad");
    KEEL_CHECK(retagged.category == "Leads");
    KEEL_REQUIRE_EQ(retagged.tags.size(), std::size_t{2});
    KEEL_CHECK(retagged.tags[1] == "Bright");
    KEEL_CHECK(browser.tagsField().text() == "Leads, Bright");
    KEEL_REQUIRE_EQ(browser.categoryList().rowCount(), std::size_t{3}); // All, Basics, Leads
    KEEL_CHECK(browser.categoryList().rows()[2].text == "Leads");
    KEEL_CHECK(browser.list().rows()[4].detail == "Leads");
    rig.scene.setFocus(&browser.tagsField());
    browser.tagsField().setText("Pads");
    rig.scene.key(key(Key::Enter));
    KEEL_CHECK(browser.statusLabel().text() == "Retagged");
    KEEL_CHECK(bar.library().entries()[*browser.selectedEntry()].category == "Pads");
    KEEL_CHECK(browser.categoryList().rows()[2].text == "Pads");
    browser.list().selectFromUser(1); // Half, a factory preset
    KEEL_CHECK(browser.tagsField().text() == "Basics");
    KEEL_CHECK_FALSE(browser.retagButton().enabled());
    browser.retag();
    KEEL_CHECK(browser.statusLabel().text() == "Select a user preset");
    browser.list().selectFromUser(4); // Soft Pad again

    // A category keeps only its presets; a selection it hides is dropped; All brings them back.
    browser.categoryList().selectFromUser(2);
    KEEL_CHECK(browser.selectedCategory() == "Pads");
    KEEL_REQUIRE_EQ(browser.list().rowCount(), std::size_t{2}); // User, Soft Pad
    KEEL_CHECK(browser.list().rows()[1].text == "Soft Pad");
    KEEL_CHECK(browser.selectedEntry().has_value());
    browser.categoryList().selectFromUser(1);
    KEEL_REQUIRE_EQ(browser.list().rowCount(), std::size_t{3}); // Factory, Half, Loud
    KEEL_CHECK_FALSE(browser.selectedEntry().has_value());
    KEEL_CHECK_FALSE(browser.loadButton().enabled());
    browser.categoryList().selectFromUser(0);
    KEEL_CHECK_EQ(browser.list().rowCount(), std::size_t{5});

    // Search and category combine; a rename keeps the tag; the pane survives a refresh.
    browser.searchField().insertText("pad");
    KEEL_REQUIRE_EQ(browser.list().rowCount(), std::size_t{2}); // User, Soft Pad
    browser.list().selectFromUser(1);
    browser.nameField().setText("Softer Pad");
    browser.renameButton().activate();
    KEEL_CHECK(browser.statusLabel().text() == "Renamed");
    KEEL_REQUIRE(browser.selectedEntry().has_value());
    KEEL_CHECK(bar.library().entries()[*browser.selectedEntry()].name == "Softer Pad");
    KEEL_CHECK(bar.library().entries()[*browser.selectedEntry()].category == "Pads");
    browser.categoryList().selectFromUser(2);
    browser.refresh();
    KEEL_CHECK(browser.selectedCategory() == "Pads");
    KEEL_REQUIRE_EQ(browser.list().rowCount(), std::size_t{2});
    KEEL_CHECK(browser.list().rows()[1].text == "Softer Pad");
}

namespace {

/// Everything under `e` that a person operates, which is everything that takes the focus.
void collectControls(Element& e, std::vector<Element*>& out) {
    if (e.focusable()) {
        out.push_back(&e);
    }
    for (const std::unique_ptr<Element>& c : e.children()) {
        collectControls(*c, out);
    }
}

/// A control as a failure names it: its kind, and what a screen reader calls it.
std::string nameOf(const Element& e) {
    SemanticNode node;
    detail::fillSemanticNode(e, node);
    return std::string(e.typeName()) + " \"" + node.name + "\"";
}

/// Draws an arrow pointer with its tip at `tip` into a picture a person will look at, so they can
/// see where it rests. Not the scene's ink: drawn after every check on the pixels.
void drawPointer(image::Image& img, Point tip) {
    static constexpr const char* kArrow[] = {
        "X",          "XX",       "X.X",      "X..X",      "X...X",     "X....X",   "X.....X",  "X......X", "X.......X",
        "X........X", "X.....XXXXX", "X..X..X", "X.X X..X", "XX  X..X", "X    X..X", "     X..X", "      XX"};
    const auto x0 = static_cast<std::int64_t>(tip.x);
    const auto y0 = static_cast<std::int64_t>(tip.y);
    for (std::size_t row = 0; row < std::size(kArrow); ++row) {
        for (std::size_t col = 0; kArrow[row][col] != '\0'; ++col) {
            const char c = kArrow[row][col];
            const std::int64_t x = x0 + static_cast<std::int64_t>(col);
            const std::int64_t y = y0 + static_cast<std::int64_t>(row);
            if (c == ' ' || x < 0 || y < 0 || x >= static_cast<std::int64_t>(img.width()) ||
                y >= static_cast<std::int64_t>(img.height())) {
                continue;
            }
            std::uint8_t* p = img.pixel(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y));
            const std::uint8_t v = c == 'X' ? 0 : 255;
            p[0] = v;
            p[1] = v;
            p[2] = v;
            p[3] = 255;
        }
    }
}

/// A browser opened from its bar over a library holding one user preset, which is selected, with a
/// host that has file dialogs: every action is enabled, since a disabled control takes no pointer
/// and so shows no tooltip at all.
struct OpenBrowser {
    Rig rig;
    DialogHost host;
    TempDir dir;
    PresetBar* bar = nullptr;
    PresetBrowser* browser = nullptr;

    OpenBrowser() {
        if (rig.fonts == nullptr) {
            return;
        }
        rig.scene.setHost(&host);
        Element& header = rig.scene.root().emplace<Element>();
        header.layoutStyle().alignItems = Align::Center;
        bar = &header.emplace<PresetBar>(rig.instance(), presets::Library::Config{factory(rig), dir.path.string(), true});
        rig.scene.layoutIfNeeded();
        bar->openBrowser();
        browser = bar->browser();
        if (browser == nullptr) {
            return;
        }
        browser->nameField().setText("Warm Keys");
        browser->tagsField().setText("Keys, Soft");
        browser->saveAsButton().activate();
        rig.scene.layoutIfNeeded();
    }
    ~OpenBrowser() { rig.scene.setHost(nullptr); }
    OpenBrowser(const OpenBrowser&) = delete;
    OpenBrowser& operator=(const OpenBrowser&) = delete;

    /// Rests the pointer at `p` for longer than the delay, arriving from the scrim's corner.
    void rest(Point p) {
        rig.scene.pointer(at(PointerKind::Move, {2.0f, 2.0f}, PointerButton::None));
        rig.scene.pointer(at(PointerKind::Move, p, PointerButton::None));
        clock += 1.0;
        static_cast<void>(rig.scene.frame(clock));
    }
    double clock = 0.0;
};

} // namespace

KEEL_TEST(ui_preset_browser_every_control_says_what_it_does) {
    // Every control a person operates in the browser has a tooltip saying what it does, and resting
    // the pointer on it shows that text. The controls are found by walking the browser's own tree -
    // whatever takes the focus is a control - so one added later without a tooltip fails here rather
    // than in a product's help test. Load, Delete, Close, the search, name and tags fields and the
    // two lists had none until 2026-09-25; High Wired Nerves had been setting its own through the
    // accessors after the browser first opened.
    OpenBrowser open;
    KEEL_REQUIRE(open.browser != nullptr);
    PresetBrowser& browser = *open.browser;
    KEEL_REQUIRE(browser.selectedEntry().has_value());

    std::vector<Element*> controls;
    collectControls(browser, controls);
    const std::vector<Element*> named{&browser.loadButton(),   &browser.saveAsButton(), &browser.renameButton(),
                                      &browser.retagButton(),  &browser.deleteButton(), &browser.importButton(),
                                      &browser.exportButton(), &browser.closeButton(),  &browser.searchField(),
                                      &browser.nameField(),    &browser.tagsField(),    &browser.categoryList(),
                                      &browser.list()};
    for (Element* e : named) {
        KEEL_CHECK(std::find(controls.begin(), controls.end(), e) != controls.end());
    }
    KEEL_CHECK(controls.size() >= named.size());
    std::printf("      %zu controls in the browser\n", controls.size());

    for (Element* control : controls) {
        const std::string name = nameOf(*control);
        if (control->tooltip().empty()) {
            KEEL_FAIL(("no tooltip on the browser's " + name).c_str());
            continue;
        }
        KEEL_CHECK(control->enabled());
        open.rest(control->sceneBounds().center());
        if (!open.rig.scene.tooltipVisible() || open.rig.scene.tooltipText() != control->tooltip()) {
            const std::string shown = open.rig.scene.tooltipVisible() ? "\"" + open.rig.scene.tooltipText() + "\"" : "nothing";
            KEEL_FAIL(("the pointer on the browser's " + name + " shows " + shown).c_str());
        }
    }

    // The lists are named for what they hold, not by their tooltips, which would otherwise be read
    // out as their names (a list describes itself without one).
    KEEL_CHECK(nameOf(browser.list()) == "ListView \"Presets\"");
    KEEL_CHECK(nameOf(browser.categoryList()) == "ListView \"Categories\"");
}

KEEL_TEST(ui_preset_browser_tooltip_picture) {
    // The browser open over a user preset, the pointer resting on a row of the preset list and then
    // on Delete: each shows its tooltip over the panel. The pictures are left in the working
    // directory as keel_ui_bind_preset_browser_list_tooltip.png and _delete_tooltip.png for a
    // person to look at; checked here, the box is drawn in the tooltip's colour where the scene says.
    OpenBrowser open;
    KEEL_REQUIRE(open.browser != nullptr);
    PresetBrowser& browser = *open.browser;
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(open.rig.nrt, options);
    KEEL_REQUIRE(renderer.ok());
    renderer.value()->setGlyphRasterizer(&open.rig.fonts->rasterizer());
    Scene& scene = open.rig.scene;

    const Rect row = browser.list().rowRect(1).translated(browser.list().sceneBounds().origin());
    struct Shot {
        const char* file;
        Element* control;
        Point at;
    };
    for (const Shot& shot : {Shot{"keel_ui_bind_preset_browser_list_tooltip.png", &browser.list(), {row.x + 60.0f, row.center().y}},
                             Shot{"keel_ui_bind_preset_browser_delete_tooltip.png", &browser.deleteButton(),
                                  browser.deleteButton().sceneBounds().center()}}) {
        open.rest(shot.at);
        KEEL_REQUIRE(scene.tooltipVisible());
        KEEL_CHECK(scene.tooltipText() == shot.control->tooltip());
        DisplayList list;
        static_cast<void>(scene.paint(list));
        auto target = renderer.value()->createOffscreenTarget(600, 500);
        KEEL_REQUIRE(target.ok());
        gpu::RenderParams params;
        params.clearColor = scene.theme().color(theme::kColorBackground);
        KEEL_REQUIRE(renderer.value()->render(list, *target.value(), params).ok());
        auto pixels = renderer.value()->readback(*target.value());
        KEEL_REQUIRE(pixels.ok());
        image::Image& picture = pixels.value();
        const Rect box = scene.tooltipRect();
        std::printf("      %s: \"%s\" in %.0f x %.0f at (%.0f, %.0f), %zu lines\n", shot.file, scene.tooltipText().c_str(),
                    static_cast<double>(box.width), static_cast<double>(box.height), static_cast<double>(box.x),
                    static_cast<double>(box.y), scene.tooltipLineCount());
        // Inside the box's left padding, where no glyph reaches: the tooltip's own fill.
        const std::uint8_t* p = picture.pixel(static_cast<std::uint32_t>(box.x + 4.0f), static_cast<std::uint32_t>(box.center().y));
        const std::uint32_t want = scene.theme().color(theme::kColorSurfaceRaised).toRgba8();
        const auto near = [](int a, std::uint32_t b) { return std::abs(a - static_cast<int>(b & 0xff)) <= 3; };
        std::printf("      the box's fill: %u %u %u\n", p[0], p[1], p[2]);
        KEEL_CHECK(near(p[0], want >> 24) && near(p[1], want >> 16) && near(p[2], want >> 8));
        drawPointer(picture, shot.at);
        KEEL_CHECK(image::savePng(open.rig.nrt, shot.file, picture).ok());
    }
}

namespace {

/// An editor of `size` with the bar in a header row, as in the products, over a library whose user
/// presets live in `directory`, and the browser open.
struct SizedEditor {
    Rig rig;
    PresetBar* bar = nullptr;
    PresetBrowser* browser = nullptr;

    SizedEditor(Size size, const fs::path& directory) {
        if (rig.fonts == nullptr) {
            return;
        }
        rig.scene.setSize(size);
        Element& header = rig.scene.root().emplace<Element>();
        header.layoutStyle().alignItems = Align::Center;
        bar = &header.emplace<PresetBar>(rig.instance(), presets::Library::Config{factory(rig), directory.string(), true});
        rig.scene.layoutIfNeeded();
        bar->openBrowser();
        browser = bar->browser();
        rig.scene.layoutIfNeeded();
    }
};

/// The first fixed control laid out shorter than it measures, or (with `lists`) a list shorter than
/// its minimum rows; empty when there is none.
std::string squashed(PresetBrowser& browser, bool lists = true) {
    const BoxConstraints loose = BoxConstraints::loose({BoxConstraints::kUnbounded, BoxConstraints::kUnbounded});
    struct Named {
        const char* name;
        Element* element;
    };
    for (const Named& n : {Named{"Search", &browser.searchField()}, Named{"Preset name", &browser.nameField()},
                           Named{"Category, tags", &browser.tagsField()}, Named{"Save as", &browser.saveAsButton()},
                           Named{"Load", &browser.loadButton()}, Named{"Rename", &browser.renameButton()},
                           Named{"Retag", &browser.retagButton()}, Named{"Delete", &browser.deleteButton()},
                           Named{"Import", &browser.importButton()}, Named{"Export", &browser.exportButton()},
                           Named{"Close", &browser.closeButton()}}) {
        const float measured = n.element->measure(loose).height;
        if (n.element->bounds().height + 0.01f < measured) {
            return std::string(n.name) + " is " + std::to_string(n.element->bounds().height) + " tall against " +
                   std::to_string(measured) + " measured";
        }
    }
    const float rows = static_cast<float>(PresetBrowser::kMinimumListRows) * browser.list().rowHeight();
    for (ListView* list : {&browser.list(), &browser.categoryList()}) {
        if (lists && list->bounds().height + 0.01f < rows) {
            return "a list is " + std::to_string(list->bounds().height) + " tall against " + std::to_string(rows);
        }
    }
    return {};
}

PointerEvent click(PointerKind kind, Point scene, std::uint32_t count) {
    PointerEvent e = at(kind, scene);
    e.clickCount = count;
    return e;
}

} // namespace

KEEL_TEST(ui_preset_browser_keeps_every_row_whole_and_uses_the_editors_room) {
    // COLLISION's editor at its preferred 686 x 297 (2026-09-27; the owner: "too small"). The panel was
    // a 480 x 209 strip under the bar, and every row shrank to fit it: the name fields and the six
    // buttons were cut through their text and four presets showed. Now the rows keep their height and
    // only the lists give way, the panel opens at the default where the editor has room - below the
    // bar when it fits there, otherwise up as far as it needs. An editor too short for even the
    // minimum (500 x 180; no product's is) gets a panel that fills it, the fixed rows whole and the
    // lists given what is left: a panel cannot be taller than its editor, and cutting a row through
    // its text is what this was about.
    TempDir dir;
    for (const Size size : {Size{686.0f, 297.0f}, Size{520.0f, 240.0f}, Size{500.0f, 180.0f}, Size{1029.0f, 600.0f}}) {
        SizedEditor editor(size, dir.path);
        KEEL_REQUIRE(editor.browser != nullptr);
        PresetBrowser& browser = *editor.browser;
        const Rect panel = browser.panel().bounds();
        const Size minimum = browser.minimumPanelSize();
        const Size preferred = browser.defaultPanelSize();
        const float bar = editor.bar->sceneBounds().bottom();
        const bool roomy = size.height - 2.0f * PresetBrowser::kMargin >= minimum.height;
        const std::string cut = squashed(browser, roomy);
        std::printf("      editor %.0f x %.0f: panel %.0f x %.0f at (%.0f, %.0f), bar ends at %.0f; minimum %.0f x %.0f, "
                    "default %.0f x %.0f; list %.0f tall%s%s\n",
                    static_cast<double>(size.width), static_cast<double>(size.height), static_cast<double>(panel.width),
                    static_cast<double>(panel.height), static_cast<double>(panel.x), static_cast<double>(panel.y),
                    static_cast<double>(bar), static_cast<double>(minimum.width), static_cast<double>(minimum.height),
                    static_cast<double>(preferred.width), static_cast<double>(preferred.height),
                    static_cast<double>(browser.list().bounds().height), cut.empty() ? "" : "; ", cut.c_str());
        KEEL_CHECK(cut.empty());
        if (roomy) {
            KEEL_CHECK(panel.width >= minimum.width - 0.01f && panel.height >= minimum.height - 0.01f);
        } else {
            KEEL_CHECK_NEAR(panel.height, size.height - 2.0f * PresetBrowser::kMargin, 0.01f); // it fills the editor
            KEEL_CHECK(panel.bottom() <= size.height - PresetBrowser::kMargin + 0.01f);
            KEEL_CHECK(browser.list().bounds().height > 0.0f);
        }
        KEEL_CHECK(preferred.width >= PresetBrowser::kDefaultWidth);
        if (size.width == 1029.0f) {
            KEEL_CHECK_NEAR(panel.width, preferred.width, 0.01f); // room for the default: all of it
            KEEL_CHECK_NEAR(panel.height, preferred.height, 0.01f);
            KEEL_CHECK(panel.y >= bar); // and below the bar
        } else if (size.width == 686.0f) {
            KEEL_CHECK_NEAR(panel.width, PresetBrowser::kDefaultWidth, 0.01f); // wider than the old 480
            KEEL_CHECK_NEAR(panel.height, size.height - 2.0f * PresetBrowser::kMargin, 0.01f); // the editor's height
            KEEL_CHECK(browser.list().bounds().height > 4.0f * browser.list().rowHeight()); // more than the old four
        }
    }
}

KEEL_TEST(ui_preset_browser_resizes_from_its_corner_and_remembers_the_size) {
    // The grip in the panel's bottom-right corner: a drag moves that corner and nothing else, between
    // the panel's minimum and the editor's edges, and never closes the browser, even released outside
    // the panel; a double click returns to the default. The size outlives a close and the editor.
    TempDir dir;
    Size chosen;
    {
        SizedEditor editor({1029.0f, 600.0f}, dir.path);
        KEEL_REQUIRE(editor.browser != nullptr);
        PresetBrowser& browser = *editor.browser;
        Scene& scene = editor.rig.scene;
        KEEL_CHECK(browser.resizeGrip().cursor() == Cursor::ResizeDiagonalDown);
        const Rect start = browser.panel().bounds();
        const Point grip = browser.resizeGrip().sceneBounds().center();
        KEEL_CHECK(start.contains(browser.fromScene(grip))); // the grip is inside the panel

        scene.pointer(click(PointerKind::Down, grip, 1));
        scene.pointer(at(PointerKind::Move, {grip.x + 60.0f, grip.y + 30.0f}));
        scene.pointer(at(PointerKind::Move, {grip.x + 120.0f, grip.y + 60.0f}));
        scene.pointer(at(PointerKind::Up, {grip.x + 120.0f, grip.y + 60.0f}));
        scene.layoutIfNeeded();
        const Rect grown = browser.panel().bounds();
        std::printf("      dragged by (120, 60): %.0f x %.0f at (%.0f, %.0f) -> %.0f x %.0f at (%.0f, %.0f)\n",
                    static_cast<double>(start.width), static_cast<double>(start.height), static_cast<double>(start.x),
                    static_cast<double>(start.y), static_cast<double>(grown.width), static_cast<double>(grown.height),
                    static_cast<double>(grown.x), static_cast<double>(grown.y));
        KEEL_CHECK_NEAR(grown.width, start.width + 120.0f, 0.01f);
        KEEL_CHECK_NEAR(grown.height, start.height + 60.0f, 0.01f);
        KEEL_CHECK_NEAR(grown.x, start.x, 0.01f);
        KEEL_CHECK_NEAR(grown.y, start.y, 0.01f);
        KEEL_REQUIRE(browser.chosenSize().has_value());
        KEEL_CHECK(browser.visible());

        // Far past the editor's corner, released there, outside the panel: clamped, and still open.
        Point corner = browser.resizeGrip().sceneBounds().center();
        scene.pointer(click(PointerKind::Down, corner, 1));
        scene.pointer(at(PointerKind::Move, {corner.x + 3000.0f, corner.y + 3000.0f}));
        scene.pointer(at(PointerKind::Up, {corner.x + 3000.0f, corner.y + 3000.0f}));
        scene.layoutIfNeeded();
        const Rect widest = browser.panel().bounds();
        KEEL_CHECK_NEAR(widest.right(), 1029.0f - PresetBrowser::kMargin, 0.01f);
        KEEL_CHECK_NEAR(widest.bottom(), 600.0f - PresetBrowser::kMargin, 0.01f);
        KEEL_CHECK(browser.visible());

        // Far the other way: no smaller than the minimum, and every row still whole.
        corner = browser.resizeGrip().sceneBounds().center();
        scene.pointer(click(PointerKind::Down, corner, 1));
        scene.pointer(at(PointerKind::Move, {corner.x - 3000.0f, corner.y - 3000.0f}));
        scene.pointer(at(PointerKind::Up, {corner.x - 3000.0f, corner.y - 3000.0f}));
        scene.layoutIfNeeded();
        const Size minimum = browser.minimumPanelSize();
        const Rect smallest = browser.panel().bounds();
        std::printf("      clamped: %.0f x %.0f at the far corner, %.0f x %.0f at the minimum\n",
                    static_cast<double>(widest.width), static_cast<double>(widest.height),
                    static_cast<double>(smallest.width), static_cast<double>(smallest.height));
        KEEL_CHECK_NEAR(smallest.width, minimum.width, 0.01f);
        KEEL_CHECK_NEAR(smallest.height, minimum.height, 0.01f);
        KEEL_CHECK(squashed(browser).empty());
        KEEL_CHECK(browser.visible());

        // A press on the grip that does not move chooses nothing new.
        const std::optional<Size> before = browser.chosenSize();
        corner = browser.resizeGrip().sceneBounds().center();
        scene.pointer(click(PointerKind::Down, corner, 1));
        scene.pointer(at(PointerKind::Up, corner));
        KEEL_CHECK(browser.chosenSize().has_value() && before.has_value() &&
                   browser.chosenSize()->width == before->width && browser.chosenSize()->height == before->height);

        // A double click: the default again.
        scene.pointer(click(PointerKind::Down, corner, 2));
        scene.pointer(at(PointerKind::Up, corner));
        scene.layoutIfNeeded();
        KEEL_CHECK(!browser.chosenSize().has_value());
        KEEL_CHECK_NEAR(browser.panel().bounds().width, browser.defaultPanelSize().width, 0.01f);
        KEEL_CHECK_NEAR(browser.panel().bounds().height, browser.defaultPanelSize().height, 0.01f);

        // Chosen again, then closed and opened: the same size.
        corner = browser.resizeGrip().sceneBounds().center();
        scene.pointer(click(PointerKind::Down, corner, 1));
        scene.pointer(at(PointerKind::Move, {corner.x + 90.0f, corner.y + 40.0f}));
        scene.pointer(at(PointerKind::Up, {corner.x + 90.0f, corner.y + 40.0f}));
        scene.layoutIfNeeded();
        KEEL_REQUIRE(browser.chosenSize().has_value());
        chosen = *browser.chosenSize();
        browser.close();
        KEEL_CHECK(!browser.visible());
        editor.bar->openBrowser();
        scene.layoutIfNeeded();
        KEEL_CHECK_NEAR(browser.panel().bounds().width, chosen.width, 0.01f);
        KEEL_CHECK_NEAR(browser.panel().bounds().height, chosen.height, 0.01f);
    }
    // A new editor over the same user presets opens at it: the size is kept beside them.
    KEEL_CHECK(fs::exists(dir.path / std::string(PresetBrowser::kSizeFile)));
    SizedEditor next({1029.0f, 600.0f}, dir.path);
    KEEL_REQUIRE(next.browser != nullptr);
    KEEL_REQUIRE(next.browser->chosenSize().has_value());
    std::printf("      chosen %.0f x %.0f; the next editor opens at %.0f x %.0f\n", static_cast<double>(chosen.width),
                static_cast<double>(chosen.height), static_cast<double>(next.browser->panel().bounds().width),
                static_cast<double>(next.browser->panel().bounds().height));
    KEEL_CHECK_NEAR(next.browser->panel().bounds().width, chosen.width, 0.01f);
    KEEL_CHECK_NEAR(next.browser->panel().bounds().height, chosen.height, 0.01f);
}

KEEL_TEST(ui_preset_browser_size_pictures) {
    // COLLISION's editor at 686 x 297, drawn at 2x: the browser as it opens, and after a drag of its
    // grip. Left in the working directory as keel_ui_bind_preset_browser_opened_2x.png and
    // _resized_2x.png for a person to look at; checked here, the grip is drawn where the scene says.
    TempDir dir;
    SizedEditor editor({686.0f, 297.0f}, dir.path);
    KEEL_REQUIRE(editor.browser != nullptr);
    PresetBrowser& browser = *editor.browser;
    Scene& scene = editor.rig.scene;
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(editor.rig.nrt, options);
    KEEL_REQUIRE(renderer.ok());
    renderer.value()->setGlyphRasterizer(&editor.rig.fonts->rasterizer());
    const auto render = [&](const char* file) {
        DisplayList list;
        static_cast<void>(scene.paint(list));
        auto target = renderer.value()->createOffscreenTarget(1372, 594);
        KEEL_REQUIRE(target.ok());
        gpu::RenderParams params;
        params.scale = 2.0f;
        params.clearColor = scene.theme().color(theme::kColorBackground);
        KEEL_REQUIRE(renderer.value()->render(list, *target.value(), params).ok());
        auto pixels = renderer.value()->readback(*target.value());
        KEEL_REQUIRE(pixels.ok());
        // The grip's middle stroke crosses the grip's box on its diagonal: some pixel there is lighter
        // than the panel around it.
        const Rect g = browser.resizeGrip().sceneBounds();
        const std::uint8_t* inside = pixels.value().pixel(static_cast<std::uint32_t>((g.right() - 4.25f) * 2.0f),
                                                          static_cast<std::uint32_t>((g.bottom() - 4.25f) * 2.0f));
        const std::uint8_t* panel = pixels.value().pixel(static_cast<std::uint32_t>((g.x - 20.0f) * 2.0f),
                                                         static_cast<std::uint32_t>((g.y + 2.0f) * 2.0f));
        std::printf("      %s: grip stroke %u %u %u against the panel's %u %u %u\n", file, inside[0], inside[1], inside[2],
                    panel[0], panel[1], panel[2]);
        KEEL_CHECK(inside[0] + inside[1] + inside[2] > panel[0] + panel[1] + panel[2] + 60);
        KEEL_CHECK(image::savePng(editor.rig.nrt, file, pixels.value()).ok());
    };
    render("keel_ui_bind_preset_browser_opened_2x.png");
    // Opened, it had moved up over the bar to fit; made smaller than the room below the bar, it stays
    // where the drag left it. The first version put it back under the bar on release, a jump of 20
    // dip under the hand that had just let go - this picture showed it.
    const Rect opened = browser.panel().bounds();
    const Point corner = browser.resizeGrip().sceneBounds().center();
    scene.pointer(click(PointerKind::Down, corner, 1));
    scene.pointer(at(PointerKind::Move, {corner.x - 150.0f, corner.y - 40.0f}));
    scene.pointer(at(PointerKind::Up, {corner.x - 150.0f, corner.y - 40.0f}));
    scene.layoutIfNeeded();
    const Rect resized = browser.panel().bounds();
    std::printf("      opened at (%.0f, %.0f) %.0f x %.0f, resized at (%.0f, %.0f) %.0f x %.0f\n", static_cast<double>(opened.x),
                static_cast<double>(opened.y), static_cast<double>(opened.width), static_cast<double>(opened.height),
                static_cast<double>(resized.x), static_cast<double>(resized.y), static_cast<double>(resized.width),
                static_cast<double>(resized.height));
    KEEL_CHECK_NEAR(resized.x, opened.x, 0.01f);
    KEEL_CHECK_NEAR(resized.y, opened.y, 0.01f);
    render("keel_ui_bind_preset_browser_resized_2x.png");
    // Closed and opened again, it is placed from the bar: under it, now that it fits there.
    browser.close();
    editor.bar->openBrowser();
    scene.layoutIfNeeded();
    KEEL_CHECK(browser.panel().bounds().y >= editor.bar->sceneBounds().bottom());
}
