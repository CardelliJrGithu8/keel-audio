#include <keel/state/tree.hpp>

#include "state_fixtures.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using state_test::allByteValues;
using state_test::deepTree;
using state_test::sampleTree;
using keel::state::Array;
using keel::state::Blob;
using keel::state::kMaxNestingDepth;
using keel::state::toString;
using keel::state::Tree;
using keel::state::treeDepth;
using keel::state::Value;
using keel::state::ValueType;

TEST_CASE("Blob owns its bytes and compares by content")
{
    const Blob all = allByteValues();
    REQUIRE(all.size() == 256);
    REQUIRE_FALSE(all.empty());
    REQUIRE(all.data()[0] == std::byte{0});
    REQUIRE(all.data()[255] == std::byte{255});

    Blob copy = all;
    REQUIRE(copy == all);

    const Blob moved = std::move(copy);
    REQUIRE(moved == all);

    Blob other = Blob::of({std::byte{1}, std::byte{2}});
    REQUIRE_FALSE(other == all);
    other.assign(all.bytes());
    REQUIRE(other == all);
    other.clear();
    REQUIRE(other.empty());
    REQUIRE(other == Blob());
    REQUIRE(Blob(nullptr, 0).empty());
}

TEST_CASE("Value reports its type and gives typed access")
{
    REQUIRE(Value().type() == ValueType::Null);
    REQUIRE(Value().isNull());
    REQUIRE(Value(true).type() == ValueType::Bool);
    REQUIRE(Value(std::int64_t{5}).type() == ValueType::Int);
    REQUIRE(Value(5).type() == ValueType::Int);       // any integer type becomes int64
    REQUIRE(Value(5u).type() == ValueType::Int);
    REQUIRE(Value(0.5).type() == ValueType::Double);
    REQUIRE(Value(0.5f).type() == ValueType::Double);  // float widens
    REQUIRE(Value("text").type() == ValueType::String);
    REQUIRE(Value(std::string_view("text")).type() == ValueType::String);
    REQUIRE(Value(Blob()).type() == ValueType::Blob);
    REQUIRE(Value(Array{}).type() == ValueType::Array);
    REQUIRE(Value(Tree{}).type() == ValueType::Tree);

    const Value text("hello");
    REQUIRE(text.asString() != nullptr);
    REQUIRE(*text.asString() == "hello");
    REQUIRE(text.asInt() == nullptr);
    REQUIRE(text.asBool() == nullptr);
    REQUIRE(text.asDouble() == nullptr);
    REQUIRE(text.asBlob() == nullptr);
    REQUIRE(text.asArray() == nullptr);
    REQUIRE(text.asTree() == nullptr);

    REQUIRE(std::string(toString(ValueType::Null)) == "null");
    REQUIRE(std::string(toString(ValueType::Tree)) == "tree");
}

TEST_CASE("Value copies deeply and moves cheaply")
{
    Tree inner;
    inner.set("key", std::string("original"));
    const Value original(inner);

    Value copy = original;
    REQUIRE(copy == original);
    copy.asTree()->set("key", std::string("changed"));
    REQUIRE_FALSE(copy == original);
    REQUIRE(original.asTree()->get<std::string>("key", std::string()) == "original");

    Value moved = std::move(copy);
    REQUIRE(moved.asTree()->get<std::string>("key", std::string()) == "changed");
    REQUIRE(copy.isNull());  // NOLINT(bugprone-use-after-move) - the moved-from state is specified

    Value assigned;
    assigned = original;
    REQUIRE(assigned == original);
    assigned = std::move(moved);
    REQUIRE(assigned.asTree()->get<std::string>("key", std::string()) == "changed");
}

TEST_CASE("Tree stores and reads every scalar type")
{
    Tree tree;
    tree.set("flag", true);
    tree.set("count", std::int64_t{7});
    tree.set("gain", 0.25);
    tree.set("name", std::string("kick"));
    tree.set("literal", "from a char pointer");
    tree.set("bytes", allByteValues());

    REQUIRE(tree.get<bool>("flag", false));
    REQUIRE(tree.get<std::int64_t>("count", 0) == 7);
    REQUIRE(tree.get<double>("gain", 0.0) == 0.25);
    REQUIRE(tree.get<float>("gain", 0.0f) == 0.25f);
    REQUIRE(tree.get<std::string>("name", std::string()) == "kick");
    REQUIRE(tree.get<std::string>("literal", std::string()) == "from a char pointer");
    REQUIRE(tree.get<Blob>("bytes", Blob()) == allByteValues());
    REQUIRE(tree.size() == 6);
}

TEST_CASE("Tree get falls back for a missing key a null and a wrong type")
{
    Tree tree;
    tree.set("count", std::int64_t{7});
    tree.setValue("nothing", Value());

    REQUIRE(tree.get<std::int64_t>("absent", -1) == -1);
    REQUIRE(tree.get<std::int64_t>("nothing", -1) == -1);
    REQUIRE(tree.get<std::string>("count", std::string("fallback")) == "fallback");
    REQUIRE(tree.get<bool>("count", true));
    // int and double are distinct: a value stored as one does not read back as the other.
    REQUIRE(tree.get<double>("count", -1.0) == -1.0);
    tree.set("gain", 2.0);
    REQUIRE(tree.get<std::int64_t>("gain", -1) == -1);
}

TEST_CASE("Tree get range-checks narrow integer reads")
{
    Tree tree;
    tree.set("big", std::int64_t{300});
    tree.set("negative", std::int64_t{-1});
    tree.set("max", std::numeric_limits<std::int64_t>::max());

    REQUIRE(tree.get<std::int64_t>("big", 0) == 300);
    REQUIRE(tree.get<std::int32_t>("big", 0) == 300);
    REQUIRE(tree.get<std::uint8_t>("big", std::uint8_t{9}) == std::uint8_t{9});
    REQUIRE(tree.get<std::uint32_t>("negative", std::uint32_t{4}) == std::uint32_t{4});
    REQUIRE(tree.get<std::int32_t>("max", -1) == -1);
    REQUIRE(tree.get<std::uint64_t>("max", 0) ==
            static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()));
}

TEST_CASE("Tree get range-checks a narrowing float read")
{
    Tree tree;
    tree.set("big", std::numeric_limits<double>::max());
    tree.set("small", 0.5);
    tree.set("infinite", std::numeric_limits<double>::infinity());

    // Converting a finite double that float cannot hold would be undefined behaviour, so the
    // fallback is returned instead.
    REQUIRE(tree.get<float>("big", 7.0f) == 7.0f);
    REQUIRE(tree.get<double>("big", 0.0) == std::numeric_limits<double>::max());
    REQUIRE(tree.get<float>("small", 7.0f) == 0.5f);
    REQUIRE(tree.get<float>("infinite", 7.0f) == std::numeric_limits<float>::infinity());
}

TEST_CASE("Tree preserves insertion order and keeps position when a key is rewritten")
{
    Tree tree;
    tree.set("zebra", std::int64_t{1});
    tree.set("alpha", std::int64_t{2});
    tree.set("middle", std::int64_t{3});

    REQUIRE(tree.keyAt(0) == "zebra");
    REQUIRE(tree.keyAt(1) == "alpha");
    REQUIRE(tree.keyAt(2) == "middle");

    tree.set("zebra", std::int64_t{99});
    REQUIRE(tree.size() == 3);
    REQUIRE(tree.keyAt(0) == "zebra");
    REQUIRE(tree.get<std::int64_t>("zebra", 0) == 99);

    tree.erase("alpha");
    REQUIRE(tree.size() == 2);
    REQUIRE(tree.keyAt(0) == "zebra");
    REQUIRE(tree.keyAt(1) == "middle");

    tree.set("alpha", std::int64_t{4});
    REQUIRE(tree.keyAt(2) == "alpha");  // re-added keys go to the end
}

TEST_CASE("Tree exposes has erase child findChild and array")
{
    Tree tree;
    REQUIRE(tree.empty());
    REQUIRE_FALSE(tree.has("child"));
    REQUIRE(tree.findChild("child") == nullptr);
    REQUIRE(tree.findArray("list") == nullptr);
    REQUIRE(tree.find("child") == nullptr);

    tree.child("child").set("leaf", std::int64_t{1});
    REQUIRE(tree.has("child"));
    REQUIRE(tree.findChild("child") != nullptr);
    REQUIRE(tree.findChild("child")->get<std::int64_t>("leaf", 0) == 1);

    // child() on a key holding a scalar replaces it with an empty tree.
    tree.set("scalar", std::int64_t{5});
    REQUIRE(tree.child("scalar").empty());
    REQUIRE(tree.findChild("scalar") != nullptr);

    tree.array("list").push_back(Value(std::int64_t{9}));
    REQUIRE(tree.findArray("list") != nullptr);
    REQUIRE(tree.findArray("list")->size() == 1);
    REQUIRE(tree.findChild("list") == nullptr);  // an array is not a tree

    tree.erase("child");
    REQUIRE_FALSE(tree.has("child"));
    tree.erase("never was here");  // erasing an absent key is a no-op
    tree.clear();
    REQUIRE(tree.empty());
}

TEST_CASE("Tree ignores an empty key")
{
    Tree tree;
    tree.set("", std::int64_t{1});
    tree.setValue("", Value(std::int64_t{2}));
    REQUIRE(tree.empty());
}

TEST_CASE("Tree forEach visits every entry once in order")
{
    const Tree tree = sampleTree();
    std::vector<std::string> seen;
    std::size_t count = 0;
    tree.forEach([&seen, &count](std::string_view key, const Value& value) {
        seen.emplace_back(key);
        if (!value.isNull()) {
            ++count;
        }
    });
    REQUIRE(seen.size() == tree.size());
    REQUIRE(count == tree.size() - 1);  // exactly one null in the fixture
    for (std::size_t i = 0; i < tree.size(); ++i) {
        REQUIRE(seen[i] == tree.keyAt(i));
    }
}

TEST_CASE("Tree equality is deep and order sensitive")
{
    const Tree left = sampleTree();
    const Tree right = sampleTree();
    REQUIRE(left == right);

    Tree changed = sampleTree();
    changed.findChild("child")->findChild("grandchild")->set("leaf", std::string("other"));
    REQUIRE_FALSE(left == changed);

    Tree reordered;
    reordered.set("b", std::int64_t{2});
    reordered.set("a", std::int64_t{1});
    Tree ordered;
    ordered.set("a", std::int64_t{1});
    ordered.set("b", std::int64_t{2});
    REQUIRE_FALSE(ordered == reordered);

    Tree shorter;
    shorter.set("a", std::int64_t{1});
    REQUIRE_FALSE(ordered == shorter);

    // Different types never compare equal, even for the same number.
    Tree asInt;
    asInt.set("v", std::int64_t{2});
    Tree asDouble;
    asDouble.set("v", 2.0);
    REQUIRE_FALSE(asInt == asDouble);
}

TEST_CASE("Tree copies deeply and moves cheaply")
{
    Tree original = sampleTree();
    Tree copy = original;
    REQUIRE(copy == original);

    copy.child("child").set("zebra", std::int64_t{1000});
    REQUIRE_FALSE(copy == original);
    REQUIRE(original.findChild("child")->get<std::int64_t>("zebra", 0) == 1);

    const Tree expected = sampleTree();
    Tree moved = std::move(original);
    REQUIRE(moved == expected);
}

TEST_CASE("treeDepth counts nesting and stops at its limit")
{
    REQUIRE(treeDepth(Tree{}, 10) == 1);
    REQUIRE(treeDepth(deepTree(1), 10) == 1);
    REQUIRE(treeDepth(deepTree(4), 10) == 4);
    REQUIRE(treeDepth(deepTree(9), 10) == 9);
    REQUIRE(treeDepth(deepTree(50), 10) == 10);  // clamped at the limit
    REQUIRE(treeDepth(deepTree(500), kMaxNestingDepth + 1) == kMaxNestingDepth + 1);

    // Arrays count as nesting too.
    Tree nestedArrays;
    Array inner;
    inner.push_back(Value(std::int64_t{1}));
    Array outer;
    outer.push_back(Value(std::move(inner)));
    nestedArrays.setValue("a", Value(std::move(outer)));
    REQUIRE(treeDepth(nestedArrays, 10) == 3);

    REQUIRE(treeDepth(sampleTree(), kMaxNestingDepth + 1) == 3);
}
