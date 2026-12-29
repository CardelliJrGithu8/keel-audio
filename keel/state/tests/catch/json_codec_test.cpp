// JSON codec specifics: the exact text it produces, the documented tags, and what it makes
// of hand-written or malformed documents.

#include <keel/state/json_codec.hpp>

#include "state_fixtures.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>

using state_test::sameBits;
using state_test::sampleTree;
using keel::base::BaseError;
using keel::state::Array;
using keel::state::Blob;
using keel::state::Tree;
using keel::state::Value;
using keel::state::ValueType;
namespace json = keel::state::json;

namespace {

std::string encodeOne(std::string_view key, Value value)
{
    Tree tree;
    tree.setValue(key, std::move(value));
    return json::encode(tree, false);
}

}  // namespace

TEST_CASE("json encode writes the documented text for each value type")
{
    REQUIRE(json::encode(Tree{}, false) == "{}");
    REQUIRE(encodeOne("a", Value()) == R"({"a":null})");
    REQUIRE(encodeOne("a", Value(true)) == R"({"a":true})");
    REQUIRE(encodeOne("a", Value(false)) == R"({"a":false})");
    REQUIRE(encodeOne("a", Value(std::int64_t{42})) == R"({"a":42})");
    REQUIRE(encodeOne("a", Value(std::int64_t{-9007199254740993})) == R"({"a":-9007199254740993})");
    REQUIRE(encodeOne("a", Value(std::string("x"))) == R"({"a":"x"})");
    REQUIRE(encodeOne("a", Value(Array{})) == R"({"a":[]})");
    REQUIRE(encodeOne("a", Value(Tree{})) == R"({"a":{}})");
}

TEST_CASE("json encode always gives a double a fraction or an exponent")
{
    REQUIRE(encodeOne("a", Value(1.0)) == R"({"a":1.0})");
    REQUIRE(encodeOne("a", Value(-3.0)) == R"({"a":-3.0})");
    REQUIRE(encodeOne("a", Value(0.5)) == R"({"a":0.5})");
    REQUIRE(encodeOne("a", Value(1e300)) == R"({"a":1e+300})");
    // ... which is what keeps a whole-numbered double from reading back as an integer.
    const auto decoded = json::decode(R"({"a":1.0})");
    REQUIRE(decoded);
    REQUIRE(decoded.value().find("a")->type() == ValueType::Double);
}

TEST_CASE("json encode tags the doubles that json cannot spell")
{
    REQUIRE(encodeOne("a", Value(std::numeric_limits<double>::quiet_NaN())) ==
            R"({"a":{"$double":"nan"}})");
    REQUIRE(encodeOne("a", Value(std::numeric_limits<double>::infinity())) ==
            R"({"a":{"$double":"inf"}})");
    REQUIRE(encodeOne("a", Value(-std::numeric_limits<double>::infinity())) ==
            R"({"a":{"$double":"-inf"}})");
    REQUIRE(encodeOne("a", Value(-0.0)) == R"({"a":{"$double":"-0"}})");
}

TEST_CASE("json encode writes blobs and non-utf8 strings as base64 tags")
{
    REQUIRE(encodeOne("a", Value(Blob::of({std::byte{0}, std::byte{1}, std::byte{2}}))) ==
            R"({"a":{"$blob":"AAEC"}})");
    REQUIRE(encodeOne("a", Value(Blob())) == R"({"a":{"$blob":""}})");
    REQUIRE(encodeOne("a", Value(Blob::of({std::byte{0x80}}))) == R"({"a":{"$blob":"gA=="}})");
    REQUIRE(encodeOne("a", Value(std::string("\x80", 1))) == R"({"a":{"$str8":"gA=="}})");
    // Valid UTF-8 stays readable, including an embedded NUL.
    REQUIRE(encodeOne("a", Value(std::string("h\0i", 3))) == "{\"a\":\"h\\u0000i\"}");
    REQUIRE(encodeOne("a", Value(std::string("\xC3\xA9"))) == "{\"a\":\"\xC3\xA9\"}");
}

TEST_CASE("json encode escapes a tree whose keys start with a dollar sign")
{
    Tree tree;
    tree.set("$blob", std::int64_t{1});
    REQUIRE(json::encode(tree, false) == R"({"$tree":{"$blob":1}})");

    Tree ordinary;
    ordinary.set("blob", std::int64_t{1});
    REQUIRE(json::encode(ordinary, false) == R"({"blob":1})");
}

TEST_CASE("json decode reads hand-written documents")
{
    const auto decoded = json::decode(R"({
        "int": 7,
        "negative": -7,
        "double": 2.5,
        "exponent": 1e3,
        "yes": true,
        "nothing": null,
        "text": "hello",
        "list": [1, "two", false, null, [3], {"deep": 1}],
        "child": {"leaf": "value"}
    })");
    REQUIRE(decoded);
    const Tree& tree = decoded.value();
    REQUIRE(tree.get<std::int64_t>("int", 0) == 7);
    REQUIRE(tree.get<std::int64_t>("negative", 0) == -7);
    REQUIRE(tree.get<double>("double", 0.0) == 2.5);
    REQUIRE(tree.get<double>("exponent", 0.0) == 1000.0);
    REQUIRE(tree.find("exponent")->type() == ValueType::Double);
    REQUIRE(tree.get<bool>("yes", false));
    REQUIRE(tree.find("nothing")->isNull());
    REQUIRE(tree.get<std::string>("text", std::string()) == "hello");
    REQUIRE(tree.findArray("list") != nullptr);
    REQUIRE(tree.findArray("list")->size() == 6);
    REQUIRE(tree.findChild("child")->get<std::string>("leaf", std::string()) == "value");

    // Key order follows the document, not the alphabet.
    REQUIRE(tree.keyAt(0) == "int");
    REQUIRE(tree.keyAt(8) == "child");
}

TEST_CASE("json decode reads an integer literal as an int and a fractional one as a double")
{
    const auto decoded = json::decode(R"({"i":1,"d":1.0,"e":1e0,"big":9007199254740993})");
    REQUIRE(decoded);
    REQUIRE(decoded.value().find("i")->type() == ValueType::Int);
    REQUIRE(decoded.value().find("d")->type() == ValueType::Double);
    REQUIRE(decoded.value().find("e")->type() == ValueType::Double);
    REQUIRE(decoded.value().find("big")->type() == ValueType::Int);
    REQUIRE(decoded.value().get<std::int64_t>("big", 0) == 9007199254740993);
}

TEST_CASE("json decode reads an unsigned literal above the int64 range as a double")
{
    const auto decoded = json::decode(R"({"v":18446744073709551615})");
    REQUIRE(decoded);
    REQUIRE(decoded.value().find("v")->type() == ValueType::Double);
}

TEST_CASE("json decode accepts a tagged double holding a plain number")
{
    const auto decoded = json::decode(R"({"v":{"$double":2.5}})");
    REQUIRE(decoded);
    REQUIRE(sameBits(decoded.value().get<double>("v", 0.0), 2.5));

    const auto nan = json::decode(R"({"v":{"$double":"nan"}})");
    REQUIRE(nan);
    REQUIRE(std::isnan(nan.value().get<double>("v", 0.0)));
}

TEST_CASE("json decode treats a one-key object with an unusable tag payload as a tree")
{
    // {"$blob": 1} is not a blob (the payload is not a string), so it is an ordinary tree.
    const auto decoded = json::decode(R"({"v":{"$blob":1}})");
    REQUIRE(decoded);
    const Tree* child = decoded.value().findChild("v");
    REQUIRE(child != nullptr);
    REQUIRE(child->get<std::int64_t>("$blob", 0) == 1);
}

TEST_CASE("json decode rejects malformed documents")
{
    const char* const bad[] = {
        "",
        "   ",
        "{",
        "}",
        R"({"a":})",
        R"({"a" 1})",
        R"({"a":1,})",
        R"({a:1})",
        R"({"a":'single'})",
        R"({"a":01})",
        R"({"a":+1})",
        R"({"a":1.2.3})",
        R"({"a":"unterminated)",
        R"({"a":undefined})",
        R"({"a":NaN})",
        R"({"a":Infinity})",
    };
    for (const char* text : bad) {
        const auto decoded = json::decode(text);
        REQUIRE_FALSE(decoded);
        REQUIRE(decoded.error().is(keel::base::BaseError::Corrupt));
    }
}

TEST_CASE("json decode rejects a root that is not an object")
{
    for (const char* text : {"[1,2]", "5", R"("text")", "true", "null"}) {
        const auto decoded = json::decode(text);
        REQUIRE_FALSE(decoded);
        REQUIRE(decoded.error().is(keel::base::BaseError::Corrupt));
    }
    // ... including a document whose root is one of the tags.
    REQUIRE_FALSE(json::decode(R"({"$blob":"AAEC"})"));
}

TEST_CASE("json decode rejects invalid base64 and unknown tag forms")
{
    for (const char* text : {R"({"v":{"$blob":"AAE"}})",      // length not a multiple of four
                             R"({"v":{"$blob":"AA=C"}})",     // padding in the middle
                             R"({"v":{"$blob":"AA*C"}})",     // character outside the alphabet
                             R"({"v":{"$str8":"!!!!"}})",
                             R"({"v":{"$double":"huge"}})",
                             R"({"v":{"$double":""}})"}) {
        const auto decoded = json::decode(text);
        REQUIRE_FALSE(decoded);
        REQUIRE(decoded.error().is(keel::base::BaseError::Corrupt));
    }
}

TEST_CASE("json decode rejects an empty key")
{
    REQUIRE_FALSE(json::decode(R"({"":1})"));
}

TEST_CASE("json decode keeps the last of two duplicate keys")
{
    const auto decoded = json::decode(R"({"a":1,"a":2})");
    REQUIRE(decoded);
    REQUIRE(decoded.value().size() == 1);
    REQUIRE(decoded.value().get<std::int64_t>("a", 0) == 2);
}

TEST_CASE("json pretty output is indented and decodes to the same tree")
{
    const Tree tree = sampleTree();
    const std::string compact = json::encode(tree, false);
    const std::string pretty = json::encode(tree, true);
    REQUIRE(pretty.size() > compact.size());
    REQUIRE(pretty.find('\n') != std::string::npos);
    REQUIRE(compact.find('\n') == std::string::npos);

    const auto fromPretty = json::decode(pretty);
    const auto fromCompact = json::decode(compact);
    REQUIRE(fromPretty);
    REQUIRE(fromCompact);
    REQUIRE(fromPretty.value() == fromCompact.value());
    REQUIRE(fromPretty.value() == tree);
}

TEST_CASE("looksLikeJson skips whitespace and a byte order mark")
{
    REQUIRE(json::looksLikeJson("{}"));
    REQUIRE(json::looksLikeJson("   \r\n\t {\"a\":1}"));
    REQUIRE(json::looksLikeJson("\xEF\xBB\xBF{}"));
    REQUIRE_FALSE(json::looksLikeJson(""));
    REQUIRE_FALSE(json::looksLikeJson("     "));
    REQUIRE_FALSE(json::looksLikeJson("[1]"));
    REQUIRE_FALSE(json::looksLikeJson("KLST"));
}

TEST_CASE("json decode accepts a document with a byte order mark")
{
    const auto decoded = json::decode("\xEF\xBB\xBF{\"a\":1}");
    REQUIRE(decoded);
    REQUIRE(decoded.value().get<std::int64_t>("a", 0) == 1);
}
