// The umbrella header must pull in the whole module, and the module must link.

#include <keel/state/state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>

TEST_CASE("state module links and reports its name")
{
    REQUIRE(std::strcmp(keel::state::moduleName(), "state") == 0);
}

TEST_CASE("the umbrella header reaches every part of the module")
{
    using namespace keel::state;

    // tree.h / blob.h
    Tree tree;
    tree.set("gain", -6.0);
    tree.setValue("bytes", Value(Blob::of({std::byte{1}})));
    tree.array("list").push_back(Value(std::int64_t{1}));
    REQUIRE(tree.size() == 3);
    REQUIRE(treeDepth(tree, kMaxNestingDepth) == 2);  // the array counts as a level
    REQUIRE(std::string(toString(ValueType::Blob)) == "blob");

    // serializable.h / migrations.h
    const Schema schema{"smoke", 1};
    REQUIRE(schema.version == 1);
    Migrations migrations;
    REQUIRE(migrations.empty());

    // diagnostics.h
    Diagnostics diagnostics;
    Reader reader(tree, diagnostics);
    REQUIRE(reader.get<double>("gain", 0.0) == -6.0);

    // json_codec.h / binary_codec.h
    REQUIRE(json::decode(json::encode(tree, false)).value() == tree);
    REQUIRE(binary::decode(binary::encode(tree)).value() == tree);

    // preset.h
    Preset preset;
    preset.meta.name = "smoke";
    preset.modules = tree;
    REQUIRE(presetFromTree(presetToTree(preset)).value().meta.name == "smoke");
    const AssetRef asset;
    REQUIRE(asset.contentHash == 0);
}

TEST_CASE("state module types have the value semantics the tree relies on")
{
    using namespace keel::state;

    static_assert(std::is_copy_constructible_v<Tree>);
    static_assert(std::is_move_constructible_v<Tree>);
    static_assert(std::is_copy_assignable_v<Tree>);
    static_assert(std::is_move_assignable_v<Tree>);
    static_assert(std::is_nothrow_move_constructible_v<Value>);
    static_assert(std::is_copy_constructible_v<Blob>);
    static_assert(std::is_move_constructible_v<Blob>);
    static_assert(std::is_copy_constructible_v<Preset>);
    static_assert(std::is_copy_constructible_v<Diagnostics>);
    // Schema is plain data: it never owns memory, so it is trivially copyable.
    static_assert(std::is_trivially_copyable_v<Schema>);
    // The Serializable interface must be destructible through a base pointer.
    static_assert(std::has_virtual_destructor_v<Serializable>);
    SUCCEED("compile-time checks only");
}
