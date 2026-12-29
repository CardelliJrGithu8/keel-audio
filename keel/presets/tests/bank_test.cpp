// Preset banks: every user preset out to one file and back byte for byte, a second import finding
// them all already here, a bank or a preset of another product refused with nothing written, a
// damaged preset left out of an export rather than failing it, and saveNew never writing over a file.

#include <keel/base/file.hpp>
#include <keel/presets/bank.hpp>
#include <keel/presets/library.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/testing/test.hpp>

#include <chrono>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <vector>

using namespace keel;
using keel::processor::testing::GainModel;

namespace {

namespace fs = std::filesystem;

struct TempDir {
    fs::path path;
    explicit TempDir(const char* what) {
        std::error_code ec;
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path(ec) / ("keel-bank-test-" + std::string(what) + "-" + std::to_string(stamp));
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

    Rig() : host(nrt, processor::Instance::create<GainModel>(nrt, link)) {
        static_cast<void>(host.configure(48000.0, 256));
        gain = host.instance().parameters().indexOf(GainModel::kGainId).value_or(0);
    }
    [[nodiscard]] processor::Instance& instance() noexcept { return host.instance(); }
    void setGain(float plain) { host.instance().bridge().set(gain, plain); }
};

[[nodiscard]] std::string fileText(const base::NonRealtime& nrt, const fs::path& path) {
    auto bytes = base::readFile(nrt, path.string().c_str());
    return bytes.ok() ? std::string(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()) : std::string();
}

[[nodiscard]] std::size_t filesIn(const fs::path& dir) {
    std::error_code ec;
    std::size_t count = 0;
    for (fs::directory_iterator it(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        ++count;
    }
    return count;
}

/// Two user presets, "Soft" and "Mid" (tagged Pads), in `library`; whether both were saved.
[[nodiscard]] bool twoPresets(Rig& rig, presets::Library& library) {
    rig.setGain(0.3f);
    const bool soft = library.saveAs("Soft").ok();
    rig.setGain(0.7f);
    const std::vector<std::string> pads{"Pads"};
    return soft && library.saveAs("Mid", {}, {}, pads).ok();
}

/// A bank's text with its tree changed by `edit`; empty when the text is not JSON.
template <class Edit>
[[nodiscard]] std::string edited(const std::string& text, Edit edit) {
    auto tree = state::json::decode(text);
    if (!tree.ok()) {
        return {};
    }
    state::Tree bank = std::move(tree).value();
    edit(bank);
    return state::json::encode(bank, true);
}

} // namespace

KEEL_TEST(presets_bank_carries_every_user_preset_and_brings_them_back_byte_for_byte) {
    Rig rig;
    TempDir mine("mine");
    TempDir theirs("theirs");
    TempDir outside("outside");
    presets::Library library(rig.nrt, rig.instance(), presets::Library::Config{{}, mine.string(), true});
    KEEL_REQUIRE(twoPresets(rig, library));

    const fs::path file = outside.path / "Mine.keelbank";
    auto exported = presets::bank::exportFile(rig.nrt, library, file.string().c_str(), "Mine");
    KEEL_REQUIRE(exported.ok());
    KEEL_CHECK_EQ(exported.value().presets, std::size_t{2});
    KEEL_CHECK_EQ(exported.value().skipped, std::size_t{0});
    KEEL_CHECK(presets::bank::describe(exported.value(), "Mine.keelbank") == "Exported 2 presets to Mine.keelbank");

    // Another person's copy of the same product, with no presets of its own.
    presets::Library other(rig.nrt, rig.instance(), presets::Library::Config{{}, theirs.string(), true});
    KEEL_CHECK_EQ(other.size(), std::size_t{0});
    auto imported = presets::bank::importFile(rig.nrt, other, file.string().c_str());
    KEEL_REQUIRE(imported.ok());
    KEEL_CHECK_EQ(imported.value().added, std::size_t{2});
    KEEL_CHECK_EQ(imported.value().alreadyHere, std::size_t{0});
    KEEL_CHECK_EQ(imported.value().refused, std::size_t{0});
    KEEL_CHECK(presets::bank::describe(imported.value()) == "Imported 2 presets");
    KEEL_CHECK_EQ(other.size(), std::size_t{2}); // the import rescanned the library
    for (const char* name : {"Soft.keelpreset", "Mid.keelpreset"}) {
        const std::string original = fileText(rig.nrt, mine.path / name);
        KEEL_CHECK(!original.empty());
        KEEL_CHECK(fileText(rig.nrt, theirs.path / name) == original);
    }

    // The same bank again: everything is here already, and nothing is written.
    auto again = presets::bank::importFile(rig.nrt, other, file.string().c_str());
    KEEL_REQUIRE(again.ok());
    KEEL_CHECK_EQ(again.value().added, std::size_t{0});
    KEEL_CHECK_EQ(again.value().alreadyHere, std::size_t{2});
    KEEL_CHECK(presets::bank::describe(again.value()) == "Imported 0 presets, 2 already here");
    KEEL_CHECK_EQ(filesIn(theirs.path), std::size_t{2});

    // Their "Soft" has changed since: the bank's comes in beside it as "Soft (2)", never over it.
    std::optional<std::size_t> soft;
    for (std::size_t i = 0; i < other.entries().size(); ++i) {
        if (other.entries()[i].name == "Soft") {
            soft = i;
        }
    }
    KEEL_REQUIRE(soft.has_value());
    KEEL_REQUIRE(other.load(*soft).ok());
    rig.setGain(0.9f);
    KEEL_REQUIRE(other.save().ok());
    const std::string changed = fileText(rig.nrt, theirs.path / "Soft.keelpreset");
    KEEL_CHECK(changed != fileText(rig.nrt, mine.path / "Soft.keelpreset"));
    auto third = presets::bank::importFile(rig.nrt, other, file.string().c_str());
    KEEL_REQUIRE(third.ok());
    KEEL_CHECK_EQ(third.value().added, std::size_t{1});
    KEEL_CHECK_EQ(third.value().alreadyHere, std::size_t{1}); // Mid
    KEEL_CHECK(fileText(rig.nrt, theirs.path / "Soft (2).keelpreset") == fileText(rig.nrt, mine.path / "Soft.keelpreset"));
    KEEL_CHECK(fileText(rig.nrt, theirs.path / "Soft.keelpreset") == changed);
    KEEL_CHECK_EQ(filesIn(theirs.path), std::size_t{3});
}

// A user preset written before the product id was recorded names none. Loading takes it as this product's;
// a bank left it out of every export and refused it on import (the review of 2026-11-12, host F9).
KEEL_TEST(presets_bank_carries_a_preset_that_names_no_product) {
    Rig rig;
    TempDir mine("mine-noid");
    TempDir theirs("theirs-noid");
    TempDir outside("outside-noid");
    presets::Library library(rig.nrt, rig.instance(), presets::Library::Config{{}, mine.string(), true});
    KEEL_REQUIRE(twoPresets(rig, library));
    const fs::path soft = mine.path / "Soft.keelpreset";
    const std::string unnamed = edited(fileText(rig.nrt, soft), [](state::Tree& tree) { tree.child("meta").set("productId", std::string()); });
    KEEL_REQUIRE(!unnamed.empty());
    KEEL_REQUIRE(keel::base::writeFile(rig.nrt, soft.string().c_str(),
                                       std::span<const std::byte>(reinterpret_cast<const std::byte*>(unnamed.data()), unnamed.size())).ok());
    static_cast<void>(library.rescan());
    const fs::path file = outside.path / "Mine.keelbank";
    auto exported = presets::bank::exportFile(rig.nrt, library, file.string().c_str(), "Mine");
    KEEL_REQUIRE(exported.ok());
    KEEL_CHECK_EQ(exported.value().presets, std::size_t{2});
    KEEL_CHECK_EQ(exported.value().skipped, std::size_t{0});
    presets::Library other(rig.nrt, rig.instance(), presets::Library::Config{{}, theirs.string(), true});
    auto imported = presets::bank::importFile(rig.nrt, other, file.string().c_str());
    KEEL_REQUIRE(imported.ok());
    KEEL_CHECK_EQ(imported.value().added, std::size_t{2});
    KEEL_CHECK_EQ(imported.value().refused, std::size_t{0});
}

KEEL_TEST(presets_bank_refuses_what_is_not_this_products_and_writes_nothing) {
    Rig rig;
    TempDir mine("mine");
    TempDir theirs("theirs");
    presets::Library library(rig.nrt, rig.instance(), presets::Library::Config{{}, mine.string(), true});
    KEEL_REQUIRE(twoPresets(rig, library));
    auto encoded = presets::bank::encode(rig.nrt, library, "Mine");
    KEEL_REQUIRE(encoded.ok());
    const std::string text = encoded.value().text;
    presets::Library other(rig.nrt, rig.instance(), presets::Library::Config{{}, theirs.string(), true});

    auto notJson = presets::bank::importText(rig.nrt, other, "a bank, honestly");
    KEEL_CHECK(!notJson.ok() && notJson.error().is(base::BaseError::Corrupt));
    auto notBank = presets::bank::importText(rig.nrt, other, "{\"format\": \"something else\", \"presets\": []}");
    KEEL_CHECK(!notBank.ok() && notBank.error().is(base::BaseError::Corrupt));

    auto newer = presets::bank::importText(rig.nrt, other, edited(text, [](state::Tree& bank) {
                                               bank.set("version", std::int64_t{presets::bank::kVersion + 1});
                                           }));
    KEEL_CHECK(!newer.ok() && newer.error().is(base::BaseError::VersionTooNew));

    auto foreign = presets::bank::importText(rig.nrt, other, edited(text, [](state::Tree& bank) {
                                                 bank.set("productId", std::string("com.example.another"));
                                             }));
    KEEL_CHECK(!foreign.ok() && foreign.error().is(base::BaseError::InvalidArgument));
    KEEL_CHECK_EQ(filesIn(theirs.path), std::size_t{0});

    // One preset in the bank made by another product: the rest come in, and that one is counted out.
    state::PresetMetadata alien = presets::metadataFor(rig.instance(), "Alien");
    alien.productId = "com.example.another";
    auto alienTree = state::json::decode(presets::encode(rig.instance(), alien));
    KEEL_REQUIRE(alienTree.ok());
    const std::string mixed = edited(text, [&alienTree](state::Tree& bank) {
        state::Tree item;
        item.set("name", std::string("Alien"));
        item.set("preset", alienTree.value());
        bank.array("presets").push_back(state::Value(std::move(item)));
    });
    auto partly = presets::bank::importText(rig.nrt, other, mixed);
    KEEL_REQUIRE(partly.ok());
    KEEL_CHECK_EQ(partly.value().added, std::size_t{2});
    KEEL_CHECK_EQ(partly.value().refused, std::size_t{1});
    KEEL_CHECK(partly.value().problem == "\"Alien\" is for another plug-in");
    KEEL_CHECK(presets::bank::describe(partly.value()) == "Imported 2 presets, 1 refused: \"Alien\" is for another plug-in");
    KEEL_CHECK_EQ(filesIn(theirs.path), std::size_t{2});
}

KEEL_TEST(presets_bank_leaves_a_damaged_preset_out_of_an_export_and_says_so) {
    Rig rig;
    TempDir mine("mine");
    presets::Library library(rig.nrt, rig.instance(), presets::Library::Config{{}, mine.string(), true});

    auto none = presets::bank::encode(rig.nrt, library, "Empty");
    KEEL_CHECK(!none.ok() && none.error().is(base::BaseError::NotFound));

    // A file that is not a preset, as a crash in the middle of a save or a sync conflict leaves.
    const std::string junk = "{\"half a preset\": ";
    KEEL_REQUIRE(base::writeFile(rig.nrt, (mine.path / "Broken.keelpreset").string().c_str(),
                                 std::as_bytes(std::span<const char>(junk.data(), junk.size())))
                     .ok());
    static_cast<void>(library.rescan());
    auto onlyBroken = presets::bank::encode(rig.nrt, library, "Broken");
    KEEL_CHECK(!onlyBroken.ok() && onlyBroken.error().is(base::BaseError::Corrupt));

    rig.setGain(0.4f);
    KEEL_REQUIRE(library.saveAs("Fine").ok());
    auto encoded = presets::bank::encode(rig.nrt, library, "Mostly");
    KEEL_REQUIRE(encoded.ok());
    KEEL_CHECK_EQ(encoded.value().exported.presets, std::size_t{1});
    KEEL_CHECK_EQ(encoded.value().exported.skipped, std::size_t{1});
    KEEL_CHECK(encoded.value().exported.problem == "\"Broken\" is not a JSON preset file");
    KEEL_CHECK(presets::bank::describe(encoded.value().exported, "Mostly.keelbank") ==
               "Exported 1 preset to Mostly.keelbank; 1 was left out: \"Broken\" is not a JSON preset file");
}

KEEL_TEST(presets_save_new_never_writes_over_a_file) {
    Rig rig;
    TempDir mine("mine");
    presets::Library library(rig.nrt, rig.instance(), presets::Library::Config{{}, mine.string(), true});
    rig.setGain(0.25f);
    KEEL_REQUIRE(library.saveAs("Pad").ok());
    const std::string first = fileText(rig.nrt, mine.path / "Pad.keelpreset");
    KEEL_REQUIRE(!first.empty());

    // saveAs under the current preset's own name writes over it; saveNew makes "Pad 2" instead.
    rig.setGain(0.75f);
    auto kept = library.saveNew("Pad");
    KEEL_REQUIRE(kept.ok());
    KEEL_CHECK(library.entries()[kept.value()].name == "Pad 2");
    KEEL_CHECK(library.currentEntry() != nullptr && library.currentEntry()->name == "Pad 2");
    KEEL_CHECK(fileText(rig.nrt, mine.path / "Pad.keelpreset") == first);
    KEEL_CHECK_EQ(filesIn(mine.path), std::size_t{2});
    KEEL_CHECK(!library.modified());
}
