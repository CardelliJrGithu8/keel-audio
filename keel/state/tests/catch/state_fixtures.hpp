#pragma once

// Fixtures shared by the state module's tests. Header-only and inline, because every test
// file in modules/state/tests/ links into one executable.

#include <keel/state/state.hpp>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace state_test {

using keel::state::Array;
using keel::state::Blob;
using keel::state::Tree;
using keel::state::Value;

/// A blob holding every one of the 256 byte values, in order.
[[nodiscard]] inline Blob allByteValues()
{
    std::vector<std::byte> bytes;
    bytes.reserve(256);
    for (int i = 0; i < 256; ++i) {
        bytes.push_back(static_cast<std::byte>(i));
    }
    return Blob(std::move(bytes));
}

/// Valid UTF-8 that still breaks naive encoders: quotes, a backslash, a newline, a tab, an
/// embedded NUL, a two-byte, a three-byte and a four-byte code point.
[[nodiscard]] inline std::string trickyString()
{
    const char raw[] = "quote:\" backslash:\\ newline:\n tab:\t nul:\0 e-acute:\xC3\xA9 "
                       "cjk:\xE6\x97\xA5 emoji:\xF0\x9F\x8E\x9B end";
    return std::string(raw, sizeof(raw) - 1);
}

/// Bytes that are NOT valid UTF-8: a lone continuation byte, 0xFF, an overlong encoding and
/// a truncated sequence. A state string may hold arbitrary bytes.
[[nodiscard]] inline std::string invalidUtf8String()
{
    const char raw[] = "\x80\xFF\xC0\xAF\xE2\x82 tail\0";
    return std::string(raw, sizeof(raw) - 1);
}

/// A tree using every Value type, several awkward keys (including one starting with '$',
/// which forces the JSON tree escape) and two levels of nesting. Deliberately free of NaN
/// and negative zero: Tree::operator== compares doubles with ==, which cannot see either, so
/// those get their own bit-exact tests.
[[nodiscard]] inline Tree sampleTree()
{
    Tree root;
    root.setValue("nullValue", Value());
    root.set("boolTrue", true);
    root.set("boolFalse", false);
    root.set("intZero", std::int64_t{0});
    root.set("intNegative", std::int64_t{-42});
    root.set("intAbovePow53", std::int64_t{9007199254740993});
    root.set("intMin", std::numeric_limits<std::int64_t>::min());
    root.set("intMax", std::numeric_limits<std::int64_t>::max());
    root.set("doubleHalf", 0.5);
    root.set("doubleWhole", 1.0);
    root.set("doubleNegativeWhole", -3.0);
    root.set("doubleTiny", std::numeric_limits<double>::min());
    root.set("doubleHuge", std::numeric_limits<double>::max());
    root.set("text", trickyString());
    root.set("rawBytes", invalidUtf8String());
    root.set("emptyText", std::string());
    root.set("blob", allByteValues());
    root.set("emptyBlob", Blob());

    Array array;
    array.push_back(Value(std::int64_t{1}));
    array.push_back(Value(2.5));
    array.push_back(Value(std::string("three")));
    array.push_back(Value(true));
    array.push_back(Value());
    array.push_back(Value(Blob::of({std::byte{0x00}, std::byte{0xFF}})));
    Array nestedArray;
    nestedArray.push_back(Value(std::int64_t{7}));
    nestedArray.push_back(Value(std::string("deep")));
    array.push_back(Value(std::move(nestedArray)));
    Tree treeInArray;
    treeInArray.set("insideAnArray", std::string("yes"));
    array.push_back(Value(std::move(treeInArray)));
    root.setValue("array", Value(std::move(array)));
    root.setValue("emptyArray", Value(Array{}));

    Tree child;
    child.set("zebra", std::int64_t{1});
    child.set("alpha", std::int64_t{2});
    child.set("middle", std::int64_t{3});
    Tree grandchild;
    grandchild.set("leaf", std::string("value"));
    child.setValue("grandchild", Value(std::move(grandchild)));
    root.setValue("child", Value(std::move(child)));
    root.setValue("emptyChild", Value(Tree{}));

    root.set("$dollarKey", std::string("forces the json tree escape"));
    root.set("key with spaces", std::string("ok"));
    root.set("key\"with\"quotes", std::string("ok"));
    root.set("key\nwith\nnewlines", std::string("ok"));
    root.set("\xC3\xBCnicode key", std::string("ok"));
    return root;
}

/// `levels` nested trees, the root counting as level 1. Each level holds one scalar so the
/// nesting is not the only thing being measured.
[[nodiscard]] inline Tree deepTree(std::size_t levels)
{
    Tree leaf;
    leaf.set("depth", std::string("bottom"));
    for (std::size_t i = 1; i < levels; ++i) {
        Tree parent;
        parent.set("marker", static_cast<std::int64_t>(i));
        parent.setValue("child", Value(std::move(leaf)));
        leaf = std::move(parent);
    }
    return leaf;
}

/// Bit-exact comparison, so that -0.0 and NaN are distinguishable (== is not enough).
[[nodiscard]] inline bool sameBits(double left, double right) noexcept
{
    return std::bit_cast<std::uint64_t>(left) == std::bit_cast<std::uint64_t>(right);
}

/// The doubles a codec has to survive, including the two that Tree::operator== cannot see.
[[nodiscard]] inline std::vector<double> awkwardDoubles()
{
    return {
        0.0,
        -0.0,
        1.0,
        -1.0,
        0.1,
        -0.5,
        3.0,
        1e300,
        -1e300,
        std::numeric_limits<double>::denorm_min(),
        -std::numeric_limits<double>::denorm_min(),
        std::numeric_limits<double>::min(),
        std::numeric_limits<double>::max(),
        std::numeric_limits<double>::lowest(),
        std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::quiet_NaN(),
        9007199254740993.0,                               // 2^53 + 1, not exactly representable
        1234567890.125,
    };
}

}  // namespace state_test
