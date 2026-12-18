// Round-trip identity through BOTH codecs, for every Value type and every awkward case the
// two formats disagree about (docs/architecture/02, "state test focus").

#include <keel/state/binary_codec.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/state/tree.hpp>

#include "state_fixtures.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using state_test::allByteValues;
using state_test::awkwardDoubles;
using state_test::deepTree;
using state_test::invalidUtf8String;
using state_test::sameBits;
using state_test::sampleTree;
using state_test::trickyString;
using keel::state::Array;
using keel::state::Blob;
using keel::state::kMaxNestingDepth;
using keel::state::Tree;
using keel::state::treeDepth;
using keel::state::Value;
namespace binary = keel::state::binary;
namespace json = keel::state::json;

namespace {

Tree throughJson(const Tree& tree, bool pretty = false)
{
    const std::string text = json::encode(tree, pretty);
    auto decoded = json::decode(text);
    REQUIRE(decoded.ok());
    return std::move(decoded).value();
}

Tree throughBinary(const Tree& tree)
{
    const std::vector<std::byte> bytes = binary::encode(tree);
    auto decoded = binary::decode(bytes);
    REQUIRE(decoded.ok());
    return std::move(decoded).value();
}

/// A tree holding one value under the key "v", for the per-value round trips below.
Tree wrap(Value value)
{
    Tree tree;
    tree.setValue("v", std::move(value));
    return tree;
}

}  // namespace

TEST_CASE("Both codecs round-trip a tree that uses every value type")
{
    const Tree original = sampleTree();
    REQUIRE(throughBinary(original) == original);
    REQUIRE(throughJson(original) == original);
    REQUIRE(throughJson(original, true) == original);
}

TEST_CASE("Both codecs round-trip an empty tree and empty containers")
{
    const Tree empty;
    REQUIRE(throughBinary(empty) == empty);
    REQUIRE(throughJson(empty) == empty);

    Tree containers;
    containers.setValue("emptyTree", Value(Tree{}));
    containers.setValue("emptyArray", Value(Array{}));
    containers.set("emptyString", std::string());
    containers.set("emptyBlob", Blob());
    containers.setValue("null", Value());
    REQUIRE(throughBinary(containers) == containers);
    REQUIRE(throughJson(containers) == containers);
}

TEST_CASE("Both codecs preserve every awkward double bit pattern")
{
    for (const double value : awkwardDoubles()) {
        const Tree tree = wrap(Value(value));

        const double fromBinary = throughBinary(tree).get<double>("v", 12345.0);
        REQUIRE(sameBits(fromBinary, value));

        const double fromJson = throughJson(tree).get<double>("v", 12345.0);
        if (std::isnan(value)) {
            // JSON carries "is a NaN", not the NaN payload; the binary codec carries both.
            REQUIRE(std::isnan(fromJson));
        } else {
            REQUIRE(sameBits(fromJson, value));
        }
    }
}

TEST_CASE("Both codecs keep negative zero distinct from positive zero")
{
    const Tree tree = wrap(Value(-0.0));
    REQUIRE(sameBits(throughBinary(tree).get<double>("v", 1.0), -0.0));
    REQUIRE(sameBits(throughJson(tree).get<double>("v", 1.0), -0.0));
    // Tree equality cannot see the difference, which is exactly why the checks above are
    // written against the bits.
    REQUIRE(throughJson(tree) == wrap(Value(0.0)));
}

TEST_CASE("Both codecs keep whole-numbered doubles from turning into integers")
{
    for (const double value : {0.0, 1.0, -1.0, 42.0, 1e15, -1e15}) {
        const Tree tree = wrap(Value(value));
        for (const Tree& back : {throughBinary(tree), throughJson(tree)}) {
            REQUIRE(back.find("v") != nullptr);
            REQUIRE(back.find("v")->asDouble() != nullptr);
            REQUIRE(back.find("v")->asInt() == nullptr);
            REQUIRE(sameBits(*back.find("v")->asDouble(), value));
        }
    }
}

TEST_CASE("Both codecs keep integers exact including above two to the fifty-third")
{
    const std::vector<std::int64_t> values{0,
                                           1,
                                           -1,
                                           255,
                                           -256,
                                           9007199254740991,   // 2^53 - 1
                                           9007199254740992,   // 2^53
                                           9007199254740993,   // 2^53 + 1: lost by a double
                                           -9007199254740993,
                                           4611686018427387904,
                                           std::numeric_limits<std::int64_t>::max(),
                                           std::numeric_limits<std::int64_t>::min()};
    for (const std::int64_t value : values) {
        const Tree tree = wrap(Value(value));
        for (const Tree& back : {throughBinary(tree), throughJson(tree)}) {
            REQUIRE(back.find("v") != nullptr);
            REQUIRE(back.find("v")->asInt() != nullptr);
            REQUIRE(back.find("v")->asDouble() == nullptr);
            REQUIRE(back.get<std::int64_t>("v", 0) == value);
        }
    }
}

TEST_CASE("Both codecs round-trip blobs of every length and every byte value")
{
    const Blob everyByte = allByteValues();
    REQUIRE(throughBinary(wrap(Value(everyByte))).get<Blob>("v", Blob()) == everyByte);
    REQUIRE(throughJson(wrap(Value(everyByte))).get<Blob>("v", Blob()) == everyByte);

    // Lengths 0..8 and 253..257 cover every base64 padding case and the multi-group path.
    std::vector<std::size_t> lengths{0, 1, 2, 3, 4, 5, 6, 7, 8, 253, 254, 255, 256, 257};
    for (const std::size_t length : lengths) {
        std::vector<std::byte> bytes;
        bytes.reserve(length);
        for (std::size_t i = 0; i < length; ++i) {
            bytes.push_back(static_cast<std::byte>((i * 7 + 3) % 256));
        }
        const Blob blob{std::move(bytes)};
        REQUIRE(blob.size() == length);
        REQUIRE(throughBinary(wrap(Value(blob))).get<Blob>("v", Blob::of({std::byte{1}})) == blob);
        REQUIRE(throughJson(wrap(Value(blob))).get<Blob>("v", Blob::of({std::byte{1}})) == blob);
    }
}

TEST_CASE("Both codecs round-trip strings with quotes newlines nul and utf8")
{
    std::string everyByte;
    everyByte.reserve(256);
    for (int i = 0; i < 256; ++i) {
        everyByte.push_back(static_cast<char>(i));
    }

    const std::vector<std::string> values{std::string(),
                                          std::string("plain"),
                                          trickyString(),
                                          invalidUtf8String(),
                                          everyByte,
                                          std::string("\0\0\0", 3),
                                          std::string("\xF0\x9F\x8E\x9B"),
                                          std::string("   \t\r\n   ")};
    for (const std::string& value : values) {
        const Tree tree = wrap(Value(value));
        REQUIRE(throughBinary(tree).get<std::string>("v", std::string("x")) == value);
        REQUIRE(throughJson(tree).get<std::string>("v", std::string("x")) == value);
    }
}

TEST_CASE("Both codecs preserve key order exactly")
{
    Tree tree;
    // A deliberately unsorted set: an implementation that used a sorted map would fail here.
    const std::vector<std::string> keys{"zulu",   "alpha", "mike",  "bravo", "yankee", "charlie",
                                        "x-ray",  "delta", "whisky", "echo", "victor", "foxtrot",
                                        "uniform", "golf", "tango", "hotel", "sierra", "india"};
    for (std::size_t i = 0; i < keys.size(); ++i) {
        tree.set(keys[i], static_cast<std::int64_t>(i));
    }
    // Rewriting a key must not move it, and re-adding an erased one must put it last.
    tree.set("zulu", std::int64_t{999});
    tree.erase("mike");
    tree.set("mike", std::int64_t{1000});

    for (const Tree& back : {throughBinary(tree), throughJson(tree)}) {
        REQUIRE(back.size() == tree.size());
        for (std::size_t i = 0; i < tree.size(); ++i) {
            REQUIRE(back.keyAt(i) == tree.keyAt(i));
        }
        REQUIRE(back == tree);
    }
}

TEST_CASE("Both codecs round-trip nesting right up to the depth limit")
{
    const Tree atLimit = deepTree(kMaxNestingDepth);
    REQUIRE(treeDepth(atLimit, kMaxNestingDepth + 2) == kMaxNestingDepth);
    REQUIRE(throughBinary(atLimit) == atLimit);
    REQUIRE(throughJson(atLimit) == atLimit);
}

TEST_CASE("Both codecs clamp nesting past the depth limit to null and still decode")
{
    const Tree tooDeep = deepTree(kMaxNestingDepth + 5);
    for (const Tree& back : {throughBinary(tooDeep), throughJson(tooDeep)}) {
        REQUIRE_FALSE(back == tooDeep);
        REQUIRE(treeDepth(back, kMaxNestingDepth + 2) == kMaxNestingDepth);
        // The subtree that did not fit became null rather than vanishing silently.
        const Tree* deepest = &back;
        for (std::size_t level = 1; level < kMaxNestingDepth; ++level) {
            REQUIRE(deepest->findChild("child") != nullptr);
            deepest = deepest->findChild("child");
        }
        REQUIRE(deepest->has("child"));
        REQUIRE(deepest->find("child")->isNull());
    }
}

TEST_CASE("Both codecs round-trip arrays including empty and nested ones")
{
    Array inner;
    inner.push_back(Value(std::int64_t{1}));
    inner.push_back(Value(std::string("two")));
    inner.push_back(Value());
    Array outer;
    outer.push_back(Value(Array{}));
    outer.push_back(Value(std::move(inner)));
    outer.push_back(Value(false));
    Tree treeInArray;
    treeInArray.set("k", 1.5);
    outer.push_back(Value(std::move(treeInArray)));
    outer.push_back(Value(Blob::of({std::byte{0xDE}, std::byte{0xAD}})));

    const Tree tree = wrap(Value(std::move(outer)));
    REQUIRE(throughBinary(tree) == tree);
    REQUIRE(throughJson(tree) == tree);
    REQUIRE(throughJson(tree).find("v")->asArray()->size() == 5);
}

TEST_CASE("Both codecs round-trip keys that collide with the json tag names")
{
    Tree tree;
    tree.set("$blob", std::string("not really a blob"));
    tree.set("$double", std::string("not really a double"));
    tree.set("$str8", std::string("not really bytes"));
    tree.set("$tree", std::string("not really a tree"));
    tree.set("$", std::string("bare dollar"));
    tree.set("ordinary", std::int64_t{1});

    Tree onlyTreeTag;
    onlyTreeTag.setValue("$tree", Value(Tree{}));
    tree.setValue("nested", Value(std::move(onlyTreeTag)));

    REQUIRE(throughBinary(tree) == tree);
    REQUIRE(throughJson(tree) == tree);
    REQUIRE(throughJson(tree, true) == tree);
}

TEST_CASE("Both codecs round-trip a tree twice with identical output")
{
    const Tree original = sampleTree();
    REQUIRE(binary::encode(throughBinary(original)) == binary::encode(original));
    REQUIRE(json::encode(throughJson(original), false) == json::encode(original, false));
}
