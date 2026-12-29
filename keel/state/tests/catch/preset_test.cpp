// The preset envelope: the tree shape, stream round trips in both formats, format
// auto-detection, and AssetRef.

#include <keel/state/preset.hpp>

#include "state_fixtures.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <ios>
#include <sstream>
#include <string>
#include <vector>

using state_test::allByteValues;
using state_test::sampleTree;
using state_test::trickyString;
using keel::base::BaseError;
using keel::state::AssetRef;
using keel::state::assetRefFromTree;
using keel::state::assetRefToTree;
using keel::state::Blob;
using keel::state::Diagnostics;
using keel::state::DiagnosticKind;
using keel::state::kPresetFormatId;
using keel::state::kPresetFormatVersion;
using keel::state::Preset;
using keel::state::presetFromTree;
using keel::state::presetToTree;
using keel::state::readPreset;
using keel::state::Tree;
using keel::state::Value;
using keel::state::writePreset;

namespace {

Preset samplePreset()
{
    Preset preset;
    preset.meta.name = "Glass Pad";
    preset.meta.author = "Substrate";
    preset.meta.description = trickyString();
    preset.meta.uuid = "7f1c9a2e-0000-4a1b-9c3d-000000000001";
    preset.meta.tags = {"pad", "granular", "\xC3\xA9t\xC3\xA9"};
    preset.meta.productId = "com.example.product";
    preset.meta.productVersion = 3;
    preset.meta.frameworkVersion = 1;
    preset.meta.createdUnixTime = 1756800000;
    preset.modules.child("granular").set("version", std::int64_t{2});
    preset.modules.child("granular").set("density", 0.75);
    preset.modules.child("granular").set("sample", allByteValues());
    preset.modules.child("params").set("version", std::int64_t{1});
    preset.modules.child("params").set("gain", -6.0);
    return preset;
}

void requireSameMeta(const Preset& left, const Preset& right)
{
    REQUIRE(left.meta.name == right.meta.name);
    REQUIRE(left.meta.author == right.meta.author);
    REQUIRE(left.meta.description == right.meta.description);
    REQUIRE(left.meta.uuid == right.meta.uuid);
    REQUIRE(left.meta.tags == right.meta.tags);
    REQUIRE(left.meta.productId == right.meta.productId);
    REQUIRE(left.meta.productVersion == right.meta.productVersion);
    REQUIRE(left.meta.frameworkVersion == right.meta.frameworkVersion);
    REQUIRE(left.meta.createdUnixTime == right.meta.createdUnixTime);
}

std::string writeToString(const Preset& preset, bool useBinary)
{
    std::ostringstream stream(std::ios::out | std::ios::binary);
    REQUIRE(writePreset(stream, preset, useBinary));
    return stream.str();
}

}  // namespace

TEST_CASE("presetToTree writes the envelope in a fixed order")
{
    const Tree tree = presetToTree(samplePreset());
    REQUIRE(tree.keyAt(0) == "format");
    REQUIRE(tree.keyAt(1) == "formatVersion");
    REQUIRE(tree.keyAt(2) == "meta");
    REQUIRE(tree.keyAt(3) == "modules");
    REQUIRE(tree.get<std::string>("format", std::string()) == kPresetFormatId);
    REQUIRE(tree.get<std::uint32_t>("formatVersion", 0) == kPresetFormatVersion);
    REQUIRE(tree.findChild("meta") != nullptr);
    REQUIRE(tree.findChild("meta")->findArray("tags")->size() == 3);
    REQUIRE(tree.findChild("modules")->findChild("granular") != nullptr);
}

TEST_CASE("a preset survives the envelope tree unchanged")
{
    const Preset original = samplePreset();
    Diagnostics diagnostics;
    const auto decoded = presetFromTree(presetToTree(original), &diagnostics);
    REQUIRE(decoded);
    requireSameMeta(decoded.value(), original);
    REQUIRE(decoded.value().modules == original.modules);
    REQUIRE(diagnostics.empty());
}

TEST_CASE("a preset survives a json stream round trip")
{
    const Preset original = samplePreset();
    const std::string text = writeToString(original, false);
    REQUIRE(text.front() == '{');
    REQUIRE(text.find('\n') != std::string::npos);  // written pretty, to stay diffable
    REQUIRE(text.find("Glass Pad") != std::string::npos);

    std::istringstream stream(text, std::ios::in | std::ios::binary);
    Diagnostics diagnostics;
    const auto read = readPreset(stream, &diagnostics);
    REQUIRE(read);
    requireSameMeta(read.value(), original);
    REQUIRE(read.value().modules == original.modules);
    REQUIRE(diagnostics.empty());
}

TEST_CASE("a preset survives a binary stream round trip")
{
    const Preset original = samplePreset();
    const std::string bytes = writeToString(original, true);
    REQUIRE(bytes.size() >= 4);
    REQUIRE(bytes.compare(0, 4, "KLST") == 0);

    std::istringstream stream(bytes, std::ios::in | std::ios::binary);
    const auto read = readPreset(stream);
    REQUIRE(read);
    requireSameMeta(read.value(), original);
    REQUIRE(read.value().modules == original.modules);
}

TEST_CASE("readPreset detects the format from the leading bytes")
{
    const Preset original = samplePreset();

    // The binary form is shorter, which is why host chunks use it.
    const std::string json = writeToString(original, false);
    const std::string binary = writeToString(original, true);
    REQUIRE(binary.size() < json.size());

    // Both are read by the same call, with no hint from the caller.
    for (const std::string& document : {json, binary}) {
        std::istringstream stream(document, std::ios::in | std::ios::binary);
        const auto read = readPreset(stream);
        REQUIRE(read);
        REQUIRE(read.value().meta.name == original.meta.name);
    }

    // Leading whitespace and a byte order mark still read as json.
    for (const std::string& prefix : {std::string("\n\t  "), std::string("\xEF\xBB\xBF")}) {
        std::istringstream stream(prefix + json, std::ios::in | std::ios::binary);
        const auto read = readPreset(stream);
        REQUIRE(read);
        REQUIRE(read.value().meta.name == original.meta.name);
    }
}

TEST_CASE("an empty preset round-trips in both formats")
{
    const Preset empty;
    for (const bool useBinary : {false, true}) {
        std::istringstream stream(writeToString(empty, useBinary), std::ios::in | std::ios::binary);
        const auto read = readPreset(stream);
        REQUIRE(read);
        REQUIRE(read.value().meta.name.empty());
        REQUIRE(read.value().meta.tags.empty());
        REQUIRE(read.value().modules.empty());
    }
}

TEST_CASE("readPreset rejects a stream that is neither format")
{
    for (const char* text : {"not a preset at all", "", "<xml/>", "SBS"}) {
        std::istringstream stream(text, std::ios::in | std::ios::binary);
        const auto read = readPreset(stream);
        REQUIRE_FALSE(read);
        REQUIRE(read.error().is(keel::base::BaseError::Corrupt));
    }
}

TEST_CASE("readPreset rejects json that is not a preset envelope")
{
    std::istringstream stream(R"({"a":1})", std::ios::in | std::ios::binary);
    const auto read = readPreset(stream);
    REQUIRE_FALSE(read);
    REQUIRE(read.error().is(keel::base::BaseError::Corrupt));

    Tree wrongFormat = presetToTree(samplePreset());
    wrongFormat.set("format", std::string("some-other-format"));
    REQUIRE(presetFromTree(wrongFormat).error().is(keel::base::BaseError::Corrupt));
}

TEST_CASE("presetFromTree reports a newer envelope version as VersionTooNew")
{
    Tree future = presetToTree(samplePreset());
    future.set("formatVersion", static_cast<std::int64_t>(kPresetFormatVersion) + 1);
    const auto read = presetFromTree(future);
    REQUIRE_FALSE(read);
    REQUIRE(read.error().is(keel::base::BaseError::VersionTooNew));
}

TEST_CASE("presetFromTree ignores unknown keys and reports them")
{
    Tree tree = presetToTree(samplePreset());
    tree.set("somethingNewer", std::int64_t{1});
    tree.child("meta").set("mood", std::string("bright"));
    tree.erase("modules");

    Diagnostics diagnostics;
    const auto read = presetFromTree(tree, &diagnostics);
    REQUIRE(read);  // unknown keys are never fatal
    REQUIRE(read.value().meta.name == "Glass Pad");
    REQUIRE(diagnostics.contains(DiagnosticKind::UnknownKey, "somethingNewer"));
    REQUIRE(diagnostics.contains(DiagnosticKind::UnknownKey, "meta/mood"));
    REQUIRE(diagnostics.contains(DiagnosticKind::MissingKey, "modules"));
    REQUIRE(read.value().modules.empty());
}

TEST_CASE("presetFromTree reports a tag that is not a string and keeps the rest")
{
    Tree tree = presetToTree(samplePreset());
    tree.child("meta").array("tags").push_back(Value(std::int64_t{7}));

    Diagnostics diagnostics;
    const auto read = presetFromTree(tree, &diagnostics);
    REQUIRE(read);
    REQUIRE(read.value().meta.tags.size() == 3);  // the three real tags survive
    REQUIRE(diagnostics.contains(DiagnosticKind::TypeMismatch, "meta/tags"));
}

TEST_CASE("writePreset reports a stream that cannot be written")
{
    std::ostringstream stream(std::ios::out | std::ios::binary);
    stream.setstate(std::ios::badbit);
    const auto written = writePreset(stream, samplePreset(), false);
    REQUIRE_FALSE(written);
    REQUIRE(written.error().is(keel::base::BaseError::Io));
}

TEST_CASE("readPreset reports a stream that cannot be read")
{
    std::istringstream stream("{}", std::ios::in | std::ios::binary);
    stream.setstate(std::ios::badbit);
    const auto read = readPreset(stream);
    REQUIRE_FALSE(read);
    REQUIRE(read.error().is(keel::base::BaseError::Io));
}

TEST_CASE("AssetRef round-trips through a tree with and without an embedded blob")
{
    AssetRef asset;
    asset.relativePath = "samples/kick.wav";
    asset.pathHint = "C:/audio/library/kick.wav";
    asset.contentHash = 0xFEDCBA9876543210ull;
    asset.embedded = allByteValues();

    const AssetRef back = assetRefFromTree(assetRefToTree(asset));
    REQUIRE(back.relativePath == asset.relativePath);
    REQUIRE(back.pathHint == asset.pathHint);
    REQUIRE(back.contentHash == asset.contentHash);
    REQUIRE(back.embedded.has_value());
    REQUIRE(*back.embedded == *asset.embedded);

    AssetRef bare;
    bare.relativePath = "samples/snare.wav";
    const AssetRef bareBack = assetRefFromTree(assetRefToTree(bare));
    REQUIRE(bareBack.relativePath == bare.relativePath);
    REQUIRE(bareBack.pathHint.empty());
    REQUIRE(bareBack.contentHash == 0);
    REQUIRE_FALSE(bareBack.embedded.has_value());
}

TEST_CASE("AssetRef takes defaults for missing keys and reports them")
{
    Diagnostics diagnostics;
    const AssetRef fromEmpty = assetRefFromTree(Tree{}, &diagnostics);
    REQUIRE(fromEmpty.relativePath.empty());
    REQUIRE(fromEmpty.contentHash == 0);
    REQUIRE(diagnostics.contains(DiagnosticKind::MissingKey, "relativePath"));

    Tree odd;
    odd.set("relativePath", std::string("x.wav"));
    odd.set("embedded", std::string("not a blob"));
    odd.set("extra", std::int64_t{1});
    Diagnostics oddDiagnostics;
    const AssetRef fromOdd = assetRefFromTree(odd, &oddDiagnostics);
    REQUIRE(fromOdd.relativePath == "x.wav");
    REQUIRE_FALSE(fromOdd.embedded.has_value());
    REQUIRE(oddDiagnostics.contains(DiagnosticKind::TypeMismatch, "embedded"));
    REQUIRE(oddDiagnostics.contains(DiagnosticKind::UnknownKey, "extra"));
}

TEST_CASE("a preset carrying asset references survives a stream round trip")
{
    Preset preset = samplePreset();
    AssetRef asset;
    asset.relativePath = "samples/kick.wav";
    asset.contentHash = 12345;
    asset.embedded = Blob::of({std::byte{1}, std::byte{2}});
    preset.modules.child("assets").setValue("slot0", Value(assetRefToTree(asset)));

    for (const bool useBinary : {false, true}) {
        std::istringstream stream(writeToString(preset, useBinary), std::ios::in | std::ios::binary);
        const auto read = readPreset(stream);
        REQUIRE(read);
        const Tree* slot = read.value().modules.findChild("assets");
        REQUIRE(slot != nullptr);
        REQUIRE(slot->findChild("slot0") != nullptr);
        const AssetRef back = assetRefFromTree(*slot->findChild("slot0"));
        REQUIRE(back.relativePath == asset.relativePath);
        REQUIRE(back.contentHash == asset.contentHash);
        REQUIRE(back.embedded.has_value());
        REQUIRE(*back.embedded == *asset.embedded);
    }
}
