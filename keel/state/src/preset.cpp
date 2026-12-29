#include <keel/state/preset.hpp>

#include <istream>
#include <limits>
#include <ostream>
#include <span>
#include <utility>
#include <vector>

namespace keel::state {

using keel::base::BaseError;
using keel::base::Result;
using keel::base::Status;

namespace {

constexpr std::string_view kFormatKey = "format";
constexpr std::string_view kFormatVersionKey = "formatVersion";
constexpr std::string_view kMetaKey = "meta";
constexpr std::string_view kModulesKey = "modules";
constexpr std::string_view kTagsKey = "tags";

constexpr std::string_view kRelativePathKey = "relativePath";
constexpr std::string_view kPathHintKey = "pathHint";
constexpr std::string_view kContentHashKey = "contentHash";
constexpr std::string_view kEmbeddedKey = "embedded";

/// Clamps a stored int64 into a uint32 field. A preset written by a future build could hold
/// anything; a version number that does not fit is not worth failing a load for.
std::uint32_t toUint32(std::int64_t stored) noexcept
{
    if (stored <= 0) {
        return 0;
    }
    constexpr std::int64_t kMax = static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max());
    return static_cast<std::uint32_t>(stored > kMax ? kMax : stored);
}

Tree metaToTree(const PresetMetadata& meta)
{
    Tree tree;
    tree.set("name", meta.name);
    tree.set("author", meta.author);
    tree.set("description", meta.description);
    tree.set("uuid", meta.uuid);
    Array tags;
    tags.reserve(meta.tags.size());
    for (const std::string& tag : meta.tags) {
        tags.push_back(Value(tag));
    }
    tree.setValue(kTagsKey, Value(std::move(tags)));
    tree.set("productId", meta.productId);
    tree.set("productVersion", static_cast<std::int64_t>(meta.productVersion));
    tree.set("frameworkVersion", static_cast<std::int64_t>(meta.frameworkVersion));
    tree.set("createdUnixTime", meta.createdUnixTime);
    return tree;
}

PresetMetadata metaFromReader(Reader& reader)
{
    PresetMetadata meta;
    meta.name = reader.optional<std::string>("name", std::string());
    meta.author = reader.optional<std::string>("author", std::string());
    meta.description = reader.optional<std::string>("description", std::string());
    meta.uuid = reader.optional<std::string>("uuid", std::string());
    meta.productId = reader.optional<std::string>("productId", std::string());
    meta.productVersion = toUint32(reader.optional<std::int64_t>("productVersion", 0));
    meta.frameworkVersion = toUint32(reader.optional<std::int64_t>("frameworkVersion", 0));
    meta.createdUnixTime = reader.optional<std::int64_t>("createdUnixTime", 0);

    reader.markVisited(kTagsKey);
    if (const Array* tags = reader.tree().findArray(kTagsKey)) {
        meta.tags.reserve(tags->size());
        for (const Value& tag : *tags) {
            if (const std::string* text = tag.asString()) {
                meta.tags.push_back(*text);
            } else {
                reader.diagnostics().typeMismatch(joinPath(reader.path(), kTagsKey), ValueType::String,
                                                  tag.type());
            }
        }
    }
    reader.reportUnknownKeys();
    return meta;
}

Result<std::string> readAll(std::istream& stream)
{
    std::string data;
    std::vector<char> buffer(64 * 1024);
    while (stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) || stream.gcount() > 0) {
        const auto count = static_cast<std::size_t>(stream.gcount());
        if (data.size() + count > kMaxPresetBytes) {
            return keel::base::baseError(keel::base::BaseError::Capacity, "preset stream is larger than kMaxPresetBytes");
        }
        data.append(buffer.data(), count);
        if (!stream) {
            break;
        }
    }
    if (stream.bad()) {
        return keel::base::baseError(keel::base::BaseError::Io, "preset stream failed while reading");
    }
    return data;
}

}  // namespace

Tree presetToTree(const Preset& preset)
{
    Tree tree;
    tree.set(kFormatKey, kPresetFormatId);
    tree.set(kFormatVersionKey, static_cast<std::int64_t>(kPresetFormatVersion));
    tree.setValue(kMetaKey, Value(metaToTree(preset.meta)));
    tree.setValue(kModulesKey, Value(preset.modules));
    return tree;
}

Result<Preset> presetFromTree(const Tree& tree, Diagnostics* diagnostics)
{
    Diagnostics local;
    Diagnostics& reports = diagnostics != nullptr ? *diagnostics : local;

    Reader reader(tree, reports);
    const std::string format = reader.get<std::string>(kFormatKey, std::string());
    if (format != kPresetFormatId) {
        return keel::base::baseError(keel::base::BaseError::Corrupt, "not a keel preset: the format key does not match");
    }
    const std::int64_t formatVersion = reader.get<std::int64_t>(kFormatVersionKey, 0);
    if (formatVersion > static_cast<std::int64_t>(kPresetFormatVersion)) {
        return keel::base::baseError(keel::base::BaseError::VersionTooNew, "preset was written by a newer build of the framework");
    }

    Preset preset;
    Reader metaReader = reader.child(kMetaKey);
    preset.meta = metaFromReader(metaReader);

    reader.markVisited(kModulesKey);
    if (const Tree* modules = tree.findChild(kModulesKey)) {
        preset.modules = *modules;
    } else if (tree.has(kModulesKey)) {
        reports.typeMismatch(std::string(kModulesKey), ValueType::Tree, tree.find(kModulesKey)->type());
    } else {
        reports.missingKey(std::string(kModulesKey));
    }
    reader.reportUnknownKeys();
    return preset;
}

Result<Preset> readPreset(std::istream& stream, Diagnostics* diagnostics)
{
    Result<std::string> data = readAll(stream);
    if (!data) {
        return data.error();
    }
    const std::string& text = data.value();
    const std::span<const std::byte> bytes = std::as_bytes(std::span<const char>(text.data(), text.size()));

    if (binary::looksLikeBinary(bytes)) {
        Result<Tree> tree = binary::decode(bytes);
        if (!tree) {
            return tree.error();
        }
        return presetFromTree(tree.value(), diagnostics);
    }
    if (json::looksLikeJson(text)) {
        Result<Tree> tree = json::decode(text);
        if (!tree) {
            return tree.error();
        }
        return presetFromTree(tree.value(), diagnostics);
    }
    return keel::base::baseError(keel::base::BaseError::Corrupt, "stream is neither a binary nor a json keel preset");
}

Status writePreset(std::ostream& stream, const Preset& preset, bool useBinary)
{
    const Tree tree = presetToTree(preset);
    if (useBinary) {
        const std::vector<std::byte> bytes = binary::encode(tree);
        stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    } else {
        const std::string text = json::encode(tree, true);
        if (text.empty()) {
            return keel::base::baseError(keel::base::BaseError::Unknown, "preset could not be encoded as json");
        }
        stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    if (!stream) {
        return keel::base::baseError(keel::base::BaseError::Io, "preset stream failed while writing");
    }
    return keel::base::Status::success();
}

Tree assetRefToTree(const AssetRef& asset)
{
    Tree tree;
    tree.set(kRelativePathKey, asset.relativePath);
    tree.set(kPathHintKey, asset.pathHint);
    tree.set(kContentHashKey, static_cast<std::int64_t>(asset.contentHash));
    if (asset.embedded.has_value()) {
        tree.set(kEmbeddedKey, *asset.embedded);
    }
    return tree;
}

AssetRef assetRefFromTree(const Tree& tree, Diagnostics* diagnostics)
{
    Diagnostics local;
    Diagnostics& reports = diagnostics != nullptr ? *diagnostics : local;

    AssetRef asset;
    Reader reader(tree, reports);
    asset.relativePath = reader.get<std::string>(kRelativePathKey, std::string());
    asset.pathHint = reader.optional<std::string>(kPathHintKey, std::string());
    asset.contentHash = static_cast<std::uint64_t>(reader.optional<std::int64_t>(kContentHashKey, 0));
    reader.markVisited(kEmbeddedKey);
    if (const Value* embedded = tree.find(kEmbeddedKey)) {
        if (const Blob* blob = embedded->asBlob()) {
            asset.embedded = *blob;
        } else {
            reports.typeMismatch(std::string(kEmbeddedKey), ValueType::Blob, embedded->type());
        }
    }
    reader.reportUnknownKeys();
    return asset;
}

}  // namespace keel::state
