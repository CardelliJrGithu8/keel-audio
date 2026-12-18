#include <keel/state/json_codec.hpp>

// yyjson is a PRIVATE dependency of this translation unit (keel/state/module.cmake,
// docs/DEPENDENCIES.md): it appears here and nowhere else, so it never reaches a public header or
// a consumer. It reports failures by return value; every one of them leaves as a base::Result.
#include <yyjson.h>

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace keel::state::json {

using base::BaseError;
using base::Result;
using base::Status;

namespace {

// --- base64 ------------------------------------------------------------------------------

constexpr std::string_view kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64Encode(std::span<const std::byte> bytes) {
    std::string out;
    out.reserve(((bytes.size() + 2) / 3) * 4);
    std::size_t index = 0;
    while (index + 3 <= bytes.size()) {
        const std::uint32_t group = (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[index])) << 16) |
                                    (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[index + 1])) << 8) |
                                    static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[index + 2]));
        out.push_back(kAlphabet[(group >> 18) & 0x3Fu]);
        out.push_back(kAlphabet[(group >> 12) & 0x3Fu]);
        out.push_back(kAlphabet[(group >> 6) & 0x3Fu]);
        out.push_back(kAlphabet[group & 0x3Fu]);
        index += 3;
    }
    const std::size_t left = bytes.size() - index;
    if (left == 1) {
        const std::uint32_t group = static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[index])) << 16;
        out.push_back(kAlphabet[(group >> 18) & 0x3Fu]);
        out.push_back(kAlphabet[(group >> 12) & 0x3Fu]);
        out.push_back('=');
        out.push_back('=');
    } else if (left == 2) {
        const std::uint32_t group = (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[index])) << 16) |
                                    (static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[index + 1])) << 8);
        out.push_back(kAlphabet[(group >> 18) & 0x3Fu]);
        out.push_back(kAlphabet[(group >> 12) & 0x3Fu]);
        out.push_back(kAlphabet[(group >> 6) & 0x3Fu]);
        out.push_back('=');
    }
    return out;
}

/// Strict: the length must be a multiple of four, padding may only be the last one or two
/// characters, and every other character must be in the alphabet.
bool base64Decode(std::string_view text, std::vector<std::byte>& out) {
    out.clear();
    if (text.size() % 4 != 0) {
        return false;
    }
    if (text.empty()) {
        return true;
    }
    std::size_t padding = 0;
    if (text[text.size() - 1] == '=') {
        padding = text[text.size() - 2] == '=' ? 2 : 1;
    }
    out.reserve((text.size() / 4) * 3);
    for (std::size_t group = 0; group < text.size(); group += 4) {
        std::uint32_t bits = 0;
        const bool lastGroup = group + 4 == text.size();
        for (std::size_t i = 0; i < 4; ++i) {
            const char character = text[group + i];
            if (lastGroup && padding > 0 && i >= 4 - padding) {
                if (character != '=') {
                    return false;
                }
                bits <<= 6;
                continue;
            }
            const std::size_t position = kAlphabet.find(character);
            if (position == std::string_view::npos) {
                return false;
            }
            bits = (bits << 6) | static_cast<std::uint32_t>(position);
        }
        out.push_back(static_cast<std::byte>((bits >> 16) & 0xFFu));
        if (!(lastGroup && padding >= 2)) {
            out.push_back(static_cast<std::byte>((bits >> 8) & 0xFFu));
        }
        if (!(lastGroup && padding >= 1)) {
            out.push_back(static_cast<std::byte>(bits & 0xFFu));
        }
    }
    return true;
}

// --- UTF-8 -------------------------------------------------------------------------------

/// Length of the well-formed UTF-8 sequence starting at `index`, or 0 when the bytes there are
/// not one. Strict: rejects overlong encodings, surrogates and anything above U+10FFFF.
std::size_t utf8SequenceLength(std::string_view text, std::size_t index) noexcept {
    const auto first = static_cast<std::uint8_t>(text[index]);
    if (first < 0x80u) {
        return 1;
    }
    std::size_t length = 0;
    std::uint32_t code = 0;
    if ((first & 0xE0u) == 0xC0u) {
        length = 2;
        code = first & 0x1Fu;
    } else if ((first & 0xF0u) == 0xE0u) {
        length = 3;
        code = first & 0x0Fu;
    } else if ((first & 0xF8u) == 0xF0u) {
        length = 4;
        code = first & 0x07u;
    } else {
        return 0;
    }
    if (index + length > text.size()) {
        return 0;
    }
    for (std::size_t i = 1; i < length; ++i) {
        const auto continuation = static_cast<std::uint8_t>(text[index + i]);
        if ((continuation & 0xC0u) != 0x80u) {
            return 0;
        }
        code = (code << 6) | (continuation & 0x3Fu);
    }
    if ((length == 2 && code < 0x80u) || (length == 3 && code < 0x800u) || (length == 4 && code < 0x10000u)) {
        return 0;
    }
    if (code > 0x10FFFFu || (code >= 0xD800u && code <= 0xDFFFu)) {
        return 0;
    }
    return length;
}

/// A string this accepts is one the serializer can write unchanged.
bool isValidUtf8(std::string_view text) noexcept {
    std::size_t index = 0;
    while (index < text.size()) {
        const std::size_t length = utf8SequenceLength(text, index);
        if (length == 0) {
            return false;
        }
        index += length;
    }
    return true;
}

/// Copies `text`, replacing every byte that does not start a well-formed sequence with U+FFFD.
/// Used for keys, which the format cannot tag (string values are tagged instead).
std::string replaceInvalidUtf8(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    std::size_t index = 0;
    while (index < text.size()) {
        const std::size_t length = utf8SequenceLength(text, index);
        if (length == 0) {
            out.append("\xEF\xBF\xBD");
            ++index;
        } else {
            out.append(text.substr(index, length));
            index += length;
        }
    }
    return out;
}

std::span<const std::byte> asBytes(std::string_view text) noexcept {
    return std::as_bytes(std::span<const char>(text.data(), text.size()));
}

// --- encoding ----------------------------------------------------------------------------

bool isNegativeZero(double value) noexcept {
    return value == 0.0 && std::signbit(value);
}

/// Builds the yyjson document for a tree. Strings owned by the tree are referenced, everything
/// built here (base64, number text, sanitised keys) is copied into the document.
class Writer {
public:
    explicit Writer(yyjson_mut_doc* doc) noexcept : doc_(doc) {}

    yyjson_mut_val* treeBody(const Tree& tree, std::size_t level) {
        yyjson_mut_val* object = yyjson_mut_obj(doc_);
        bool needsEscape = false;
        for (std::size_t i = 0; i < tree.size(); ++i) {
            const std::string_view key = tree.keyAt(i);
            if (!key.empty() && key.front() == '$') {
                needsEscape = true;
            }
            yyjson_mut_val* keyValue = nullptr;
            if (isValidUtf8(key)) {
                keyValue = yyjson_mut_strn(doc_, key.data(), key.size());
            } else {
                const std::string replaced = replaceInvalidUtf8(key);
                keyValue = yyjson_mut_strncpy(doc_, replaced.data(), replaced.size());
            }
            yyjson_mut_obj_add(object, keyValue, value(tree.valueAt(i), level));
        }
        if (!needsEscape) {
            return object;
        }
        return tagged(kTreeTag, object);
    }

    yyjson_mut_val* value(const Value& item, std::size_t level) {
        // A container at the nesting limit becomes null, exactly as in the binary codec: writing
        // an empty container instead would produce a document this module's decoder rejects.
        if ((item.type() == ValueType::Array || item.type() == ValueType::Tree) && level >= kMaxNestingDepth) {
            return yyjson_mut_null(doc_);
        }
        switch (item.type()) {
        case ValueType::Null:
            return yyjson_mut_null(doc_);
        case ValueType::Bool:
            return yyjson_mut_bool(doc_, *item.asBool());
        case ValueType::Int:
            return yyjson_mut_sint(doc_, *item.asInt());
        case ValueType::Double:
            return number(*item.asDouble());
        case ValueType::String: {
            const std::string& stored = *item.asString();
            if (isValidUtf8(stored)) {
                return yyjson_mut_strn(doc_, stored.data(), stored.size());
            }
            return tagged(kBytesTag, copied(base64Encode(asBytes(stored))));
        }
        case ValueType::Blob:
            return tagged(kBlobTag, copied(base64Encode(item.asBlob()->bytes())));
        case ValueType::Array: {
            yyjson_mut_val* array = yyjson_mut_arr(doc_);
            for (const Value& element : *item.asArray()) {
                yyjson_mut_arr_append(array, value(element, level + 1));
            }
            return array;
        }
        case ValueType::Tree:
            return treeBody(*item.asTree(), level + 1);
        }
        return yyjson_mut_null(doc_);
    }

private:
    /// Doubles are spelled by the framework, not the library, so that the text is the same on
    /// every platform: the shortest round-tripping form, always with a fraction or an exponent
    /// (1.0, 0.5, 1e+300). The values JSON cannot spell are tagged.
    yyjson_mut_val* number(double stored) {
        if (std::isnan(stored) || std::isinf(stored) || isNegativeZero(stored)) {
            const char* text = "nan";
            if (std::isinf(stored)) {
                text = stored > 0.0 ? "inf" : "-inf";
            } else if (isNegativeZero(stored)) {
                text = "-0";
            }
            return tagged(kDoubleTag, yyjson_mut_str(doc_, text));
        }
        char buffer[32];
        const auto [end, error] = std::to_chars(buffer, buffer + sizeof(buffer), stored);
        if (error != std::errc{}) {
            return yyjson_mut_null(doc_);
        }
        std::string text(buffer, static_cast<std::size_t>(end - buffer));
        if (text.find_first_of(".eE") == std::string::npos) {
            text += ".0";
        }
        return yyjson_mut_rawncpy(doc_, text.data(), text.size());
    }

    yyjson_mut_val* copied(const std::string& text) { return yyjson_mut_strncpy(doc_, text.data(), text.size()); }

    yyjson_mut_val* tagged(std::string_view tag, yyjson_mut_val* payload) {
        yyjson_mut_val* object = yyjson_mut_obj(doc_);
        yyjson_mut_obj_add(object, yyjson_mut_strn(doc_, tag.data(), tag.size()), payload);
        return object;
    }

    yyjson_mut_doc* doc_;
};

// --- decoding ----------------------------------------------------------------------------

const char* const kTooDeep = "json state nests deeper than the format allows";

/// Counts bracket nesting outside string literals. Runs before parsing so that a hostile document
/// never becomes a deep tree (whose destructor would recurse just as deeply).
bool textDepthWithin(std::string_view text, std::size_t limit) noexcept {
    std::size_t depth = 0;
    bool inString = false;
    bool escaped = false;
    for (const char character : text) {
        if (inString) {
            if (escaped) {
                escaped = false;
            } else if (character == '\\') {
                escaped = true;
            } else if (character == '"') {
                inString = false;
            }
            continue;
        }
        if (character == '"') {
            inString = true;
        } else if (character == '{' || character == '[') {
            ++depth;
            if (depth > limit) {
                return false;
            }
        } else if ((character == '}' || character == ']') && depth > 0) {
            --depth;
        }
    }
    return true;
}

std::string_view stringOf(yyjson_val* node) noexcept {
    return std::string_view(yyjson_get_str(node), yyjson_get_len(node));
}

Status decodeValue(yyjson_val* node, Value& out, std::size_t level);

Status decodeTreeBody(yyjson_val* object, Tree& out, std::size_t level) {
    yyjson_obj_iter iter;
    yyjson_obj_iter_init(object, &iter);
    while (yyjson_val* key = yyjson_obj_iter_next(&iter)) {
        const std::string_view keyText = stringOf(key);
        if (keyText.empty()) {
            return base::baseError(BaseError::Corrupt, "json state contains an empty key");
        }
        Value value;
        const Status read = decodeValue(yyjson_obj_iter_get_val(key), value, level);
        if (!read.ok()) {
            return read;
        }
        out.setValue(keyText, std::move(value)); // a repeated key keeps its last occurrence
    }
    return Status::success();
}

/// Reads a tagged one-key object, or reports that this object is an ordinary tree.
/// `handled` says whether the node was a tag.
Status decodeTagged(yyjson_val* object, Value& out, std::size_t level, bool& handled) {
    handled = false;
    if (yyjson_obj_size(object) != 1) {
        return Status::success();
    }
    yyjson_obj_iter iter;
    yyjson_obj_iter_init(object, &iter);
    yyjson_val* keyNode = yyjson_obj_iter_next(&iter);
    const std::string_view key = stringOf(keyNode);
    yyjson_val* payload = yyjson_obj_iter_get_val(keyNode);

    if (key == kBlobTag || key == kBytesTag) {
        if (!yyjson_is_str(payload)) {
            return Status::success(); // not a tag after all: an ordinary tree with that one key
        }
        std::vector<std::byte> bytes;
        if (!base64Decode(stringOf(payload), bytes)) {
            return base::baseError(BaseError::Corrupt, "json state contains invalid base64");
        }
        handled = true;
        if (key == kBlobTag) {
            out = Value(Blob(std::move(bytes)));
        } else {
            std::string text;
            text.resize(bytes.size());
            for (std::size_t i = 0; i < bytes.size(); ++i) {
                text[i] = static_cast<char>(std::to_integer<unsigned char>(bytes[i]));
            }
            out = Value(std::move(text));
        }
        return Status::success();
    }

    if (key == kDoubleTag) {
        if (yyjson_is_num(payload)) {
            handled = true;
            out = Value(yyjson_get_num(payload));
            return Status::success();
        }
        if (!yyjson_is_str(payload)) {
            return Status::success();
        }
        const std::string_view text = stringOf(payload);
        handled = true;
        if (text == "nan") {
            out = Value(std::numeric_limits<double>::quiet_NaN());
        } else if (text == "inf") {
            out = Value(std::numeric_limits<double>::infinity());
        } else if (text == "-inf") {
            out = Value(-std::numeric_limits<double>::infinity());
        } else if (text == "-0") {
            out = Value(-0.0);
        } else {
            return base::baseError(BaseError::Corrupt, "json state contains an unknown $double form");
        }
        return Status::success();
    }

    if (key == kTreeTag) {
        if (!yyjson_is_obj(payload)) {
            return Status::success();
        }
        if (level >= kMaxNestingDepth) {
            return base::baseError(BaseError::Corrupt, kTooDeep);
        }
        handled = true;
        Tree child;
        const Status read = decodeTreeBody(payload, child, level + 1);
        if (!read.ok()) {
            return read;
        }
        out = Value(std::move(child));
        return Status::success();
    }
    return Status::success();
}

Status decodeValue(yyjson_val* node, Value& out, std::size_t level) {
    if (yyjson_is_null(node)) {
        out = Value();
        return Status::success();
    }
    if (yyjson_is_bool(node)) {
        out = Value(yyjson_get_bool(node));
        return Status::success();
    }
    // Numbers by literal shape: a fraction or an exponent makes a double, anything else an
    // integer. A literal the parser could only hold unsigned and above INT64_MAX becomes a double
    // (documented as lossy on the way in; this codec never writes one).
    if (yyjson_is_real(node)) {
        out = Value(yyjson_get_real(node));
        return Status::success();
    }
    if (yyjson_is_uint(node)) {
        const std::uint64_t stored = yyjson_get_uint(node);
        if (stored <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            out = Value(static_cast<std::int64_t>(stored));
        } else {
            out = Value(static_cast<double>(stored));
        }
        return Status::success();
    }
    if (yyjson_is_sint(node)) {
        out = Value(yyjson_get_sint(node));
        return Status::success();
    }
    if (yyjson_is_str(node)) {
        out = Value(std::string(stringOf(node)));
        return Status::success();
    }
    if (yyjson_is_arr(node)) {
        if (level >= kMaxNestingDepth) {
            return base::baseError(BaseError::Corrupt, kTooDeep);
        }
        Array elements;
        elements.reserve(yyjson_arr_size(node));
        yyjson_arr_iter iter;
        yyjson_arr_iter_init(node, &iter);
        while (yyjson_val* element = yyjson_arr_iter_next(&iter)) {
            Value decoded;
            const Status read = decodeValue(element, decoded, level + 1);
            if (!read.ok()) {
                return read;
            }
            elements.push_back(std::move(decoded));
        }
        out = Value(std::move(elements));
        return Status::success();
    }
    if (yyjson_is_obj(node)) {
        bool handled = false;
        const Status tagged = decodeTagged(node, out, level, handled);
        if (!tagged.ok()) {
            return tagged;
        }
        if (handled) {
            return Status::success();
        }
        if (level >= kMaxNestingDepth) {
            return base::baseError(BaseError::Corrupt, kTooDeep);
        }
        Tree child;
        const Status read = decodeTreeBody(node, child, level + 1);
        if (!read.ok()) {
            return read;
        }
        out = Value(std::move(child));
        return Status::success();
    }
    return base::baseError(BaseError::Corrupt, "json state contains an unsupported node");
}

bool startsWithBom(std::string_view text) noexcept {
    return text.size() >= 3 && static_cast<std::uint8_t>(text[0]) == 0xEFu &&
           static_cast<std::uint8_t>(text[1]) == 0xBBu && static_cast<std::uint8_t>(text[2]) == 0xBFu;
}

} // namespace

std::string encode(const Tree& tree, bool pretty) {
    yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
    if (doc == nullptr) {
        // Only allocation failure gets here. An empty string is not valid JSON, so a caller that
        // writes it out and reads it back gets a clear error instead of empty state.
        return std::string();
    }
    yyjson_mut_doc_set_root(doc, Writer(doc).treeBody(tree, 1));
    std::size_t length = 0;
    char* text = yyjson_mut_write_opts(doc, pretty ? YYJSON_WRITE_PRETTY_TWO_SPACES : YYJSON_WRITE_NOFLAG, nullptr,
                                       &length, nullptr);
    std::string result;
    if (text != nullptr) {
        result.assign(text, length);
        std::free(text); // NOLINT(cppcoreguidelines-no-malloc): the library allocates with malloc
    }
    yyjson_mut_doc_free(doc);
    return result;
}

bool looksLikeJson(std::string_view text) noexcept {
    std::size_t index = startsWithBom(text) ? 3 : 0;
    while (index < text.size()) {
        const char character = text[index];
        if (character != ' ' && character != '\t' && character != '\n' && character != '\r') {
            return character == '{';
        }
        ++index;
    }
    return false;
}

Result<Tree> decode(std::string_view text) {
    if (startsWithBom(text)) {
        text.remove_prefix(3);
    }
    if (!textDepthWithin(text, kMaxTextDepth)) {
        return base::baseError(BaseError::Corrupt, kTooDeep);
    }

    // Strict parse: no comments, trailing commas, NaN/Infinity literals, invalid UTF-8 or
    // unescaped control characters, and nothing after the document.
    yyjson_doc* document = yyjson_read(text.data(), text.size(), YYJSON_READ_NOFLAG);
    if (document == nullptr) {
        return base::baseError(BaseError::Corrupt, "json state is not well-formed json");
    }
    yyjson_val* root = yyjson_doc_get_root(document);
    if (root == nullptr || !yyjson_is_obj(root)) {
        yyjson_doc_free(document);
        return base::baseError(BaseError::Corrupt, "the root of a json state document must be an object");
    }

    Value rootValue;
    const Status read = decodeValue(root, rootValue, 0);
    yyjson_doc_free(document);
    if (!read.ok()) {
        return read.error();
    }
    Tree* tree = rootValue.asTree();
    if (tree == nullptr) {
        return base::baseError(BaseError::Corrupt, "the root of a json state document must be a tree");
    }
    return std::move(*tree);
}

} // namespace keel::state::json
