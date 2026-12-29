// Presets: factory and user entries, navigation, save-as and reload through an instance, rename,
// the envelope and bare-tree decoders, safe and unique file names.

#include <keel/base/file.hpp>
#include <keel/presets/library.hpp>
#include <keel/processor/testing/engine_model.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/testing/test.hpp>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

using namespace keel;
using keel::processor::testing::GainModel;

namespace {

namespace fs = std::filesystem;

struct TempDir {
    fs::path path;
    TempDir() {
        std::error_code ec;
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path(ec) / ("keel-presets-test-" + std::to_string(stamp));
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    [[nodiscard]] std::string string() const { return path.string(); }
};

struct Rig {
    base::NonRealtime nrt;
    processor::HostLink link;
    processor::testing::Host host;
    std::uint32_t gain;
    std::uint32_t mute;

    Rig() : host(nrt, processor::Instance::create<GainModel>(nrt, link)) {
        static_cast<void>(host.configure(48000.0, 256));
        gain = host.instance().parameters().indexOf(GainModel::kGainId).value_or(0);
        mute = host.instance().parameters().indexOf(GainModel::kMuteId).value_or(1);
    }
    [[nodiscard]] processor::Instance& instance() noexcept { return host.instance(); }
    [[nodiscard]] float gainValue() const noexcept { return host.instance().values().get(gain); }
    /// An edit the way an editor makes it: through the bridge, which marks the state modified.
    void setGain(float plain) { host.instance().bridge().set(gain, plain); }
};

/// Two factory presets encoded from an instance: gain 0.5 and gain 1.5 (strings with static storage).
std::span<const presets::FactoryPreset> factory(Rig& rig) {
    static std::vector<std::string> texts;
    static std::vector<presets::FactoryPreset> table;
    if (table.empty()) {
        rig.setGain(0.5f);
        texts.push_back(presets::encode(rig.instance(), presets::metadataFor(rig.instance(), "Half", "Keel", "gain 0.5")));
        rig.setGain(1.5f);
        texts.push_back(presets::encode(rig.instance(), presets::metadataFor(rig.instance(), "Loud")));
        rig.setGain(1.0f);
        rig.instance().bridge().markClean();
        table.push_back(presets::factoryPreset("Half.keelpreset", reinterpret_cast<const unsigned char*>(texts[0].data()),
                                               texts[0].size(), "Basics"));
        table.push_back(presets::factoryPreset("presets/Loud.keelpreset",
                                               reinterpret_cast<const unsigned char*>(texts[1].data()), texts[1].size()));
    }
    return table;
}

} // namespace

KEEL_TEST(presets_lists_factory_and_user_entries_and_navigates) {
    Rig rig;
    TempDir dir;
    const std::span<const presets::FactoryPreset> table = factory(rig);
    KEEL_REQUIRE_EQ(table.size(), std::size_t{2});
    KEEL_CHECK(table[0].name == "Half");
    KEEL_CHECK(table[1].name == "Loud"); // the directory and the extension are stripped

    presets::Library library(rig.nrt, rig.instance(), presets::Library::Config{table, dir.string(), true});
    KEEL_REQUIRE_EQ(library.size(), std::size_t{2});
    KEEL_CHECK(library.entries()[0].origin == presets::Origin::Factory);
    KEEL_CHECK(library.entries()[0].category == "Basics");
    KEEL_CHECK_FALSE(library.current().has_value());
    KEEL_CHECK(library.userDirectory() == dir.string());

    int changes = 0;
    library.setOnChange([&] { ++changes; });
    KEEL_CHECK(library.next().ok()); // no current: the first
    KEEL_REQUIRE(library.current().has_value());
    KEEL_CHECK_EQ(*library.current(), std::size_t{0});
    KEEL_CHECK_NEAR(rig.gainValue(), 0.5f, 1e-6f);
    KEEL_CHECK_FALSE(library.modified());
    KEEL_CHECK(library.next().ok());
    KEEL_CHECK_EQ(*library.current(), std::size_t{1});
    KEEL_CHECK_NEAR(rig.gainValue(), 1.5f, 1e-6f);
    KEEL_CHECK(library.next().ok()); // wraps
    KEEL_CHECK_EQ(*library.current(), std::size_t{0});
    KEEL_CHECK(library.previous().ok());
    KEEL_CHECK_EQ(*library.current(), std::size_t{1});
    KEEL_CHECK_EQ(changes, 4);

    rig.setGain(0.25f);
    KEEL_CHECK(library.modified());
    KEEL_CHECK_FALSE(library.load(7).ok());
    KEEL_CHECK_FALSE(library.remove(0).ok()); // factory presets are not files
}

KEEL_TEST(presets_save_as_writes_files_that_load_back_and_rescan_finds_new_ones) {
    Rig rig;
    TempDir dir;
    presets::Library library(rig.nrt, rig.instance(), presets::Library::Config{factory(rig), dir.string(), true});

    rig.setGain(0.75f);
    KEEL_CHECK(library.modified());
    const base::Result<std::size_t> saved = library.saveAs("My Sound", "Me", "a test");
    KEEL_REQUIRE(saved.ok());
    KEEL_CHECK_EQ(saved.value(), std::size_t{2});
    KEEL_CHECK_EQ(library.size(), std::size_t{3});
    KEEL_CHECK(library.entries()[2].origin == presets::Origin::User);
    KEEL_CHECK(library.entries()[2].name == "My Sound");
    KEEL_CHECK(library.currentEntry() != nullptr && library.currentEntry()->name == "My Sound");
    KEEL_CHECK_FALSE(library.modified());
    std::error_code ec;
    KEEL_CHECK(fs::exists(dir.path / "My Sound.keelpreset", ec));

    // The file is a keel-preset envelope with the metadata and the state.
    const base::Result<std::vector<std::byte>> bytes = base::readFile(rig.nrt, (dir.path / "My Sound.keelpreset").string().c_str());
    KEEL_REQUIRE(bytes.ok());
    const base::Result<presets::Decoded> decoded = presets::decode(bytes.value());
    KEEL_REQUIRE(decoded.ok());
    KEEL_CHECK(decoded.value().meta.name == "My Sound");
    KEEL_CHECK(decoded.value().meta.author == "Me");
    KEEL_CHECK(decoded.value().meta.productId == std::string(GainModel::spec().id));
    KEEL_CHECK(decoded.value().modules.findChild("parameters") != nullptr);

    // Edit, save over it, edit again, reload: the saved value comes back.
    rig.setGain(0.8f);
    KEEL_REQUIRE(library.save().ok());
    KEEL_CHECK_EQ(library.size(), std::size_t{3}); // overwritten, not duplicated
    rig.setGain(0.1f);
    KEEL_CHECK(library.load(2).ok());
    KEEL_CHECK_NEAR(rig.gainValue(), 0.8f, 1e-6f);

    // Saving over a factory preset makes a copy.
    KEEL_CHECK(library.load(0).ok());
    rig.setGain(0.6f);
    const base::Result<std::size_t> copy = library.save();
    KEEL_REQUIRE(copy.ok());
    KEEL_CHECK(library.entries()[copy.value()].name == "Half copy");
    KEEL_CHECK_EQ(library.size(), std::size_t{4});

    // A file that appears from outside shows up on rescan, sorted by name.
    rig.setGain(0.3f);
    const std::string text = presets::encode(rig.instance(), presets::metadataFor(rig.instance(), "Aaa"));
    KEEL_REQUIRE(base::writeFile(rig.nrt, (dir.path / "Aaa.keelpreset").string().c_str(),
                                 std::as_bytes(std::span<const char>(text.data(), text.size()))).ok());
    KEEL_CHECK(library.rescan().ok());
    KEEL_CHECK_EQ(library.size(), std::size_t{5});
    KEEL_CHECK(library.entries()[2].name == "Aaa");
    KEEL_CHECK(library.currentEntry() != nullptr && library.currentEntry()->name == "Half copy"); // kept by identity

    // Removing a user preset deletes its file; the current entry goes away with it.
    const std::size_t copyIndex = *library.current();
    KEEL_CHECK(library.remove(copyIndex).ok());
    KEEL_CHECK_EQ(library.size(), std::size_t{4});
    KEEL_CHECK_FALSE(library.current().has_value());
    KEEL_CHECK_FALSE(fs::exists(dir.path / "Half copy.keelpreset", ec));
}

KEEL_TEST(presets_rename_moves_the_file_and_keeps_the_state) {
    Rig rig;
    TempDir dir;
    presets::Library library(rig.nrt, rig.instance(), presets::Library::Config{factory(rig), dir.string(), true});
    rig.setGain(0.65f);
    KEEL_REQUIRE(library.saveAs("Old Name", "Me", "kept").ok());
    KEEL_REQUIRE(library.saveAs("Taken").ok());
    KEEL_REQUIRE(library.load(2).ok()); // "Old Name" sorts before "Taken"
    int changes = 0;
    library.setOnChange([&] { ++changes; });
    const base::Result<std::size_t> renamed = library.rename(2, "New: Name");
    KEEL_REQUIRE(renamed.ok());
    std::error_code ec;
    KEEL_CHECK(fs::exists(dir.path / "New_ Name.keelpreset", ec)); // a safe file name
    KEEL_CHECK_FALSE(fs::exists(dir.path / "Old Name.keelpreset", ec));
    KEEL_CHECK(library.entries()[renamed.value()].name == "New_ Name");
    KEEL_CHECK(library.current() == std::optional<std::size_t>{renamed.value()}); // it stays current
    KEEL_CHECK(changes >= 1);

    // The envelope carries the new name with the old author, description and state.
    const base::Result<std::vector<std::byte>> bytes =
        base::readFile(rig.nrt, (dir.path / "New_ Name.keelpreset").string().c_str());
    KEEL_REQUIRE(bytes.ok());
    const base::Result<presets::Decoded> decoded = presets::decode(bytes.value());
    KEEL_REQUIRE(decoded.ok());
    KEEL_CHECK(decoded.value().meta.name == "New: Name");
    KEEL_CHECK(decoded.value().meta.author == "Me");
    KEEL_CHECK(decoded.value().meta.description == "kept");
    rig.setGain(0.1f);
    KEEL_CHECK(library.load(renamed.value()).ok());
    KEEL_CHECK_NEAR(rig.gainValue(), 0.65f, 1e-6f);

    // A taken name gets a number; factory presets and bad indices are refused; the same name is a
    // rewrite in place.
    const base::Result<std::size_t> taken = library.rename(renamed.value(), "Taken");
    KEEL_REQUIRE(taken.ok());
    KEEL_CHECK(library.entries()[taken.value()].name == "Taken 2");
    KEEL_CHECK_FALSE(library.rename(0, "Nope").ok());
    KEEL_CHECK_FALSE(library.rename(99, "Nope").ok());
    const base::Result<std::size_t> same = library.rename(taken.value(), "Taken 2");
    KEEL_REQUIRE(same.ok());
    KEEL_CHECK_EQ(same.value(), taken.value());
    KEEL_CHECK_EQ(library.size(), std::size_t{4});
}

KEEL_TEST(presets_retag_rewrites_the_tags_in_place_and_keeps_the_state) {
    Rig rig;
    TempDir dir;
    presets::Library library(rig.nrt, rig.instance(), presets::Library::Config{factory(rig), dir.string(), true});
    rig.setGain(0.35f);
    const std::vector<std::string> padTags = {"Pads", "Warm"};
    const base::Result<std::size_t> saved = library.saveAs("Warm Pad", "Me", "kept", padTags);
    KEEL_REQUIRE(saved.ok());
    KEEL_CHECK(library.entries()[saved.value()].category == "Pads");
    int changes = 0;
    library.setOnChange([&] { ++changes; });
    // The tags change, the category with them; the name, the file, the author, the description and
    // the state stay; the entry stays current and the library reports the change.
    const std::vector<std::string> leadTags = {"Leads", "Bright", "Warm"};
    const base::Result<std::size_t> retagged = library.retag(saved.value(), leadTags);
    KEEL_REQUIRE(retagged.ok());
    KEEL_CHECK_EQ(retagged.value(), saved.value());
    const presets::Entry& entry = library.entries()[retagged.value()];
    KEEL_CHECK(entry.name == "Warm Pad");
    KEEL_CHECK(entry.category == "Leads");
    KEEL_REQUIRE_EQ(entry.tags.size(), std::size_t{3});
    KEEL_CHECK(entry.tags[2] == "Warm");
    KEEL_CHECK(entry.author == "Me");
    KEEL_CHECK(library.current() == std::optional<std::size_t>{retagged.value()});
    KEEL_CHECK(changes >= 1);
    std::error_code ec;
    KEEL_CHECK(fs::exists(dir.path / "Warm Pad.keelpreset", ec));
    const std::vector<std::string> categories = library.categories();
    bool leads = false;
    bool pads = false;
    for (const std::string& c : categories) {
        leads = leads || c == "Leads";
        pads = pads || c == "Pads";
    }
    KEEL_CHECK(leads);
    KEEL_CHECK_FALSE(pads);
    // The envelope on disk carries the new tags with the old name, author, description and state.
    const base::Result<std::vector<std::byte>> bytes = base::readFile(rig.nrt, (dir.path / "Warm Pad.keelpreset").string().c_str());
    KEEL_REQUIRE(bytes.ok());
    const base::Result<presets::Decoded> decoded = presets::decode(bytes.value());
    KEEL_REQUIRE(decoded.ok());
    KEEL_CHECK(decoded.value().meta.name == "Warm Pad");
    KEEL_CHECK(decoded.value().meta.description == "kept");
    KEEL_REQUIRE_EQ(decoded.value().meta.tags.size(), std::size_t{3});
    KEEL_CHECK(decoded.value().meta.tags[0] == "Leads");
    rig.setGain(0.9f);
    KEEL_CHECK(library.load(retagged.value()).ok());
    KEEL_CHECK_NEAR(rig.gainValue(), 0.35f, 1e-6f);
    // A fresh library over the directory reads the same tags; no tags means no category; factory
    // presets and bad indices are refused.
    presets::Library again(rig.nrt, rig.instance(), presets::Library::Config{factory(rig), dir.string(), true});
    KEEL_REQUIRE_EQ(again.size(), std::size_t{3});
    KEEL_CHECK(again.entries()[2].category == "Leads");
    KEEL_CHECK(again.retag(2, {}).ok());
    KEEL_CHECK(again.entries()[2].category.empty());
    KEEL_CHECK(again.entries()[2].tags.empty());
    KEEL_CHECK_FALSE(again.retag(0, padTags).ok());
    KEEL_CHECK_FALSE(again.retag(99, padTags).ok());
}

KEEL_TEST(presets_decode_accepts_envelopes_and_bare_trees_and_rejects_garbage) {
    Rig rig;
    rig.setGain(1.25f);
    const std::vector<std::byte> bare = rig.instance().saveBytes(processor::StateContext::Preset);
    const base::Result<presets::Decoded> fromBare = presets::decode(bare);
    KEEL_REQUIRE(fromBare.ok());
    KEEL_CHECK(fromBare.value().meta.name.empty());
    KEEL_CHECK(fromBare.value().modules.findChild("parameters") != nullptr);

    const std::string envelope = presets::encode(rig.instance(), presets::metadataFor(rig.instance(), "Named"));
    const auto bytes = std::as_bytes(std::span<const char>(envelope.data(), envelope.size()));
    rig.setGain(0.2f);
    KEEL_REQUIRE(presets::loadBytes(rig.instance(), bytes).ok());
    KEEL_CHECK_NEAR(rig.gainValue(), 1.25f, 1e-6f);
    KEEL_CHECK_FALSE(rig.instance().bridge().dirty());

    const char garbage[] = "not a preset";
    KEEL_CHECK_FALSE(presets::decode(std::as_bytes(std::span<const char>(garbage, sizeof(garbage) - 1))).ok());
    KEEL_CHECK_FALSE(presets::decode({}).ok());
    KEEL_CHECK_FALSE(presets::loadFile(rig.nrt, rig.instance(), "no/such/preset.keelpreset").ok());

    // A newer envelope version is refused rather than misread.
    const std::string newer = "{\"format\": \"keel-preset\", \"formatVersion\": 999, \"meta\": {}, \"modules\": {}}";
    KEEL_CHECK_FALSE(presets::decode(std::as_bytes(std::span<const char>(newer.data(), newer.size()))).ok());
}

KEEL_TEST(presets_a_preset_plays_on_the_engine_version_it_was_kept_on) {
    // A preset is saved work, so it carries its engine version as a project does (ADR-0054): a sound
    // kept on the old engine still plays on it in an instance that started on the new one.
    using keel::processor::testing::EngineModel;
    base::NonRealtime nrt;
    processor::HostLink link;
    processor::testing::Host kept(nrt, processor::Instance::create<EngineModel>(nrt, link));
    KEEL_REQUIRE(kept.instance().changeEngine(1).ok());
    const std::string onOne = presets::encode(kept.instance(), presets::metadataFor(kept.instance(), "Old"));
    KEEL_REQUIRE(kept.instance().changeEngine(2).ok());
    const std::string onTwo = presets::encode(kept.instance(), presets::metadataFor(kept.instance(), "New"));

    processor::testing::Host fresh(nrt, processor::Instance::create<EngineModel>(nrt, link));
    KEEL_CHECK_EQ(fresh.instance().engine(), 2u);
    KEEL_REQUIRE(presets::loadBytes(fresh.instance(), std::as_bytes(std::span<const char>(onOne.data(), onOne.size()))).ok());
    KEEL_CHECK_EQ(fresh.instance().engine(), 1u);
    KEEL_REQUIRE(presets::loadBytes(fresh.instance(), std::as_bytes(std::span<const char>(onTwo.data(), onTwo.size()))).ok());
    KEEL_CHECK_EQ(fresh.instance().engine(), 2u);
}

KEEL_TEST(presets_refuse_an_envelope_written_by_another_product) {
    Rig rig;
    // An envelope with everything right about it except whose it is. Products share the preset
    // format, so a file from another one parses; nothing about it says it belongs here.
    rig.setGain(1.75f);
    state::PresetMetadata foreign = presets::metadataFor(rig.instance(), "Somebody Else's");
    KEEL_REQUIRE(foreign.productId == std::string(GainModel::spec().id));
    foreign.productId = "com.example.other-synth";
    const std::string text = presets::encode(rig.instance(), foreign);
    const auto bytes = std::as_bytes(std::span<const char>(text.data(), text.size()));

    // The patch the user has open, saved and not since modified.
    rig.setGain(0.4f);
    rig.instance().bridge().markClean();

    const base::Status refused = presets::loadBytes(rig.instance(), bytes);
    KEEL_CHECK_FALSE(refused.ok());
    KEEL_CHECK(refused.error().is(base::BaseError::InvalidArgument));
    // Nothing was applied. Without the check the load would have found none of the other product's
    // keys, reset the patch to its defaults, reported success and marked it clean, and the next
    // save would have written the result over the user's file.
    KEEL_CHECK_NEAR(rig.gainValue(), 0.4f, 1e-6f);
    KEEL_CHECK_FALSE(rig.instance().bridge().dirty());

    // The same bytes under this product's own id load as they always did.
    state::PresetMetadata mine = foreign;
    mine.productId = std::string(GainModel::spec().id);
    const std::string ours = presets::encode(rig.instance(), mine);
    KEEL_REQUIRE(presets::loadBytes(rig.instance(), std::as_bytes(std::span<const char>(ours.data(), ours.size()))).ok());
    KEEL_CHECK_NEAR(rig.gainValue(), 0.4f, 1e-6f); // encoded from the current patch

    // A file that claims no product at all is still taken: a bare tree, and an envelope written
    // before the id was recorded, both name nobody.
    rig.setGain(1.25f);
    const std::vector<std::byte> bare = rig.instance().saveBytes(processor::StateContext::Preset);
    rig.setGain(0.6f);
    KEEL_REQUIRE(presets::loadBytes(rig.instance(), bare).ok());
    KEEL_CHECK_NEAR(rig.gainValue(), 1.25f, 1e-6f);

    state::PresetMetadata anonymous = presets::metadataFor(rig.instance(), "No Product");
    anonymous.productId.clear();
    const std::string old = presets::encode(rig.instance(), anonymous);
    rig.setGain(0.8f);
    KEEL_REQUIRE(presets::loadBytes(rig.instance(), std::as_bytes(std::span<const char>(old.data(), old.size()))).ok());
    KEEL_CHECK_NEAR(rig.gainValue(), 1.25f, 1e-6f);

    // And the refusal is the same through a file, which is the path a browser takes.
    TempDir dir;
    const std::string path = (dir.path / "foreign.keelpreset").string();
    KEEL_REQUIRE(base::writeFile(rig.nrt, path.c_str(), std::as_bytes(std::span<const char>(text.data(), text.size()))).ok());
    const base::Status fromFile = presets::loadFile(rig.nrt, rig.instance(), path.c_str());
    KEEL_CHECK_FALSE(fromFile.ok());
    KEEL_CHECK(fromFile.error().is(base::BaseError::InvalidArgument));
    KEEL_CHECK_NEAR(rig.gainValue(), 1.25f, 1e-6f);
}

KEEL_TEST(presets_factory_tables_are_looked_up_by_name_and_models_advertise_them) {
    Rig rig;
    const std::span<const presets::FactoryPreset> table = factory(rig);
    KEEL_CHECK(presets::findFactoryPreset(table, "Loud") == &table[1]);
    KEEL_CHECK(presets::findFactoryPreset(table, "loud") == nullptr);
    KEEL_CHECK(presets::findFactoryPreset({}, "Half") == nullptr);
    static_assert(!presets::PresetProvidingModel<GainModel>); // the test model ships no presets
    KEEL_CHECK(presets::factoryPresetsOf<GainModel>() == nullptr);
}

KEEL_TEST(presets_file_names_are_safe_and_unique) {
    KEEL_CHECK(presets::safeFileName("a/b:c*?") == "a_b_c__");
    KEEL_CHECK(presets::safeFileName("  spaced  ") == "spaced");
    KEEL_CHECK(presets::safeFileName("...") == "Preset");
    KEEL_CHECK(presets::safeFileName("") == "Preset");
    KEEL_CHECK(presets::defaultUserDirectory("Acme Audio", "Tape/Delay").empty() == presets::userDataDirectory().empty());

    Rig rig;
    TempDir dir;
    presets::Library library(rig.nrt, rig.instance(), presets::Library::Config{{}, dir.string(), true});
    KEEL_REQUIRE(library.saveAs("Lead: bright").ok());
    KEEL_REQUIRE(library.load(0).ok());
    rig.setGain(0.4f);
    KEEL_REQUIRE(library.saveAs("Lead: bright").ok()); // the current file is overwritten, no copy
    KEEL_CHECK_EQ(library.size(), std::size_t{1});
    library = presets::Library(rig.nrt, rig.instance(), presets::Library::Config{{}, dir.string(), true});
    KEEL_REQUIRE(library.saveAs("Lead: bright").ok()); // no current entry: a numbered copy
    KEEL_CHECK_EQ(library.size(), std::size_t{2});
    KEEL_CHECK(library.entries()[1].name == "Lead_ bright 2");
    std::error_code ec;
    KEEL_CHECK(fs::exists(dir.path / "Lead_ bright.keelpreset", ec));
    KEEL_CHECK(fs::exists(dir.path / "Lead_ bright 2.keelpreset", ec));

    // Save As another name from a numbered preset, while that name is taken: a new file, never the current one
    // (the review of 2026-11-12, host F7). The library holds "Lead_ bright" and "Lead_ bright 2"; load the
    // second, change it, Save As "Lead: bright".
    const auto readText = [&](const fs::path& file) {
        auto bytes = keel::base::readFile(rig.nrt, file.string().c_str());
        return bytes.ok() ? std::string(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()) : std::string();
    };
    const std::string second = readText(dir.path / "Lead_ bright 2.keelpreset");
    KEEL_REQUIRE(!second.empty());
    KEEL_REQUIRE(library.load(1).ok());
    rig.setGain(0.9f);
    KEEL_REQUIRE(library.saveAs("Lead: bright").ok());
    KEEL_CHECK_EQ(library.size(), std::size_t{3});
    KEEL_CHECK(fs::exists(dir.path / "Lead_ bright 3.keelpreset", ec));
    KEEL_CHECK(readText(dir.path / "Lead_ bright 2.keelpreset") == second);
}

// A user can put a preset in the folder from Explorer under any name, and a host sets the process's ANSI
// code page, not the plug-in. Found 2026-09-24: built as Keel builds (no exceptions), std::filesystem's
// narrow conversion of a name that code page cannot hold ends the process (0xC0000409), and the library
// made that conversion for every file it listed. Names and directories are UTF-8 in the library, as in
// the rest of Keel (ui/core/files.hpp): 音 is outside every Western code page, é inside 1252.
KEEL_TEST(presets_a_user_preset_named_outside_the_code_page_is_listed_and_loads) {
    Rig rig;
    TempDir dir;
    rig.setGain(0.35f);
    const std::string text = presets::encode(rig.instance(), presets::metadataFor(rig.instance(), "Sound"));
    rig.setGain(1.0f);
    {
        // Written through the wide name, as Explorer would, not through the code under test.
        std::ofstream out(dir.path / fs::path(u8"音 été.keelpreset"), std::ios::binary);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    presets::Library library(rig.nrt, rig.instance(), presets::Library::Config{{}, dir.string(), true});
    KEEL_REQUIRE_EQ(library.size(), std::size_t{1});
    KEEL_CHECK(library.entries()[0].name == "\xE9\x9F\xB3 \xC3\xA9t\xC3\xA9"); // "音 été" in UTF-8
    KEEL_CHECK(library.load(0).ok());
    KEEL_CHECK_NEAR(rig.gainValue(), 0.35f, 1e-6f);
}

// The directory a product passes is UTF-8 too, so a user name with an accent in it names the folder it
// says, not its code-page misreading ("PrÃ©sets" from the UTF-8 bytes of "Présets").
KEEL_TEST(presets_a_user_directory_with_a_non_ascii_name_is_the_one_written) {
    Rig rig;
    TempDir dir;
    const fs::path folder = dir.path / fs::path(u8"Présets 音");
    const std::u8string utf8 = folder.u8string();
    const std::string directory(reinterpret_cast<const char*>(utf8.data()), utf8.size());
    presets::Library library(rig.nrt, rig.instance(), presets::Library::Config{{}, directory, true});
    rig.setGain(0.6f);
    KEEL_REQUIRE(library.saveAs("Mine").ok());
    std::error_code ec;
    KEEL_CHECK(fs::exists(folder / "Mine.keelpreset", ec));
    KEEL_CHECK(library.userDirectory() == directory);
    library = presets::Library(rig.nrt, rig.instance(), presets::Library::Config{{}, directory, true});
    KEEL_REQUIRE_EQ(library.size(), std::size_t{1});
    KEEL_CHECK(library.load(0).ok());
    KEEL_CHECK_NEAR(rig.gainValue(), 0.6f, 1e-6f);
}

KEEL_TEST(presets_tags_name_categories_and_filters_match_them) {
    // Categories are tags: the first tag that is not an origin word names the category, the author
    // travels with the file, categories() lists the distinct ones, matches() searches words over
    // name, category, tags and author and filters by category, and save() keeps a file's metadata.
    Rig rig;
    TempDir dir;
    presets::Library library(rig.nrt, rig.instance(), presets::Library::Config{factory(rig), dir.string(), true});
    KEEL_REQUIRE_EQ(library.size(), std::size_t{2});
    KEEL_CHECK(library.entries()[0].category == "Basics"); // the table's category: these envelopes carry no tags
    KEEL_CHECK(library.entries()[0].tags.empty());

    const std::vector<std::string> padTags{"User", "Pad", "Warm"};
    rig.setGain(0.3f);
    const base::Result<std::size_t> pad = library.saveAs("Soft Pad", "Ada", "a pad", padTags);
    KEEL_REQUIRE(pad.ok());
    KEEL_CHECK(library.entries()[pad.value()].category == "Pad");
    KEEL_CHECK(library.entries()[pad.value()].author == "Ada");
    KEEL_CHECK_EQ(library.entries()[pad.value()].tags.size(), std::size_t{3});
    const std::vector<std::string> leadTags{"Lead"};
    KEEL_REQUIRE(library.saveAs("Bright Lead", "Ada", {}, leadTags).ok());
    KEEL_REQUIRE(library.saveAs("Plain").ok()); // no tags: no category

    const std::vector<std::string> categories = library.categories();
    KEEL_REQUIRE_EQ(categories.size(), std::size_t{3});
    KEEL_CHECK(categories[0] == "Basics");
    KEEL_CHECK(categories[1] == "Lead");
    KEEL_CHECK(categories[2] == "Pad");

    // A rescan reads the files again (unchanged ones from the cache) and keeps the current entry.
    KEEL_CHECK(library.rescan().ok());
    KEEL_REQUIRE(library.current().has_value());
    KEEL_CHECK(library.entries()[*library.current()].name == "Plain");
    const auto find = [&library](std::string_view name) -> const presets::Entry* {
        for (const presets::Entry& e : library.entries()) {
            if (e.name == name) {
                return &e;
            }
        }
        return nullptr;
    };
    const presets::Entry* soft = find("Soft Pad");
    KEEL_REQUIRE(soft != nullptr);
    KEEL_CHECK(soft->category == "Pad");
    KEEL_CHECK(presets::matches(*soft, "soft"));
    KEEL_CHECK(presets::matches(*soft, "WARM pad")); // every word, anywhere
    KEEL_CHECK(presets::matches(*soft, "ada"));      // the author
    KEEL_CHECK_FALSE(presets::matches(*soft, "lead"));
    KEEL_CHECK(presets::matches(*soft, "", "pad"));  // the category, case-insensitively
    KEEL_CHECK(presets::matches(*soft, "", "Warm")); // any tag
    KEEL_CHECK_FALSE(presets::matches(*soft, "", "Lead"));
    KEEL_CHECK(presets::matches(*soft, "soft", "Pad"));
    KEEL_CHECK_FALSE(presets::matches(*soft, "soft", "Lead"));
    KEEL_CHECK(presets::matches(library.entries()[0], "half", "Basics"));
    KEEL_CHECK_FALSE(presets::matches(library.entries()[0], "half", "Pad"));

    // save() over a user preset keeps its author, description and tags.
    std::size_t softIndex = 0;
    for (std::size_t i = 0; i < library.size(); ++i) {
        if (library.entries()[i].name == "Soft Pad") {
            softIndex = i;
        }
    }
    KEEL_REQUIRE(library.load(softIndex).ok());
    rig.setGain(0.9f);
    KEEL_REQUIRE(library.save().ok());
    soft = find("Soft Pad");
    KEEL_REQUIRE(soft != nullptr);
    KEEL_CHECK_EQ(soft->tags.size(), std::size_t{3});
    KEEL_CHECK(soft->author == "Ada");
    // A factory copy carries the factory category as a tag.
    KEEL_REQUIRE(library.load(0).ok());
    const base::Result<std::size_t> copy = library.save();
    KEEL_REQUIRE(copy.ok());
    KEEL_CHECK(library.entries()[copy.value()].name == "Half copy");
    KEEL_CHECK(library.entries()[copy.value()].category == "Basics");
    KEEL_CHECK(presets::categoryOf(std::vector<std::string>{"Factory", "Keys"}) == "Keys");
    KEEL_CHECK(presets::categoryOf({}, "Factory").empty());
    KEEL_CHECK(presets::categoryOf({}, "Basics") == "Basics");
}

namespace {

/// A bool as printf prints it.
[[nodiscard]] int flag(bool value) noexcept {
    return value ? 1 : 0;
}

} // namespace

// The library remembers the state the current preset had when it last loaded or saved it, and
// matchesCurrent() compares the sound with it, whoever has changed what since (docs/PRESETS.md §4). KEEP
// asks it before it calls a favourite kept already. Until 2026-10-05 KEEP asked modified(), the dirty flag
// that only a person's edits set, and a favourite the host's automation had moved was never kept
// (LODESTONE, 2026-10-03). The host's values come here through setFromHost, the path an adapter takes
// outside the pipeline; ui/bind's preset_bar_keep_test drives them through testing::Host's audio thread.
KEEL_TEST(presets_the_library_compares_the_sound_with_the_preset_it_loaded_or_saved) {
    Rig rig;
    TempDir dir;
    presets::Library library(rig.nrt, rig.instance(),
                             presets::Library::Config{factory(rig), dir.string(), true});
    processor::ControlBridge& bridge = rig.instance().bridge();
    const bool before = library.matchesCurrent(); // nothing current, nothing to compare with
    KEEL_REQUIRE(library.load(0).ok());           // "Half": gain 0.5
    const bool loaded = library.matchesCurrent();

    // A value the host sets changes the sound, and it is no person's edit.
    bridge.setFromHost(rig.gain, 0.9f);
    const bool hostMoved = library.matchesCurrent();
    const bool hostModified = library.modified();
    bridge.setFromHost(rig.gain, 0.5f);
    const bool hostBack = library.matchesCurrent();
    // The bypass is not in a preset; the mute is.
    bridge.setFromHost(rig.instance().bypassParameter(), 1.0f);
    const bool bypassed = library.matchesCurrent();
    bridge.setFromHost(rig.mute, 1.0f);
    const bool muted = library.matchesCurrent();
    bridge.setFromHost(rig.mute, 0.0f);
    // A person's edit, and the same edit taken back.
    rig.setGain(0.7f);
    const bool edited = library.matchesCurrent();
    rig.setGain(0.5f);
    const bool editedBack = library.matchesCurrent();
    std::printf("    matches: before a load %d, loaded %d, host at 0.9 %d (modified %d), host back at 0.5 "
                "%d, bypassed %d, "
                "muted %d, edited to 0.7 %d, edited back %d (modified %d)\n",
                flag(before), flag(loaded), flag(hostMoved), flag(hostModified), flag(hostBack),
                flag(bypassed), flag(muted), flag(edited), flag(editedBack), flag(library.modified()));
    KEEL_CHECK_FALSE(before);
    KEEL_CHECK(loaded);
    KEEL_CHECK_FALSE(hostMoved);
    KEEL_CHECK_FALSE(hostModified); // modified() stays a person's edits
    KEEL_CHECK(hostBack);
    KEEL_CHECK(bypassed);
    KEEL_CHECK_FALSE(muted);
    KEEL_CHECK_FALSE(edited);
    KEEL_CHECK(editedBack);
    KEEL_CHECK(library.modified()); // the flag stays up until a save or a load

    // What a save wrote is the preset's; a rename and a retag keep it the preset's.
    rig.setGain(1.25f);
    const base::Result<std::size_t> mine = library.saveAs("Mine");
    KEEL_REQUIRE(mine.ok());
    KEEL_CHECK(library.matchesCurrent());
    KEEL_CHECK_FALSE(library.modified());
    const base::Result<std::size_t> renamed = library.rename(mine.value(), "Mine Too");
    KEEL_REQUIRE(renamed.ok());
    KEEL_CHECK(library.matchesCurrent());
    const std::vector<std::string> favourites{"Favourites"};
    const base::Result<std::size_t> retagged = library.retag(renamed.value(), favourites);
    KEEL_REQUIRE(retagged.ok());
    KEEL_CHECK(library.matchesCurrent());

    // GainModel counts the blocks it plays into every state it saves, a preset's included, so a block is
    // a change of what a preset of it holds. docs/PRESETS.md §1 asks a product to keep such state out of a
    // preset, and KEEP's "kept already" rests on that.
    KEEL_REQUIRE(rig.host.process(64, 0) == processor::ProcessStatus::Continue);
    const bool played = library.matchesCurrent();
    KEEL_REQUIRE(library.load(retagged.value()).ok());
    const bool reloaded = library.matchesCurrent();
    // A deleted current preset leaves nothing to compare with.
    KEEL_REQUIRE(library.remove(retagged.value()).ok());
    std::printf("    after a block %d, reloaded %d, the current preset deleted %d (current %d)\n",
                flag(played), flag(reloaded), flag(library.matchesCurrent()),
                flag(library.current().has_value()));
    KEEL_CHECK_FALSE(played);
    KEEL_CHECK(reloaded);
    KEEL_CHECK_FALSE(library.current().has_value());
    KEEL_CHECK_FALSE(library.matchesCurrent());
}

// What a save is compared with afterwards is what its file holds: the state is saved once for both, so a
// value the host moves while the file is being written reads as a change rather than as the preset.
KEEL_TEST(presets_a_value_that_lands_while_a_preset_is_written_is_not_taken_for_the_preset) {
    Rig rig;
    TempDir dir;
    presets::Library library(rig.nrt, rig.instance(), presets::Library::Config{{}, dir.string(), true});
    rig.setGain(0.4f);
    // The write rescans the directory and announces it before the save returns: the host's value lands
    // there, after the state was saved for the file and before the save is over.
    bool landed = false;
    library.setOnChange([&] {
        if (!landed) {
            landed = true;
            rig.instance().bridge().setFromHost(rig.gain, 0.6f);
        }
    });
    const base::Result<std::size_t> written = library.saveAs("Written");
    library.setOnChange({});
    KEEL_REQUIRE(written.ok());
    double inFile = -1.0;
    if (const base::Result<std::vector<std::byte>> bytes =
            base::readFile(rig.nrt, (dir.path / "Written.keelpreset").string().c_str());
        bytes.ok()) {
        if (const base::Result<presets::Decoded> decoded = presets::decode(bytes.value()); decoded.ok()) {
            if (const state::Tree* parameters = decoded.value().modules.findChild("parameters")) {
                inFile = parameters->get<double>("gain.gain", -1.0);
            }
        }
    }
    const bool matches = library.matchesCurrent();
    std::printf(
        "    the host's value landed during the write: %d; the file holds gain %.3f, the instance %.3f; "
        "matches %d\n",
        flag(landed), inFile, static_cast<double>(rig.gainValue()), flag(matches));
    KEEL_CHECK(landed);
    KEEL_CHECK_NEAR(inFile, 0.4, 1e-6);
    KEEL_CHECK_NEAR(rig.gainValue(), 0.6f, 1e-6f);
    KEEL_CHECK_FALSE(matches);
}

// A product that replaces the sound with one that is no preset's says so with detach(), as High Wired
// Nerves' GENERATE does (its IMPROVEMENT_PLAN item 12). Without it Save, after a KEEP and a GENERATE,
// wrote the generated sound over the favourite KEEP had made.
KEEL_TEST(presets_detach_forgets_the_current_preset_so_save_writes_a_new_one) {
    Rig rig;
    TempDir dir;
    presets::Library library(rig.nrt, rig.instance(), presets::Library::Config{{}, dir.string(), true});
    rig.setGain(0.3f);
    const std::vector<std::string> favourites{"Favourites"};
    const base::Result<std::size_t> kept = library.saveNew("Kept sound", {}, {}, favourites);
    KEEL_REQUIRE(kept.ok());
    const std::string keptPath = library.entries()[kept.value()].path;
    const base::Result<std::vector<std::byte>> before = base::readFile(rig.nrt, keptPath.c_str());
    KEEL_REQUIRE(before.ok());

    // The product makes a new sound the way its editor sets one, and detaches.
    rig.setGain(1.7f);
    int changes = 0;
    library.setOnChange([&] { ++changes; });
    library.detach();
    const int announced = changes;
    const bool current = library.current().has_value();
    const bool matches = library.matchesCurrent();
    const bool modified = library.modified();
    const std::size_t listed = library.size();
    const base::Result<std::size_t> saved = library.save();
    library.setOnChange({});
    KEEL_REQUIRE(saved.ok());
    const base::Result<std::vector<std::byte>> after = base::readFile(rig.nrt, keptPath.c_str());
    KEEL_REQUIRE(after.ok());
    const bool unchanged = after.value() == before.value();
    const presets::Entry& written = library.entries()[saved.value()];
    std::printf("    detached: current %d, matches %d, modified %d, %zu entry, %d announcement(s); Save wrote "
                "\"%s\" and left \"Kept sound\" %s\n",
                flag(current), flag(matches), flag(modified), listed, announced, written.name.c_str(),
                unchanged ? "byte for byte" : "CHANGED");
    KEEL_CHECK_FALSE(current);
    KEEL_CHECK_FALSE(matches);
    KEEL_CHECK(modified); // a person's edits stay marked until a save
    KEEL_CHECK_EQ(listed, std::size_t{1});
    KEEL_CHECK_EQ(announced, 1);
    KEEL_CHECK(unchanged);
    KEEL_CHECK(written.name == "Preset");
    KEEL_CHECK(written.path != keptPath);
    KEEL_CHECK_EQ(library.size(), std::size_t{2});
    KEEL_CHECK(library.current().has_value() && *library.current() == saved.value());
    KEEL_CHECK(library.matchesCurrent());

    // A detach with nothing current is harmless.
    library.detach();
    library.detach();
    KEEL_CHECK_FALSE(library.current().has_value());
    KEEL_CHECK_EQ(library.size(), std::size_t{2});
}
