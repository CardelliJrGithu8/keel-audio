// Binary codec specifics: the header, the tag space, and the validation rules the format
// imposes that the round-trip tests cannot reach.

#include <keel/state/binary_codec.hpp>

#include "state_fixtures.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

using state_test::sampleTree;
using keel::base::BaseError;
using keel::state::Blob;
using keel::state::Tree;
using keel::state::Value;
using keel::state::ValueType;
namespace binary = keel::state::binary;

namespace {

/// Builds binary documents by hand, so the decoder can be fed things the encoder would
/// never produce.
class Writer {
public:
    void u8(std::uint8_t value) { bytes_.push_back(static_cast<std::byte>(value)); }
    void u16(std::uint16_t value)
    {
        u8(static_cast<std::uint8_t>(value & 0xFFu));
        u8(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    }
    void u32(std::uint32_t value)
    {
        for (int shift = 0; shift < 32; shift += 8) {
            u8(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
        }
    }
    void u64(std::uint64_t value)
    {
        for (int shift = 0; shift < 64; shift += 8) {
            u8(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
        }
    }
    void raw(std::string_view text)
    {
        for (const char character : text) {
            u8(static_cast<std::uint8_t>(character));
        }
    }
    void tag(ValueType type) { u8(static_cast<std::uint8_t>(type)); }
    void header(std::uint16_t version = binary::kFormatVersion, std::uint16_t flags = 0)
    {
        for (const std::byte character : binary::kMagic) {
            bytes_.push_back(character);
        }
        u16(version);
        u16(flags);
    }
    /// key + a string value, the smallest useful entry.
    void stringEntry(std::string_view key, std::string_view value)
    {
        u32(static_cast<std::uint32_t>(key.size()));
        raw(key);
        tag(ValueType::String);
        u32(static_cast<std::uint32_t>(value.size()));
        raw(value);
    }

    [[nodiscard]] const std::vector<std::byte>& bytes() const noexcept { return bytes_; }

private:
    std::vector<std::byte> bytes_;
};

}  // namespace

TEST_CASE("binary encode starts with the signature and the format version")
{
    const std::vector<std::byte> bytes = binary::encode(Tree{});
    REQUIRE(bytes.size() == binary::kHeaderSize + 4);  // header plus a zero entry count
    for (std::size_t i = 0; i < binary::kMagic.size(); ++i) {
        REQUIRE(bytes[i] == binary::kMagic[i]);
    }
    REQUIRE(bytes[4] == static_cast<std::byte>(binary::kFormatVersion));
    REQUIRE(bytes[5] == std::byte{0});
    REQUIRE(bytes[6] == std::byte{0});  // flags
    REQUIRE(bytes[7] == std::byte{0});
    REQUIRE(binary::looksLikeBinary(bytes));
}

TEST_CASE("looksLikeBinary matches only the signature")
{
    REQUIRE(binary::looksLikeBinary(binary::encode(sampleTree())));

    const std::string notBinary = "{\"a\":1}";
    REQUIRE_FALSE(binary::looksLikeBinary(
        std::as_bytes(std::span<const char>(notBinary.data(), notBinary.size()))));

    const std::vector<std::byte> tooShort{std::byte{'K'}, std::byte{'L'}, std::byte{'S'}};
    REQUIRE_FALSE(binary::looksLikeBinary(tooShort));
    REQUIRE_FALSE(binary::looksLikeBinary(std::vector<std::byte>{}));
}

TEST_CASE("binary decode rejects a document that is not this format")
{
    REQUIRE_FALSE(binary::decode(std::vector<std::byte>{}));
    REQUIRE(binary::decode(std::vector<std::byte>{}).error().is(keel::base::BaseError::Corrupt));

    Writer wrongMagic;
    wrongMagic.raw("XXXX");
    wrongMagic.u16(1);
    wrongMagic.u16(0);
    wrongMagic.u32(0);
    REQUIRE(binary::decode(wrongMagic.bytes()).error().is(keel::base::BaseError::Corrupt));

    // A valid header with nothing after it: the root entry count is missing.
    Writer headerOnly;
    headerOnly.header();
    REQUIRE(binary::decode(headerOnly.bytes()).error().is(keel::base::BaseError::Corrupt));
}

TEST_CASE("binary decode reports a newer format version as VersionTooNew")
{
    Writer newer;
    newer.header(static_cast<std::uint16_t>(binary::kFormatVersion + 1));
    newer.u32(0);
    const auto decoded = binary::decode(newer.bytes());
    REQUIRE_FALSE(decoded);
    REQUIRE(decoded.error().is(keel::base::BaseError::VersionTooNew));

    Writer older;
    older.header(0);
    older.u32(0);
    REQUIRE(binary::decode(older.bytes()).error().is(keel::base::BaseError::Corrupt));
}

TEST_CASE("binary decode rejects reserved flags")
{
    Writer flagged;
    flagged.header(binary::kFormatVersion, 0x0001);
    flagged.u32(0);
    const auto decoded = binary::decode(flagged.bytes());
    REQUIRE_FALSE(decoded);
    REQUIRE(decoded.error().is(keel::base::BaseError::Unsupported));
}

TEST_CASE("binary decode rejects trailing bytes after the root tree")
{
    std::vector<std::byte> bytes = binary::encode(sampleTree());
    bytes.push_back(std::byte{0});
    const auto decoded = binary::decode(bytes);
    REQUIRE_FALSE(decoded);
    REQUIRE(decoded.error().is(keel::base::BaseError::Corrupt));
}

TEST_CASE("binary decode rejects an unknown value tag")
{
    Writer unknown;
    unknown.header();
    unknown.u32(1);
    unknown.u32(1);
    unknown.raw("k");
    unknown.u8(200);  // far outside the tag space
    REQUIRE(binary::decode(unknown.bytes()).error().is(keel::base::BaseError::Corrupt));
}

TEST_CASE("binary decode rejects empty and duplicate keys")
{
    Writer emptyKey;
    emptyKey.header();
    emptyKey.u32(1);
    emptyKey.u32(0);  // zero-length key
    emptyKey.tag(ValueType::Null);
    emptyKey.u8(0);  // filler, so the cheap entry-count check is not what rejects this
    REQUIRE(binary::decode(emptyKey.bytes()).error().is(keel::base::BaseError::Corrupt));

    Writer duplicate;
    duplicate.header();
    duplicate.u32(2);
    duplicate.stringEntry("same", "first");
    duplicate.stringEntry("same", "second");
    REQUIRE(binary::decode(duplicate.bytes()).error().is(keel::base::BaseError::Corrupt));
}

TEST_CASE("binary decode rejects a declared length longer than the buffer")
{
    Writer hugeString;
    hugeString.header();
    hugeString.u32(1);
    hugeString.u32(1);
    hugeString.raw("k");
    hugeString.tag(ValueType::String);
    hugeString.u32(0xFFFFFFFFu);  // four gigabytes, in a twenty-byte document
    hugeString.raw("hi");
    REQUIRE(binary::decode(hugeString.bytes()).error().is(keel::base::BaseError::Corrupt));

    Writer hugeBlob;
    hugeBlob.header();
    hugeBlob.u32(1);
    hugeBlob.u32(1);
    hugeBlob.raw("k");
    hugeBlob.tag(ValueType::Blob);
    hugeBlob.u32(0x7FFFFFFFu);
    REQUIRE(binary::decode(hugeBlob.bytes()).error().is(keel::base::BaseError::Corrupt));

    Writer hugeKey;
    hugeKey.header();
    hugeKey.u32(1);
    hugeKey.u32(0xFFFFFF00u);
    hugeKey.raw("keyish");  // long enough that the entry-count check passes first
    REQUIRE(binary::decode(hugeKey.bytes()).error().is(keel::base::BaseError::Corrupt));
}

TEST_CASE("binary decode rejects entry and element counts the buffer cannot hold")
{
    Writer manyEntries;
    manyEntries.header();
    manyEntries.u32(0xFFFFFFFFu);  // four billion entries, in a twelve-byte document
    REQUIRE(binary::decode(manyEntries.bytes()).error().is(keel::base::BaseError::Corrupt));

    Writer manyElements;
    manyElements.header();
    manyElements.u32(1);
    manyElements.u32(1);
    manyElements.raw("k");
    manyElements.tag(ValueType::Array);
    manyElements.u32(0xFFFFFFFFu);
    REQUIRE(binary::decode(manyElements.bytes()).error().is(keel::base::BaseError::Corrupt));
}

TEST_CASE("binary decode rejects a value that ends in the middle")
{
    Writer shortInt;
    shortInt.header();
    shortInt.u32(1);
    shortInt.u32(1);
    shortInt.raw("k");
    shortInt.tag(ValueType::Int);
    shortInt.u32(0);  // only four of the eight bytes an int64 needs
    REQUIRE(binary::decode(shortInt.bytes()).error().is(keel::base::BaseError::Corrupt));

    Writer shortDouble;
    shortDouble.header();
    shortDouble.u32(1);
    shortDouble.u32(1);
    shortDouble.raw("k");
    shortDouble.tag(ValueType::Double);
    REQUIRE(binary::decode(shortDouble.bytes()).error().is(keel::base::BaseError::Corrupt));

    Writer shortBool;
    shortBool.header();
    shortBool.u32(1);
    shortBool.u32(1);
    shortBool.raw("k");
    shortBool.tag(ValueType::Bool);
    REQUIRE(binary::decode(shortBool.bytes()).error().is(keel::base::BaseError::Corrupt));
}

TEST_CASE("binary decode accepts any non-zero byte as true")
{
    Writer trueish;
    trueish.header();
    trueish.u32(1);
    trueish.u32(1);
    trueish.raw("k");
    trueish.tag(ValueType::Bool);
    trueish.u8(0x7F);
    const auto decoded = binary::decode(trueish.bytes());
    REQUIRE(decoded);
    REQUIRE(decoded.value().get<bool>("k", false));
}

TEST_CASE("binary round-trips keys that are not valid utf8")
{
    // The JSON codec cannot promise this (JSON keys are text); the binary codec can.
    Tree tree;
    tree.set(std::string("\x80\xFF key", 6), std::int64_t{1});
    tree.set(std::string("with\0nul", 8), std::int64_t{2});

    const auto decoded = binary::decode(binary::encode(tree));
    REQUIRE(decoded);
    REQUIRE(decoded.value() == tree);
    REQUIRE(decoded.value().keyAt(0) == std::string_view("\x80\xFF key", 6));
    REQUIRE(decoded.value().keyAt(1) == std::string_view("with\0nul", 8));
}

TEST_CASE("binary encoding is smaller than the json encoding of the same tree")
{
    const Tree tree = sampleTree();
    REQUIRE(binary::encode(tree).size() < keel::state::json::encode(tree, false).size());
}
