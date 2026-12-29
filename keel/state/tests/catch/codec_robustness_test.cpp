// Decoder behaviour on hostile input. This stands in for the fuzzing the roadmap asks for
// (docs/architecture/02, "state test focus": fuzzing of both decoders, tolerance to unknown
// keys and truncated input).
//
// The contract under test is narrow and absolute: for ANY input, a decoder either returns an
// error or returns a valid tree. It never crashes, never hangs, never reads out of bounds and
// never allocates on the strength of a number it has not checked. The cases below are
// deterministic and the whole file runs in well under a second.

#include <keel/base/platform.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/state/binary_codec.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/state/tree.hpp>

#include "state_fixtures.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using state_test::sampleTree;
using keel::base::BaseError;
using keel::state::kMaxNestingDepth;
using keel::state::Tree;
using keel::state::treeDepth;
using keel::state::ValueType;
namespace binary = keel::state::binary;
namespace json = keel::state::json;

namespace {

/// The whole contract: whatever came in, what comes out is either an error or a tree that is
/// itself well formed (walking it must not fault, and it must re-encode).
void requireErrorOrValidTree(keel::base::Result<Tree> decoded)
{
    if (!decoded) {
        return;
    }
    const Tree& tree = decoded.value();
    REQUIRE(treeDepth(tree, kMaxNestingDepth + 1) <= kMaxNestingDepth);
    std::size_t visited = 0;
    tree.forEach([&visited](std::string_view key, const keel::state::Value& value) {
        REQUIRE_FALSE(key.empty());
        REQUIRE(static_cast<std::size_t>(value.type()) < keel::state::kValueTypeCount);
        ++visited;
    });
    REQUIRE(visited == tree.size());
    REQUIRE_FALSE(binary::encode(tree).empty());  // it survives a re-encode
}

/// A tiny deterministic generator, so a failure is always reproducible.
class Rng {
public:
    explicit Rng(std::uint64_t seed) noexcept : state_(seed) {}
    std::uint64_t next() noexcept
    {
        state_ ^= state_ << 13;
        state_ ^= state_ >> 7;
        state_ ^= state_ << 17;
        return state_;
    }
    std::size_t below(std::size_t bound) noexcept
    {
        return bound == 0 ? 0 : static_cast<std::size_t>(next() % bound);
    }

private:
    std::uint64_t state_;
};

}  // namespace

TEST_CASE("binary decode survives every truncated prefix of a valid document")
{
    const std::vector<std::byte> encoded = binary::encode(sampleTree());
    REQUIRE(encoded.size() > 200);
    for (std::size_t length = 0; length < encoded.size(); ++length) {
        requireErrorOrValidTree(binary::decode(std::span<const std::byte>(encoded.data(), length)));
    }
    // The full document, of course, still decodes.
    REQUIRE(binary::decode(encoded));
}

TEST_CASE("json decode survives every truncated prefix of a valid document")
{
    const std::string text = json::encode(sampleTree(), false);
    REQUIRE(text.size() > 200);
    for (std::size_t length = 0; length < text.size(); ++length) {
        requireErrorOrValidTree(json::decode(std::string_view(text.data(), length)));
    }
    REQUIRE(json::decode(text));
}

TEST_CASE("binary decode survives a flipped byte at every position")
{
    const std::vector<std::byte> encoded = binary::encode(sampleTree());
    for (std::size_t index = 0; index < encoded.size(); ++index) {
        for (const std::uint8_t mask : {std::uint8_t{0xFF}, std::uint8_t{0x01}, std::uint8_t{0x80}}) {
            std::vector<std::byte> mutated = encoded;
            mutated[index] =
                static_cast<std::byte>(std::to_integer<std::uint8_t>(mutated[index]) ^ mask);
            requireErrorOrValidTree(binary::decode(mutated));
        }
    }
}

TEST_CASE("json decode survives a flipped byte at every position")
{
    const std::string text = json::encode(sampleTree(), false);
    for (std::size_t index = 0; index < text.size(); ++index) {
        for (const char mask : {'\x20', '\x01'}) {
            std::string mutated = text;
            mutated[index] = static_cast<char>(static_cast<unsigned char>(mutated[index]) ^
                                               static_cast<unsigned char>(mask));
            requireErrorOrValidTree(json::decode(mutated));
        }
    }
}

TEST_CASE("both decoders survive random splicing of a valid document")
{
    const std::vector<std::byte> encoded = binary::encode(sampleTree());
    const std::string text = json::encode(sampleTree(), false);
    Rng rng(0x5EED'1234'ABCD'0001ull);

    for (int iteration = 0; iteration < 600; ++iteration) {
        std::vector<std::byte> mutated = encoded;
        const std::size_t edits = 1 + rng.below(6);
        for (std::size_t edit = 0; edit < edits; ++edit) {
            const std::size_t index = rng.below(mutated.size());
            mutated[index] = static_cast<std::byte>(rng.below(256));
        }
        if (rng.below(2) == 0 && !mutated.empty()) {
            mutated.resize(rng.below(mutated.size()));
        }
        requireErrorOrValidTree(binary::decode(mutated));

        std::string mutatedText = text;
        for (std::size_t edit = 0; edit < edits; ++edit) {
            const std::size_t index = rng.below(mutatedText.size());
            mutatedText[index] = static_cast<char>(rng.below(128));
        }
        requireErrorOrValidTree(json::decode(mutatedText));
    }
}

TEST_CASE("both decoders reject adversarial nesting without overflowing the stack")
{
    // Five thousand nested json objects, far past any sane preset.
    std::string objects;
    for (int i = 0; i < 5000; ++i) {
        objects += R"({"a":)";
    }
    objects += "1";
    for (int i = 0; i < 5000; ++i) {
        objects += "}";
    }
    const auto deepObjects = json::decode(objects);
    REQUIRE_FALSE(deepObjects);
    REQUIRE(deepObjects.error().is(keel::base::BaseError::Corrupt));

    // Unbalanced, which is the cheaper attack: twenty thousand opening brackets.
    const std::string arrays = R"({"a":)" + std::string(20000, '[');
    REQUIRE_FALSE(json::decode(arrays));

    // The same shape in binary: a tree tag with one entry, five thousand levels down.
    std::vector<std::byte> bytes(binary::kMagic.begin(), binary::kMagic.end());
    const auto pushU16 = [&bytes](std::uint16_t value) {
        bytes.push_back(static_cast<std::byte>(value & 0xFFu));
        bytes.push_back(static_cast<std::byte>((value >> 8) & 0xFFu));
    };
    const auto pushU32 = [&bytes](std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) {
            bytes.push_back(static_cast<std::byte>((value >> shift) & 0xFFu));
        }
    };
    pushU16(binary::kFormatVersion);
    pushU16(0);
    for (int level = 0; level < 5000; ++level) {
        pushU32(1);  // one entry
        pushU32(1);  // key length
        bytes.push_back(static_cast<std::byte>('a'));
        bytes.push_back(static_cast<std::byte>(static_cast<std::uint8_t>(ValueType::Tree)));
    }
    pushU32(0);
    const auto deepBinary = binary::decode(bytes);
    REQUIRE_FALSE(deepBinary);
    REQUIRE(deepBinary.error().is(keel::base::BaseError::Corrupt));

    // Nested arrays reach the same guard.
    bytes.assign(binary::kMagic.begin(), binary::kMagic.end());
    pushU16(binary::kFormatVersion);
    pushU16(0);
    pushU32(1);
    pushU32(1);
    bytes.push_back(static_cast<std::byte>('a'));
    for (int level = 0; level < 5000; ++level) {
        bytes.push_back(static_cast<std::byte>(static_cast<std::uint8_t>(ValueType::Array)));
        pushU32(1);
    }
    bytes.push_back(static_cast<std::byte>(static_cast<std::uint8_t>(ValueType::Null)));
    REQUIRE_FALSE(binary::decode(bytes));
}

TEST_CASE("json decode rejects text nested past the text depth limit")
{
    // Just inside the semantic limit but with a wrapper per level would still be legal text;
    // this checks the cheap pre-parse guard on its own terms.
    const std::string tooDeep =
        R"({"a":)" + std::string(json::kMaxTextDepth + 2, '[') + std::string(json::kMaxTextDepth + 2, ']') + "}";
    REQUIRE_FALSE(json::decode(tooDeep));
}

TEST_CASE("both decoders reject invalid utf8 in the document text")
{
    // JSON is defined over text: a document holding raw invalid UTF-8 is not one. (A state
    // string that holds such bytes is written base64-tagged instead, and round trips.)
    REQUIRE_FALSE(json::decode(std::string("{\"a\":\"\x80\xFF\"}")));
    REQUIRE_FALSE(json::decode(std::string("{\"\xC0\xAF\":1}")));

    // The binary codec is defined over bytes, so the same content is simply data.
    Tree tree;
    tree.set("a", std::string("\x80\xFF", 2));
    REQUIRE(binary::decode(binary::encode(tree)));
}

TEST_CASE("decoders do not allocate on the strength of an unchecked length")
{
    // A twelve-byte document that claims four billion entries must fail immediately. If the
    // count were trusted, this test would exhaust memory rather than fail.
    std::vector<std::byte> bytes(binary::kMagic.begin(), binary::kMagic.end());
    for (const std::uint8_t byte : {std::uint8_t{1}, std::uint8_t{0}, std::uint8_t{0}, std::uint8_t{0}}) {
        bytes.push_back(static_cast<std::byte>(byte));
    }
    for (int i = 0; i < 4; ++i) {
        bytes.push_back(std::byte{0xFF});
    }
    const auto decoded = binary::decode(bytes);
    REQUIRE_FALSE(decoded);
    REQUIRE(decoded.error().is(keel::base::BaseError::Corrupt));
}

TEST_CASE("nested arrays that each claim every remaining byte cost what they contain")
{
    // An array's count is checked against the bytes left, at one byte an element, and a Value is some
    // forty bytes: a count that passes the check can still ask for forty times the chunk. Nested
    // sixty deep, each array claiming all that is left, a chunk asked for sixty times that before its
    // first element failed to parse. The decoder now reserves a bounded number of elements and grows
    // as they arrive (kArrayReserve), so the request is counted here against the chunk's size.
    constexpr std::uint32_t kPadding = 64 * 1024;
    constexpr std::size_t kDepth = 60;
    std::vector<std::byte> bytes(binary::kMagic.begin(), binary::kMagic.end());
    const auto put8 = [&bytes](std::uint8_t value) { bytes.push_back(static_cast<std::byte>(value)); };
    const auto put32 = [&put8](std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) {
            put8(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
        }
    };
    put8(1);  // version 1,
    put8(0);
    put8(0);  // no flags
    put8(0);
    put32(1);  // one entry in the root tree,
    put32(1);  // whose key is "a"
    put8(static_cast<std::uint8_t>('a'));
    for (std::size_t level = 0; level < kDepth; ++level) {
        put8(static_cast<std::uint8_t>(ValueType::Array));
        put32(kPadding);  // "as many elements as there are bytes left"
    }
    bytes.insert(bytes.end(), kPadding + 5 * kDepth, std::byte{0xFF});  // none of which is a value

    const std::uint64_t before = keel::base::guard::allocationBytes();
    const auto decoded = binary::decode(bytes);
    const std::uint64_t requested = keel::base::guard::allocationBytes() - before;
    REQUIRE_FALSE(decoded);
    REQUIRE(decoded.error().is(keel::base::BaseError::Corrupt));
    // Trusting every count asks for kDepth * kPadding Values, sixty levels' worth; the bound is two.
    const std::uint64_t oneLevel = static_cast<std::uint64_t>(kPadding) * sizeof(keel::state::Value);
    INFO("a " << bytes.size() << "-byte chunk made the decoder request " << requested << " bytes; one level trusted is "
              << oneLevel << ", all " << kDepth << " are " << oneLevel * kDepth);
    if (KEEL_CHECKS_ENABLED) {
        // The allocation counters exist in guarded builds; elsewhere they read zero and say nothing.
        REQUIRE(requested > 0);
        REQUIRE(requested < 2 * oneLevel);
    }
}

TEST_CASE("an empty or single byte input is rejected by both decoders")
{
    REQUIRE_FALSE(binary::decode(std::span<const std::byte>{}));
    REQUIRE_FALSE(json::decode(std::string_view{}));
    for (int value = 0; value < 256; ++value) {
        const std::byte single{static_cast<unsigned char>(value)};
        requireErrorOrValidTree(binary::decode(std::span<const std::byte>(&single, 1)));
        const char character = static_cast<char>(value);
        requireErrorOrValidTree(json::decode(std::string_view(&character, 1)));
    }
}
