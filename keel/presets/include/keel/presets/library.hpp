#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/processor/instance.hpp>
#include <keel/state/preset.hpp>
#include <keel/state/tree.hpp>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// Presets for products (docs/PRESETS.md, ADR-0022): a product's factory presets (bytes embedded
// through `keel embed`) and the user's presets (files under the per-user data directory), loaded
// into and saved from a processor::Instance with StateContext::Preset. A preset file is the
// keel-preset envelope (keel/state/preset.hpp: metadata plus the instance's state tree as its
// module trees) as pretty JSON, so that it diffs and travels; the binary envelope and a bare state
// tree (what Instance::saveBytes writes) load as well. Threads: Control only; everything here
// allocates and touches files.

namespace keel::presets {

inline constexpr std::string_view kFileExtension = ".keelpreset";

enum class Origin : std::uint8_t { Factory, User };

/// A preset embedded in the product: its display name, a category and the file's bytes, all with
/// static storage (a `keel embed` table).
struct FactoryPreset {
    std::string_view name;
    std::string_view category;
    std::span<const std::byte> bytes;
};

/// A FactoryPreset from a `keel embed` entry: the resource name without its extension names it.
[[nodiscard]] FactoryPreset factoryPreset(std::string_view resourceName, const unsigned char* data, std::size_t size,
                                          std::string_view category = {}) noexcept;
/// The entry named `name` in a table, or nullptr.
[[nodiscard]] const FactoryPreset* findFactoryPreset(std::span<const FactoryPreset> table, std::string_view name) noexcept;

/// A product's factory presets as a function: adapters' definitions and the app's Product carry
/// one (or null) so that hosts can browse and load them (docs/PRESETS.md §3).
using FactoryPresetsFn = std::span<const FactoryPreset> (*)();

/// A model that ships factory presets: `static std::span<const FactoryPreset> factoryPresets()`.
template <class M>
concept PresetProvidingModel = requires {
    { M::factoryPresets() } -> std::same_as<std::span<const FactoryPreset>>;
};

/// The model's factory-preset function, or null for a model without presets.
template <class M>
[[nodiscard]] constexpr FactoryPresetsFn factoryPresetsOf() noexcept {
    if constexpr (PresetProvidingModel<M>) {
        return &M::factoryPresets;
    } else {
        return nullptr;
    }
}

/// The program table a state on one engine version recalls (ADR-0054; Chaos Engine's ask of 2026-11-13).
/// A program is a factory preset, and a preset plays on the engine version it was saved with: an older
/// project whose host recalls a program by number therefore moved to the newest engine and changed its sound.
/// A model whose product plays more than one engine version may keep its programs as they were for each:
/// `static std::span<const FactoryPreset> factoryPresetsOnEngine(std::uint32_t engine)`. factoryPresets()
/// still names the programs a host lists, so the tables should keep its order; an index the table for an
/// older engine does not have falls back to the newest program at that index.
using EngineFactoryPresetsFn = std::span<const FactoryPreset> (*)(std::uint32_t engine);

template <class M>
concept EnginePresetProvidingModel = requires(std::uint32_t engine) {
    { M::factoryPresetsOnEngine(engine) } -> std::same_as<std::span<const FactoryPreset>>;
};

/// The model's per-engine program tables, or null for a model that keeps one table.
template <class M>
[[nodiscard]] constexpr EngineFactoryPresetsFn engineFactoryPresetsOf() noexcept {
    if constexpr (EnginePresetProvidingModel<M>) {
        return &M::factoryPresetsOnEngine;
    } else {
        return nullptr;
    }
}

/// The program `index` recalls for a state on `engine`: from `onEngine`'s table for that engine when the
/// model keeps one and it has the index, from `current`'s otherwise; null when neither has it.
[[nodiscard]] const FactoryPreset* programOnEngine(FactoryPresetsFn current, EngineFactoryPresetsFn onEngine,
                                                   std::uint32_t engine, std::size_t index) noexcept;

/// One preset of a Library. Categories are tags (docs/PRESETS.md §1): `category` is the first
/// tag that is not an origin word ("Factory", "User"), else, for a factory preset, its table's
/// category; `tags` and `author` come from the envelope (a bare tree has none).
struct Entry {
    std::string name; ///< factory presets: the table's name; user presets: the file's name
    std::string category;
    std::string author;
    std::vector<std::string> tags;
    std::string path; ///< user presets: the file; factory presets: empty
    Origin origin = Origin::User;
};

/// The display category for these tags: the first tag that is not an origin word ("Factory",
/// "User", case-insensitively), else `fallback` unless it is an origin word too.
[[nodiscard]] std::string categoryOf(std::span<const std::string> tags, std::string_view fallback = {});
/// Whether an entry passes a search: every whitespace-separated word of `text` occurs, case-
/// insensitively, in the name, the category, a tag or the author; an empty `category` admits every
/// entry, else it must equal the entry's category or one of its tags, case-insensitively.
[[nodiscard]] bool matches(const Entry& entry, std::string_view text, std::string_view category = {}) noexcept;

/// What a preset's bytes hold: the envelope's metadata (defaults for a bare tree) and the state.
struct Decoded {
    state::PresetMetadata meta;
    state::Tree modules;
};

/// Decodes JSON or binary bytes: a keel-preset envelope or a bare state tree. Errors: Corrupt,
/// VersionTooNew, plus the codecs' own.
[[nodiscard]] base::Result<Decoded> decode(std::span<const std::byte> bytes);

/// Loads preset bytes into the instance (StateContext::Preset: parameters as one batch, the
/// model's state through its migrations; the host is asked to rescan values). The state is clean
/// afterwards.
[[nodiscard]] base::Status loadBytes(processor::Instance& instance, std::span<const std::byte> bytes);
/// Reads and loads a preset file.
[[nodiscard]] base::Status loadFile(const base::NonRealtime& nrt, processor::Instance& instance, const char* path);

/// Metadata for a preset saved from `instance`: the spec's id and version, the framework version
/// and the current time, with the given name, author, description and tags.
[[nodiscard]] state::PresetMetadata metadataFor(const processor::Instance& instance, std::string_view name,
                                                std::string_view author = {}, std::string_view description = {},
                                                std::span<const std::string> tags = {});
/// The instance's preset state as a keel-preset envelope, pretty JSON.
[[nodiscard]] std::string encode(processor::Instance& instance, const state::PresetMetadata& meta);

/// The per-user application data directory: %APPDATA% on Windows, ~/Library/Application Support
/// on macOS, $XDG_DATA_HOME or ~/.local/share elsewhere; empty when the environment lacks it.
/// Every path this file takes or returns is UTF-8 (keel/base/path.hpp), whatever code page the host
/// runs the process in.
[[nodiscard]] std::string userDataDirectory();
/// <userDataDirectory>/<vendor>/<product>/Presets, the names made safe for a path; empty without
/// a data directory.
[[nodiscard]] std::string defaultUserDirectory(std::string_view vendor, std::string_view product);
/// <userDataDirectory>/<vendor>/<product>/Factory: where hosts find the product's factory presets
/// as files (the CLAP provider installs the embedded ones there); empty without a data directory.
[[nodiscard]] std::string defaultFactoryDirectory(std::string_view vendor, std::string_view product);
/// A file name (without extension) from a preset name: characters outside letters, digits, space,
/// '-', '_' and '.' become '_', the ends are trimmed, and an empty result is "Preset".
[[nodiscard]] std::string safeFileName(std::string_view name);

/// A product's presets for one instance: the factory entries in their order, then the user
/// directory's files sorted by name. `current()` is the entry last loaded or saved, until the product
/// replaces the sound and detaches it; `modified()`
/// says whether a person has edited since (the control bridge's dirty flag), and `matchesCurrent()`
/// whether the sound is still the current preset's, whoever has changed what.
class Library {
public:
    struct Config {
        std::span<const FactoryPreset> factory{};
        std::string userDirectory;       ///< empty: defaultUserDirectory(spec.vendor, spec.name)
        bool createUserDirectory = true; ///< create the user directory when it is missing
    };

    Library(const base::NonRealtime& nrt, processor::Instance& instance, Config config);

    /// Re-lists the user directory; the current entry is kept by identity. Errors: Io when the
    /// directory cannot be listed (the factory entries stay).
    base::Status rescan();
    [[nodiscard]] std::span<const Entry> entries() const noexcept { return entries_; }
    /// The distinct categories of the entries, sorted without regard to case (for a filter).
    [[nodiscard]] std::vector<std::string> categories() const;
    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
    [[nodiscard]] std::optional<std::size_t> current() const noexcept { return current_; }
    [[nodiscard]] const Entry* currentEntry() const noexcept;
    /// Whether a person has edited the state since the last load or save: the control bridge's dirty
    /// flag, which also tells the host its project changed. The host's automation never sets it, and
    /// neither does a model that changes its own state without telling the bridge (docs/PRESETS.md §4).
    [[nodiscard]] bool modified() const noexcept;
    /// Whether the instance holds the sound the current preset had when this library last loaded or
    /// saved it: the state a preset of it holds (StateContext::Preset: the parameters a preset carries,
    /// the model's own state, the engine version), compared with what the load left or the save wrote.
    /// Whoever has changed what since - a person, the host's automation, the model, an engine change -
    /// it is false, and false with no current preset. What KEEP asks before it calls a sound kept
    /// already (docs/PRESETS.md §4). Control role; it saves the state to compare it, so it allocates.
    [[nodiscard]] bool matchesCurrent() const;
    [[nodiscard]] const std::string& userDirectory() const noexcept { return userDirectory_; }
    [[nodiscard]] processor::Instance& instance() noexcept { return *instance_; }

    /// Loads an entry; it becomes current. Errors: InvalidArgument for a bad index, else the
    /// file's or codec's.
    base::Status load(std::size_t index);
    /// The entry after / before the current one, wrapping; the first / last without a current one.
    base::Status next();
    base::Status previous();
    /// Saves the state as a new user preset (a unique file name from `name`) with the given author,
    /// description and tags; it becomes current. Errors: Unsupported without a user directory, Io
    /// when the file cannot be written.
    base::Result<std::size_t> saveAs(std::string_view name, std::string_view author = {},
                                     std::string_view description = {}, std::span<const std::string> tags = {});
    /// The same, except that it never writes over a file. saveAs takes the current preset's own
    /// file when `name` is that preset's name; this takes the next free name ("<name> 2"), so what
    /// it saves is always a preset of its own (the preset bar's KEEP). Errors as saveAs.
    base::Result<std::size_t> saveNew(std::string_view name, std::string_view author = {},
                                      std::string_view description = {}, std::span<const std::string> tags = {});
    /// Overwrites the current user preset, keeping the file's author, description and tags; a
    /// factory or no current preset is saved as a copy named "<name> copy" ("Preset" without a
    /// current one), a factory copy carrying the factory preset's tags and category.
    base::Result<std::size_t> save();
    /// Deletes a user preset's file. Errors: InvalidArgument for a factory preset or a bad index.
    base::Status remove(std::size_t index);
    /// Renames a user preset: the envelope's name changes and the file moves to a safe, unique
    /// name; a current preset stays current. Returns the new index. Errors: InvalidArgument for a
    /// factory preset or a bad index, Io when the file cannot be rewritten or moved.
    base::Result<std::size_t> rename(std::size_t index, std::string_view name);
    /// Rewrites a user preset's tags (the first is its category; M34): the envelope changes, the
    /// file stays where it is, a current preset stays current. Returns the entry's index. Errors:
    /// InvalidArgument for a factory preset or a bad index, Io when the file cannot be rewritten.
    base::Result<std::size_t> retag(std::size_t index, std::span<const std::string> tags);
    /// Forgets the current preset: the product has replaced the sound with one that is no preset's, as
    /// High Wired Nerves' GENERATE and its steps through the session's history do. Afterwards there is
    /// no current entry, so the preset bar reads "(no preset)", Save writes a new preset instead of over
    /// the one that was current, and KEEP keeps the new sound. The entries, the files and modified() are
    /// untouched; the change is announced. Control role.
    void detach();

    /// Called after the current entry or the list changed (UI thread).
    void setOnChange(std::function<void()> callback) { onChange_ = std::move(callback); }

private:
    base::Result<std::size_t> write(const std::string& path, const state::PresetMetadata& meta);
    /// A free file path in the user directory from a preset name; `keepPath` (an existing file of
    /// the same preset) counts as free.
    [[nodiscard]] std::string uniquePath(std::string_view name, std::string_view keepPath) const;
    [[nodiscard]] std::optional<std::size_t> indexOfPath(std::string_view path) const noexcept;
    void notify();

    /// What a file's envelope said the last time it was read, keyed by path; re-read when the
    /// file's write time changed, so a rescan of an unchanged directory opens no file.
    struct FileMeta {
        std::int64_t writeTime = 0;
        std::string author;
        std::vector<std::string> tags;
    };

    const base::NonRealtime* nrt_;
    processor::Instance* instance_;
    std::vector<FactoryPreset> factory_;
    std::vector<FileMeta> factoryMeta_; ///< decoded once: the table never changes
    std::unordered_map<std::string, FileMeta> fileMeta_;
    std::string userDirectory_;
    std::vector<Entry> entries_;
    std::optional<std::size_t> current_;
    /// The state the current preset had when this library last loaded or saved it, as a preset holds it:
    /// what matchesCurrent() compares the sound with. load() and every save set it with current_; a
    /// rename or a retag keeps both, since the preset's sound stays what it was.
    std::optional<state::Tree> currentState_;
    std::function<void()> onChange_;
};

} // namespace keel::presets
