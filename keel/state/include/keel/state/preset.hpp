#pragma once

// The preset envelope: metadata plus one tree per module, and the stream I/O around it
// (docs/architecture/07, part C, "Presets").
//
// This module performs no file I/O of its own: the caller opens the stream and this code
// reads or writes it (document 02, "state does not do"). Streams must be opened in BINARY
// mode even for the JSON form — a text-mode stream on Windows rewrites newlines, which
// changes bytes inside JSON strings.
//
// Thread role: message thread only. Reading a preset allocates and blocks on I/O; nothing
// here is real-time safe.

#include <keel/state/binary_codec.hpp>
#include <keel/state/diagnostics.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/state/tree.hpp>

#include <keel/base/result.hpp>

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace keel::state {

/// Everything about a preset that is not module state.
struct PresetMetadata {
    std::string name;
    std::string author;
    std::string description;
    std::string uuid;
    std::vector<std::string> tags;
    std::string productId;
    std::uint32_t productVersion = 0;
    std::uint32_t frameworkVersion = 0;
    std::int64_t createdUnixTime = 0;
};

/// Metadata plus one child tree per moduleId, each holding `version` and the module's
/// payload (see serializable.h).
struct Preset {
    PresetMetadata meta;
    Tree modules;
};

/// Samples and other files a preset needs.
///
/// `relativePath` is resolved against the product's asset roots and is what a portable
/// preset relies on; `pathHint` is where the file was when the preset was saved and may be
/// stale; `contentHash` identifies the content when the file has moved or been renamed.
/// Small assets may travel inside the preset in `embedded`.
struct AssetRef {
    std::string relativePath;
    std::string pathHint;
    std::uint64_t contentHash = 0;
    std::optional<Blob> embedded;
};

/// Envelope identity, written as the "format" key.
inline constexpr std::string_view kPresetFormatId = "keel-preset";

/// Envelope layout version, written as "formatVersion". A preset with a higher one reads
/// back as VersionTooNew: the envelope, unlike a module tree, has no migration chain.
inline constexpr std::uint32_t kPresetFormatVersion = 1;

/// Largest document readPreset() will pull out of a stream (256 MiB). A stream longer than
/// this returns OutOfCapacity instead of consuming memory without bound.
inline constexpr std::size_t kMaxPresetBytes = std::size_t{256} * 1024 * 1024;

/// Builds the envelope tree: format, formatVersion, meta, modules — in that order.
[[nodiscard]] Tree presetToTree(const Preset& preset);

/// Reads an envelope tree. Errors: Corrupt when "format" is missing or is not
/// kPresetFormatId, VersionTooNew when "formatVersion" is higher than this build knows.
/// Everything else is lenient: missing metadata takes defaults and unknown keys are
/// reported through `diagnostics` (when given) and ignored.
[[nodiscard]] keel::base::Result<Preset> presetFromTree(const Tree& tree, Diagnostics* diagnostics = nullptr);

/// Reads a whole stream and decodes it, detecting the format from the leading bytes: the
/// binary signature ("KLST") selects the binary codec, an opening '{' (after optional
/// whitespace or a UTF-8 BOM) selects JSON, anything else is Corrupt.
///
/// The stream must be opened in binary mode. Errors: Io (the stream failed),
/// OutOfCapacity (longer than kMaxPresetBytes), plus whatever the codec and
/// presetFromTree() report.
[[nodiscard]] keel::base::Result<Preset> readPreset(std::istream& stream, Diagnostics* diagnostics = nullptr);

/// Writes `preset` as pretty JSON, or as the compact binary form when `binary` is true.
/// Returns Io when the stream reports a failure, Internal if encoding produced nothing.
[[nodiscard]] keel::base::Status writePreset(std::ostream& stream, const Preset& preset, bool useBinary);

/// AssetRef as a tree: relativePath, pathHint, contentHash and, when present, embedded.
/// contentHash is stored as an int64 holding the same 64 bits.
[[nodiscard]] Tree assetRefToTree(const AssetRef& asset);

/// Reads what assetRefToTree() wrote. Missing keys take defaults and are reported through
/// `diagnostics` when given; it never fails.
[[nodiscard]] AssetRef assetRefFromTree(const Tree& tree, Diagnostics* diagnostics = nullptr);

}  // namespace keel::state
