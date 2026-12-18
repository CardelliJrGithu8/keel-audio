#include <keel/state/binary_codec.hpp>

#include <bit>
#include <cstring>
#include <string>
#include <utility>

namespace keel::state::binary {

using keel::base::BaseError;
using keel::base::Result;
using keel::base::Status;

namespace {

constexpr std::uint64_t kUint32Max = 0xFFFF'FFFFu;

/// Smallest number of bytes one tree entry can occupy: a 4-byte key length, at least one
/// key byte (empty keys are rejected) and a 1-byte value tag.
constexpr std::uint64_t kMinEntryBytes = 6;

/// Smallest number of bytes one array element can occupy: its tag.
constexpr std::uint64_t kMinElementBytes = 1;

/// The most elements an array reserves room for before it has read one. A count is only checked
/// against the bytes that are left, at one byte an element, and a Value is some forty times that:
/// reserving the whole count let a chunk of nested arrays, each declaring every remaining byte an
/// element, ask for sixty-odd times forty times its own size before the first element failed to
/// parse (found by reading, 2026-11-11). Past this the vector grows as elements actually arrive,
/// so what a chunk costs follows what it contains.
constexpr std::uint32_t kArrayReserve = 1024;

// --- writing -----------------------------------------------------------------------------

void putU8(std::vector<std::byte>& out, std::uint8_t value)
{
    out.push_back(static_cast<std::byte>(value));
}

void putU16(std::vector<std::byte>& out, std::uint16_t value)
{
    putU8(out, static_cast<std::uint8_t>(value & 0xFFu));
    putU8(out, static_cast<std::uint8_t>((value >> 8) & 0xFFu));
}

void putU32(std::vector<std::byte>& out, std::uint32_t value)
{
    for (int shift = 0; shift < 32; shift += 8) {
        putU8(out, static_cast<std::uint8_t>((value >> shift) & 0xFFu));
    }
}

void putU64(std::vector<std::byte>& out, std::uint64_t value)
{
    for (int shift = 0; shift < 64; shift += 8) {
        putU8(out, static_cast<std::uint8_t>((value >> shift) & 0xFFu));
    }
}

/// Writes a u32 length followed by the bytes, truncating at 2^32-1 so that the declared
/// length and the written bytes always agree (unreachable in practice).
void putSized(std::vector<std::byte>& out, std::span<const std::byte> bytes)
{
    const std::uint64_t size = bytes.size() > kUint32Max ? kUint32Max : bytes.size();
    putU32(out, static_cast<std::uint32_t>(size));
    out.insert(out.end(), bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(size));
}

std::span<const std::byte> asBytes(std::string_view text) noexcept
{
    return std::as_bytes(std::span<const char>(text.data(), text.size()));
}

void writeValue(std::vector<std::byte>& out, const Value& value, std::size_t depth);

void writeTreeBody(std::vector<std::byte>& out, const Tree& tree, std::size_t depth)
{
    const std::uint64_t count = tree.size() > kUint32Max ? kUint32Max : tree.size();
    putU32(out, static_cast<std::uint32_t>(count));
    for (std::uint64_t i = 0; i < count; ++i) {
        const std::size_t index = static_cast<std::size_t>(i);
        putSized(out, asBytes(tree.keyAt(index)));
        writeValue(out, tree.valueAt(index), depth);
    }
}

void writeValue(std::vector<std::byte>& out, const Value& value, std::size_t depth)
{
    const ValueType type = value.type();
    // A container at the nesting limit is written as null rather than as an empty container:
    // the decoder refuses a container tag at this depth, so writing one would produce a file
    // this very module could not read back.
    if ((type == ValueType::Array || type == ValueType::Tree) && depth >= kMaxNestingDepth) {
        putU8(out, static_cast<std::uint8_t>(ValueType::Null));
        return;
    }
    putU8(out, static_cast<std::uint8_t>(type));
    switch (type) {
        case ValueType::Null: break;
        case ValueType::Bool: putU8(out, *value.asBool() ? std::uint8_t{1} : std::uint8_t{0}); break;
        case ValueType::Int: putU64(out, static_cast<std::uint64_t>(*value.asInt())); break;
        case ValueType::Double: putU64(out, std::bit_cast<std::uint64_t>(*value.asDouble())); break;
        case ValueType::String: putSized(out, asBytes(*value.asString())); break;
        case ValueType::Blob: putSized(out, value.asBlob()->bytes()); break;
        case ValueType::Array: {
            const Array& elements = *value.asArray();
            const std::uint64_t count = elements.size() > kUint32Max ? kUint32Max : elements.size();
            putU32(out, static_cast<std::uint32_t>(count));
            for (std::uint64_t i = 0; i < count; ++i) {
                writeValue(out, elements[static_cast<std::size_t>(i)], depth + 1);
            }
            break;
        }
        case ValueType::Tree: writeTreeBody(out, *value.asTree(), depth + 1); break;
    }
}

// --- reading -----------------------------------------------------------------------------

/// Bounds-checked forward cursor. Every read returns false rather than reading past `end`.
class Cursor {
public:
    Cursor(const std::byte* begin, const std::byte* end) noexcept : position_(begin), end_(end) {}

    [[nodiscard]] std::uint64_t remaining() const noexcept
    {
        return static_cast<std::uint64_t>(end_ - position_);
    }
    [[nodiscard]] bool empty() const noexcept { return position_ == end_; }

    [[nodiscard]] bool readU8(std::uint8_t& out) noexcept
    {
        if (remaining() < 1) {
            return false;
        }
        out = std::to_integer<std::uint8_t>(*position_);
        ++position_;
        return true;
    }

    [[nodiscard]] bool readU16(std::uint16_t& out) noexcept
    {
        std::uint8_t low = 0;
        std::uint8_t high = 0;
        if (!readU8(low) || !readU8(high)) {
            return false;
        }
        out = static_cast<std::uint16_t>(static_cast<std::uint16_t>(low) |
                                         static_cast<std::uint16_t>(static_cast<std::uint16_t>(high) << 8));
        return true;
    }

    [[nodiscard]] bool readU32(std::uint32_t& out) noexcept
    {
        std::uint32_t value = 0;
        for (int shift = 0; shift < 32; shift += 8) {
            std::uint8_t byte = 0;
            if (!readU8(byte)) {
                return false;
            }
            value |= static_cast<std::uint32_t>(static_cast<std::uint32_t>(byte) << shift);
        }
        out = value;
        return true;
    }

    [[nodiscard]] bool readU64(std::uint64_t& out) noexcept
    {
        std::uint64_t value = 0;
        for (int shift = 0; shift < 64; shift += 8) {
            std::uint8_t byte = 0;
            if (!readU8(byte)) {
                return false;
            }
            value |= static_cast<std::uint64_t>(static_cast<std::uint64_t>(byte) << shift);
        }
        out = value;
        return true;
    }

    /// Reads a u32 length and hands back a view of that many bytes, or false when the
    /// declared length is longer than what is left. Nothing is allocated on the way.
    [[nodiscard]] bool readSized(std::span<const std::byte>& out) noexcept
    {
        std::uint32_t length = 0;
        if (!readU32(length)) {
            return false;
        }
        if (static_cast<std::uint64_t>(length) > remaining()) {
            return false;
        }
        out = std::span<const std::byte>(position_, static_cast<std::size_t>(length));
        position_ += static_cast<std::ptrdiff_t>(length);
        return true;
    }

private:
    const std::byte* position_;
    const std::byte* end_;
};

std::string toString(std::span<const std::byte> bytes)
{
    std::string text;
    text.resize(bytes.size());
    if (!bytes.empty()) {
        std::memcpy(text.data(), bytes.data(), bytes.size());
    }
    return text;
}

const char* const kTruncated = "binary state ends in the middle of a value";
const char* const kTooDeep = "binary state nests deeper than the format allows";

Status readValue(Cursor& cursor, Value& out, std::size_t depth);

Status readTreeBody(Cursor& cursor, Tree& out, std::size_t depth)
{
    std::uint32_t count = 0;
    if (!cursor.readU32(count)) {
        return keel::base::baseError(keel::base::BaseError::Corrupt, kTruncated);
    }
    // Reject an impossible count before reserving anything: a hostile file declaring four
    // billion entries in twelve bytes must cost nothing.
    if (static_cast<std::uint64_t>(count) > cursor.remaining() / kMinEntryBytes) {
        return keel::base::baseError(keel::base::BaseError::Corrupt, "binary state declares more entries than it contains");
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        std::span<const std::byte> key;
        if (!cursor.readSized(key)) {
            return keel::base::baseError(keel::base::BaseError::Corrupt, kTruncated);
        }
        if (key.empty()) {
            return keel::base::baseError(keel::base::BaseError::Corrupt, "binary state contains an empty key");
        }
        std::string keyText = toString(key);
        if (out.has(keyText)) {
            return keel::base::baseError(keel::base::BaseError::Corrupt, "binary state contains a duplicate key");
        }
        Value value;
        const Status read = readValue(cursor, value, depth);
        if (!read) {
            return read;
        }
        out.setValue(keyText, std::move(value));
    }
    return keel::base::Status::success();
}

Status readValue(Cursor& cursor, Value& out, std::size_t depth)
{
    std::uint8_t tag = 0;
    if (!cursor.readU8(tag)) {
        return keel::base::baseError(keel::base::BaseError::Corrupt, kTruncated);
    }
    if (static_cast<std::size_t>(tag) >= kValueTypeCount) {
        return keel::base::baseError(keel::base::BaseError::Corrupt, "binary state contains an unknown value tag");
    }

    switch (static_cast<ValueType>(tag)) {
        case ValueType::Null: out = Value(); return keel::base::Status::success();
        case ValueType::Bool: {
            std::uint8_t stored = 0;
            if (!cursor.readU8(stored)) {
                return keel::base::baseError(keel::base::BaseError::Corrupt, kTruncated);
            }
            out = Value(stored != 0);
            return keel::base::Status::success();
        }
        case ValueType::Int: {
            std::uint64_t stored = 0;
            if (!cursor.readU64(stored)) {
                return keel::base::baseError(keel::base::BaseError::Corrupt, kTruncated);
            }
            out = Value(static_cast<std::int64_t>(stored));
            return keel::base::Status::success();
        }
        case ValueType::Double: {
            std::uint64_t stored = 0;
            if (!cursor.readU64(stored)) {
                return keel::base::baseError(keel::base::BaseError::Corrupt, kTruncated);
            }
            out = Value(std::bit_cast<double>(stored));
            return keel::base::Status::success();
        }
        case ValueType::String: {
            std::span<const std::byte> bytes;
            if (!cursor.readSized(bytes)) {
                return keel::base::baseError(keel::base::BaseError::Corrupt, kTruncated);
            }
            out = Value(toString(bytes));
            return keel::base::Status::success();
        }
        case ValueType::Blob: {
            std::span<const std::byte> bytes;
            if (!cursor.readSized(bytes)) {
                return keel::base::baseError(keel::base::BaseError::Corrupt, kTruncated);
            }
            out = Value(Blob(bytes));
            return keel::base::Status::success();
        }
        case ValueType::Array: {
            if (depth >= kMaxNestingDepth) {
                return keel::base::baseError(keel::base::BaseError::Corrupt, kTooDeep);
            }
            std::uint32_t count = 0;
            if (!cursor.readU32(count)) {
                return keel::base::baseError(keel::base::BaseError::Corrupt, kTruncated);
            }
            if (static_cast<std::uint64_t>(count) > cursor.remaining() / kMinElementBytes) {
                return keel::base::baseError(keel::base::BaseError::Corrupt,
                                  "binary state declares more array elements than it contains");
            }
            Array elements;
            elements.reserve(count < kArrayReserve ? count : kArrayReserve);
            for (std::uint32_t i = 0; i < count; ++i) {
                Value element;
                const Status read = readValue(cursor, element, depth + 1);
                if (!read) {
                    return read;
                }
                elements.push_back(std::move(element));
            }
            out = Value(std::move(elements));
            return keel::base::Status::success();
        }
        case ValueType::Tree: {
            if (depth >= kMaxNestingDepth) {
                return keel::base::baseError(keel::base::BaseError::Corrupt, kTooDeep);
            }
            Tree child;
            const Status read = readTreeBody(cursor, child, depth + 1);
            if (!read) {
                return read;
            }
            out = Value(std::move(child));
            return keel::base::Status::success();
        }
    }
    return keel::base::baseError(keel::base::BaseError::Corrupt, "binary state contains an unknown value tag");
}

}  // namespace

std::vector<std::byte> encode(const Tree& tree)
{
    std::vector<std::byte> out;
    out.reserve(kHeaderSize + 4 + tree.size() * 16);
    out.insert(out.end(), kMagic.begin(), kMagic.end());
    putU16(out, kFormatVersion);
    putU16(out, 0);  // flags
    writeTreeBody(out, tree, 1);
    return out;
}

bool looksLikeBinary(std::span<const std::byte> data) noexcept
{
    if (data.size() < kMagic.size()) {
        return false;
    }
    for (std::size_t i = 0; i < kMagic.size(); ++i) {
        if (data[i] != kMagic[i]) {
            return false;
        }
    }
    return true;
}

Result<Tree> decode(std::span<const std::byte> data)
{
    if (data.size() < kHeaderSize) {
        return keel::base::baseError(keel::base::BaseError::Corrupt, "binary state is shorter than its header");
    }
    if (!looksLikeBinary(data)) {
        return keel::base::baseError(keel::base::BaseError::Corrupt, "binary state does not start with the format signature");
    }

    Cursor cursor(data.data() + kMagic.size(), data.data() + data.size());
    std::uint16_t version = 0;
    std::uint16_t flags = 0;
    if (!cursor.readU16(version) || !cursor.readU16(flags)) {
        return keel::base::baseError(keel::base::BaseError::Corrupt, "binary state is shorter than its header");
    }
    if (version > kFormatVersion) {
        return keel::base::baseError(keel::base::BaseError::VersionTooNew, "binary state uses a newer format version");
    }
    if (version < kFormatVersion) {
        return keel::base::baseError(keel::base::BaseError::Corrupt, "binary state uses an unsupported format version");
    }
    if (flags != 0) {
        return keel::base::baseError(keel::base::BaseError::Unsupported, "binary state sets reserved format flags");
    }

    Tree root;
    const Status read = readTreeBody(cursor, root, 1);
    if (!read) {
        return read.error();
    }
    if (!cursor.empty()) {
        return keel::base::baseError(keel::base::BaseError::Corrupt, "binary state has trailing bytes after the root tree");
    }
    return root;
}

}  // namespace keel::state::binary
