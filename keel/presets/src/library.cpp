#include <keel/presets/library.hpp>

#include <keel/base/file.hpp>
#include <keel/base/path.hpp>
#include <keel/base/platform.hpp>
#include <keel/state/binary_codec.hpp>
#include <keel/state/json_codec.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <system_error>

namespace keel::presets {
namespace {

namespace fs = std::filesystem;

constexpr const char* kPresetsFolder = "Presets";

[[nodiscard]] bool safeCharacter(char c) noexcept {
    const auto u = static_cast<unsigned char>(c);
    return std::isalnum(u) != 0 || c == ' ' || c == '-' || c == '_' || c == '.' || u >= 0x80;
}

/// Letters, digits, space, '-', '_' and '.' (and UTF-8 bytes) survive; the rest becomes '_'; the
/// ends are trimmed of spaces and dots so the name is a plain path segment.
std::string sanitize(std::string_view text, const char* fallback) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        out += safeCharacter(c) ? c : '_';
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) {
        out.pop_back();
    }
    std::size_t start = 0;
    while (start < out.size() && out[start] == ' ') {
        ++start;
    }
    out.erase(0, start);
    return out.empty() ? std::string(fallback) : out;
}

[[nodiscard]] bool equalsNoCase(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool lessNoCase(std::string_view a, std::string_view b) noexcept {
    const std::size_t n = std::min(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i) {
        const int x = std::tolower(static_cast<unsigned char>(a[i]));
        const int y = std::tolower(static_cast<unsigned char>(b[i]));
        if (x != y) {
            return x < y;
        }
    }
    return a.size() < b.size();
}

// Every path the library holds is UTF-8 text and goes to and from the file system through these two
// (keel/base/path.hpp): MSVC's narrow path conversions read the host's code page, and path::string()
// ends the process on a name that code page cannot hold.
[[nodiscard]] std::string pathString(const fs::path& path) { return base::utf8FromPath(path); }
[[nodiscard]] fs::path pathOf(std::string_view text) { return base::pathFromUtf8(text); }

} // namespace

FactoryPreset factoryPreset(std::string_view resourceName, const unsigned char* data, std::size_t size,
                            std::string_view category) noexcept {
    std::string_view name = resourceName;
    if (const std::size_t slash = name.find_last_of("/\\"); slash != std::string_view::npos) {
        name.remove_prefix(slash + 1);
    }
    if (name.size() > kFileExtension.size() && equalsNoCase(name.substr(name.size() - kFileExtension.size()), kFileExtension)) {
        name.remove_suffix(kFileExtension.size());
    }
    return FactoryPreset{name, category, std::span<const std::byte>(reinterpret_cast<const std::byte*>(data), size)};
}

namespace {

[[nodiscard]] char lowerAscii(char c) noexcept { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

[[nodiscard]] bool containsNoCase(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) {
        return true;
    }
    if (needle.size() > haystack.size()) {
        return false;
    }
    for (std::size_t at = 0; at + needle.size() <= haystack.size(); ++at) {
        bool same = true;
        for (std::size_t i = 0; i < needle.size() && same; ++i) {
            same = lowerAscii(haystack[at + i]) == lowerAscii(needle[i]);
        }
        if (same) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool sameNoCase(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (lowerAscii(a[i]) != lowerAscii(b[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool isOriginWord(std::string_view tag) noexcept { return sameNoCase(tag, "Factory") || sameNoCase(tag, "User"); }

/// A word of a search (whitespace-separated) occurs in one of the entry's texts.
[[nodiscard]] bool wordMatches(const Entry& entry, std::string_view word) noexcept {
    if (containsNoCase(entry.name, word) || containsNoCase(entry.category, word) || containsNoCase(entry.author, word)) {
        return true;
    }
    for (const std::string& tag : entry.tags) {
        if (containsNoCase(tag, word)) {
            return true;
        }
    }
    return false;
}

} // namespace

std::string categoryOf(std::span<const std::string> tags, std::string_view fallback) {
    for (const std::string& tag : tags) {
        if (!tag.empty() && !isOriginWord(tag)) {
            return tag;
        }
    }
    return isOriginWord(fallback) ? std::string() : std::string(fallback);
}

bool matches(const Entry& entry, std::string_view text, std::string_view category) noexcept {
    if (!category.empty()) {
        bool inCategory = sameNoCase(entry.category, category);
        for (std::size_t i = 0; i < entry.tags.size() && !inCategory; ++i) {
            inCategory = sameNoCase(entry.tags[i], category);
        }
        if (!inCategory) {
            return false;
        }
    }
    std::size_t at = 0;
    while (at < text.size()) {
        while (at < text.size() && (text[at] == ' ' || text[at] == '\t')) {
            ++at;
        }
        std::size_t end = at;
        while (end < text.size() && text[end] != ' ' && text[end] != '\t') {
            ++end;
        }
        if (end > at && !wordMatches(entry, text.substr(at, end - at))) {
            return false;
        }
        at = end;
    }
    return true;
}

const FactoryPreset* programOnEngine(FactoryPresetsFn current, EngineFactoryPresetsFn onEngine, std::uint32_t engine,
                                    std::size_t index) noexcept {
    if (onEngine != nullptr) {
        const std::span<const FactoryPreset> kept = onEngine(engine);
        if (index < kept.size()) {
            return &kept[index];
        }
    }
    if (current != nullptr) {
        const std::span<const FactoryPreset> table = current();
        if (index < table.size()) {
            return &table[index];
        }
    }
    return nullptr;
}

const FactoryPreset* findFactoryPreset(std::span<const FactoryPreset> table, std::string_view name) noexcept {
    for (const FactoryPreset& preset : table) {
        if (preset.name == name) {
            return &preset;
        }
    }
    return nullptr;
}

base::Result<Decoded> decode(std::span<const std::byte> bytes) {
    if (bytes.empty()) {
        return base::baseError(base::BaseError::Corrupt, "empty preset");
    }
    base::Result<state::Tree> tree =
        state::binary::looksLikeBinary(bytes)
            ? state::binary::decode(bytes)
            : state::json::decode(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    if (!tree.ok()) {
        return tree.error();
    }
    Decoded out;
    // An instance's own state tree also carries a "format" key ("keel-instance"): only the
    // preset envelope's id selects the envelope path.
    if (tree.value().get<std::string>("format", std::string()) == std::string(state::kPresetFormatId)) {
        base::Result<state::Preset> preset = state::presetFromTree(tree.value());
        if (!preset.ok()) {
            return preset.error();
        }
        out.meta = std::move(preset.value().meta);
        out.modules = std::move(preset.value().modules);
    } else {
        out.modules = std::move(tree.value());
    }
    return out;
}

base::Status loadBytes(processor::Instance& instance, std::span<const std::byte> bytes) {
    base::Result<Decoded> decoded = decode(bytes);
    if (!decoded.ok()) {
        return decoded.status();
    }
    // A preset says whose it is, and one that says somebody else's is refused rather than applied.
    // Loading it would find none of its keys, reset the patch to defaults, report success, mark the
    // state clean, and let the next save overwrite the original file. An envelope that claims
    // nothing (a bare tree, or a file written before this was recorded) is taken as before.
    const std::string& wrote = decoded.value().meta.productId;
    if (!wrote.empty() && wrote != instance.spec().id) {
        return base::baseError(base::BaseError::InvalidArgument, "the preset was written by another product");
    }
    KEEL_TRY(instance.load(decoded.value().modules, processor::StateContext::Preset));
    instance.bridge().markClean();
    return base::Status::success();
}

base::Status loadFile(const base::NonRealtime& nrt, processor::Instance& instance, const char* path) {
    base::Result<std::vector<std::byte>> bytes = base::readFile(nrt, path);
    if (!bytes.ok()) {
        return bytes.status();
    }
    return loadBytes(instance, bytes.value());
}

state::PresetMetadata metadataFor(const processor::Instance& instance, std::string_view name, std::string_view author,
                                  std::string_view description, std::span<const std::string> tags) {
    state::PresetMetadata meta;
    meta.name = std::string(name);
    meta.author = std::string(author);
    meta.description = std::string(description);
    meta.tags.assign(tags.begin(), tags.end());
    meta.productId = instance.spec().id;
    const processor::Version& v = instance.spec().version;
    meta.productVersion = (static_cast<std::uint32_t>(v.major) << 24) | (static_cast<std::uint32_t>(v.minor) << 16) |
                          (v.patch & 0xFFFFu);
    meta.frameworkVersion = (static_cast<std::uint32_t>(KEEL_VERSION_MAJOR) << 24) |
                            (static_cast<std::uint32_t>(KEEL_VERSION_MINOR) << 16) | static_cast<std::uint32_t>(KEEL_VERSION_PATCH);
    meta.createdUnixTime = static_cast<std::int64_t>(std::time(nullptr));
    return meta;
}

std::string encode(processor::Instance& instance, const state::PresetMetadata& meta) {
    state::Preset preset;
    preset.meta = meta;
    instance.save(preset.modules, processor::StateContext::Preset);
    return state::json::encode(state::presetToTree(preset), true);
}

std::string userDataDirectory() {
#if KEEL_OS_WINDOWS
    // The wide variable, as UTF-8: getenv's narrow copy is in the host's code page, which cannot hold
    // every user name.
    const wchar_t* appData = _wgetenv(L"APPDATA");
    return appData != nullptr ? pathString(fs::path(appData)) : std::string();
#elif KEEL_OS_MACOS
    const char* home = std::getenv("HOME");
    return home != nullptr ? std::string(home) + "/Library/Application Support" : std::string();
#else
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg != nullptr && *xdg != '\0') {
        return std::string(xdg);
    }
    const char* home = std::getenv("HOME");
    return home != nullptr ? std::string(home) + "/.local/share" : std::string();
#endif
}

std::string defaultUserDirectory(std::string_view vendor, std::string_view product) {
    const std::string base = userDataDirectory();
    if (base.empty()) {
        return {};
    }
    fs::path path = pathOf(base);
    path /= pathOf(sanitize(vendor, "Keel"));
    path /= pathOf(sanitize(product, "Product"));
    path /= kPresetsFolder;
    return pathString(path);
}

std::string defaultFactoryDirectory(std::string_view vendor, std::string_view product) {
    const std::string base = userDataDirectory();
    if (base.empty()) {
        return {};
    }
    fs::path path = pathOf(base);
    path /= pathOf(sanitize(vendor, "Keel"));
    path /= pathOf(sanitize(product, "Product"));
    path /= "Factory";
    return pathString(path);
}

std::string safeFileName(std::string_view name) { return sanitize(name, "Preset"); }

Library::Library(const base::NonRealtime& nrt, processor::Instance& instance, Config config)
    : nrt_(&nrt), instance_(&instance), factory_(config.factory.begin(), config.factory.end()),
      userDirectory_(std::move(config.userDirectory)) {
    for (const FactoryPreset& preset : factory_) {
        FileMeta meta;
        if (base::Result<Decoded> decoded = decode(preset.bytes); decoded.ok()) {
            meta.author = std::move(decoded.value().meta.author);
            meta.tags = std::move(decoded.value().meta.tags);
        }
        factoryMeta_.push_back(std::move(meta));
    }
    if (userDirectory_.empty()) {
        userDirectory_ = defaultUserDirectory(instance.spec().vendor, instance.spec().name);
    }
    if (config.createUserDirectory && !userDirectory_.empty()) {
        std::error_code ec;
        fs::create_directories(pathOf(userDirectory_), ec);
    }
    static_cast<void>(rescan());
}

const Entry* Library::currentEntry() const noexcept {
    return current_.has_value() && *current_ < entries_.size() ? &entries_[*current_] : nullptr;
}

bool Library::modified() const noexcept { return instance_->bridge().dirty(); }

namespace {

/// The instance's state as a preset of it holds it: no bypass, no NotInPresets parameter, no editor size.
[[nodiscard]] state::Tree presetState(const processor::Instance& instance) {
    state::Tree tree;
    instance.save(tree, processor::StateContext::Preset);
    return tree;
}

} // namespace

bool Library::matchesCurrent() const {
    return currentEntry() != nullptr && currentState_.has_value() &&
           presetState(*instance_) == *currentState_;
}

std::optional<std::size_t> Library::indexOfPath(std::string_view path) const noexcept {
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].origin == Origin::User && entries_[i].path == path) {
            return i;
        }
    }
    return std::nullopt;
}

base::Status Library::rescan() {
    // Remember the current entry by identity: a factory preset by its index, a user preset by its file.
    std::optional<std::size_t> factoryIndex;
    std::string userPath;
    if (const Entry* entry = currentEntry()) {
        if (entry->origin == Origin::Factory) {
            factoryIndex = *current_;
        } else {
            userPath = entry->path;
        }
    }
    entries_.clear();
    for (std::size_t i = 0; i < factory_.size(); ++i) {
        const FactoryPreset& preset = factory_[i];
        const FileMeta& meta = factoryMeta_[i];
        entries_.push_back(Entry{std::string(preset.name), categoryOf(meta.tags, preset.category), meta.author, meta.tags,
                                 std::string(), Origin::Factory});
    }
    base::Status status = base::Status::success();
    if (!userDirectory_.empty()) {
        std::error_code ec;
        fs::directory_iterator it(pathOf(userDirectory_), ec);
        if (ec) {
            status = base::baseError(base::BaseError::Io, "cannot list the preset directory");
        } else {
            std::vector<Entry> user;
            for (; it != fs::directory_iterator(); it.increment(ec)) {
                if (ec) {
                    break;
                }
                std::error_code fileError;
                if (!it->is_regular_file(fileError)) {
                    continue;
                }
                const fs::path& path = it->path();
                if (!equalsNoCase(pathString(path.extension()), kFileExtension)) {
                    continue;
                }
                const std::string pathText = pathString(path);
                std::error_code timeError;
                const auto written = fs::last_write_time(path, timeError);
                const std::int64_t stamp = timeError ? 0 : static_cast<std::int64_t>(written.time_since_epoch().count());
                FileMeta& meta = fileMeta_[pathText];
                if (meta.writeTime != stamp || stamp == 0) {
                    meta = FileMeta{};
                    meta.writeTime = stamp;
                    if (base::Result<std::vector<std::byte>> bytes = base::readFile(*nrt_, pathText.c_str()); bytes.ok()) {
                        if (base::Result<Decoded> decoded = decode(bytes.value()); decoded.ok()) {
                            meta.author = std::move(decoded.value().meta.author);
                            meta.tags = std::move(decoded.value().meta.tags);
                        }
                    }
                }
                user.push_back(Entry{pathString(path.stem()), categoryOf(meta.tags), meta.author, meta.tags, pathText, Origin::User});
            }
            // Forget files that are gone.
            std::erase_if(fileMeta_, [&user](const auto& kv) {
                for (const Entry& e : user) {
                    if (e.path == kv.first) {
                        return false;
                    }
                }
                return true;
            });
            std::sort(user.begin(), user.end(), [](const Entry& a, const Entry& b) { return lessNoCase(a.name, b.name); });
            entries_.insert(entries_.end(), std::make_move_iterator(user.begin()), std::make_move_iterator(user.end()));
        }
    }
    current_ = factoryIndex.has_value() ? factoryIndex : (userPath.empty() ? std::nullopt : indexOfPath(userPath));
    notify();
    return status;
}

base::Status Library::load(std::size_t index) {
    if (index >= entries_.size()) {
        return base::baseError(base::BaseError::InvalidArgument, "no preset at that index");
    }
    const Entry& entry = entries_[index];
    if (entry.origin == Origin::Factory) {
        KEEL_TRY(loadBytes(*instance_, factory_[index].bytes));
    } else {
        KEEL_TRY(loadFile(*nrt_, *instance_, entry.path.c_str()));
    }
    current_ = index;
    // What the load left, saved again: a file may carry less than the instance saves (a missing
    // parameter takes its default) or more (an unknown one is ignored).
    currentState_ = presetState(*instance_);
    notify();
    return base::Status::success();
}

base::Status Library::next() {
    if (entries_.empty()) {
        return base::baseError(base::BaseError::NotFound, "no presets");
    }
    return load(current_.has_value() ? (*current_ + 1) % entries_.size() : 0);
}

base::Status Library::previous() {
    if (entries_.empty()) {
        return base::baseError(base::BaseError::NotFound, "no presets");
    }
    return load(current_.has_value() ? (*current_ + entries_.size() - 1) % entries_.size() : entries_.size() - 1);
}

base::Result<std::size_t> Library::write(const std::string& path, const state::PresetMetadata& meta) {
    // One save of the state for the file and for matchesCurrent(), so a value the host moves while the
    // file is written reads as a change of sound rather than as the preset.
    state::Preset preset;
    preset.meta = meta;
    preset.modules = presetState(*instance_);
    const std::string text = state::json::encode(state::presetToTree(preset), true);
    const std::span<const std::byte> bytes = std::as_bytes(std::span<const char>(text.data(), text.size()));
    // Whole or not at all (base::writeFileAtomic): this is the only copy of what a person made, and
    // until 2026-11-11 saving over it emptied it first.
    KEEL_TRY(base::writeFileAtomic(*nrt_, path.c_str(), bytes));
    instance_->bridge().markClean();
    static_cast<void>(rescan());
    const std::optional<std::size_t> index = indexOfPath(path);
    if (!index.has_value()) {
        return base::baseError(base::BaseError::Io, "the saved preset is not listed");
    }
    current_ = index;
    currentState_ = std::move(preset.modules);
    notify();
    return *index;
}

std::string Library::uniquePath(std::string_view name, std::string_view keepPath) const {
    const std::string base = safeFileName(name);
    std::string path;
    for (unsigned attempt = 1; attempt < 10000; ++attempt) {
        fs::path candidate = pathOf(userDirectory_);
        candidate /= pathOf(base + (attempt == 1 ? std::string() : " " + std::to_string(attempt)) + std::string(kFileExtension));
        path = pathString(candidate);
        std::error_code ec;
        if (!fs::exists(candidate, ec)) {
            break;
        }
        // The kept file counts as free only under the name asked for, never as a numbered candidate: Save As
        // "Bass" from "Bass 2" while "Bass" is taken wrote over "Bass 2" (the review of 2026-11-12, host F7).
        if (attempt != 1) {
            continue;
        }
        if (path == keepPath) {
            break;
        }
        // The kept file under another spelling of its name (case-insensitive file systems).
        std::error_code same;
        if (!keepPath.empty() && fs::equivalent(candidate, pathOf(keepPath), same) && !same) {
            break;
        }
    }
    return path;
}

base::Result<std::size_t> Library::saveAs(std::string_view name, std::string_view author, std::string_view description,
                                          std::span<const std::string> tags) {
    if (userDirectory_.empty()) {
        return base::baseError(base::BaseError::Unsupported, "no user preset directory");
    }
    const std::string currentPath = currentEntry() != nullptr ? currentEntry()->path : std::string();
    return write(uniquePath(name, currentPath), metadataFor(*instance_, name, author, description, tags));
}

base::Result<std::size_t> Library::saveNew(std::string_view name, std::string_view author, std::string_view description,
                                           std::span<const std::string> tags) {
    if (userDirectory_.empty()) {
        return base::baseError(base::BaseError::Unsupported, "no user preset directory");
    }
    return write(uniquePath(name, {}), metadataFor(*instance_, name, author, description, tags));
}

base::Result<std::size_t> Library::save() {
    const Entry* entry = currentEntry();
    if (entry == nullptr) {
        return saveAs("Preset");
    }
    if (entry->origin == Origin::Factory) {
        // The copy keeps the factory preset's tags, its category among them.
        std::vector<std::string> tags = entry->tags;
        bool hasCategory = entry->category.empty();
        for (const std::string& tag : tags) {
            hasCategory = hasCategory || sameNoCase(tag, entry->category);
        }
        if (!hasCategory) {
            tags.push_back(entry->category);
        }
        return saveAs(entry->name + " copy", entry->author, {}, tags);
    }
    // The file's own author, description and tags survive the overwrite.
    state::PresetMetadata meta = metadataFor(*instance_, entry->name);
    if (base::Result<std::vector<std::byte>> bytes = base::readFile(*nrt_, entry->path.c_str()); bytes.ok()) {
        if (base::Result<Decoded> decoded = decode(bytes.value()); decoded.ok()) {
            meta.author = std::move(decoded.value().meta.author);
            meta.description = std::move(decoded.value().meta.description);
            meta.tags = std::move(decoded.value().meta.tags);
        }
    }
    return write(entry->path, meta);
}

std::vector<std::string> Library::categories() const {
    std::vector<std::string> out;
    for (const Entry& entry : entries_) {
        if (entry.category.empty()) {
            continue;
        }
        bool known = false;
        for (const std::string& category : out) {
            known = known || sameNoCase(category, entry.category);
        }
        if (!known) {
            out.push_back(entry.category);
        }
    }
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) { return lessNoCase(a, b); });
    return out;
}

base::Status Library::remove(std::size_t index) {
    if (index >= entries_.size() || entries_[index].origin != Origin::User) {
        return base::baseError(base::BaseError::InvalidArgument, "only user presets can be removed");
    }
    std::error_code ec;
    fs::remove(pathOf(entries_[index].path), ec);
    if (ec) {
        return base::baseError(base::BaseError::Io, "cannot delete the preset file");
    }
    if (current_ == index) {
        current_.reset();
    }
    return rescan();
}

base::Result<std::size_t> Library::rename(std::size_t index, std::string_view name) {
    if (index >= entries_.size() || entries_[index].origin != Origin::User) {
        return base::baseError(base::BaseError::InvalidArgument, "only user presets can be renamed");
    }
    const Entry entry = entries_[index]; // a copy: the rescan below rebuilds the list
    const base::Result<std::vector<std::byte>> bytes = base::readFile(*nrt_, entry.path.c_str());
    if (!bytes.ok()) {
        return bytes.error();
    }
    base::Result<Decoded> decoded = decode(bytes.value());
    if (!decoded.ok()) {
        return decoded.error();
    }
    // The state and the rest of the metadata stay; the name changes in the envelope and on disk.
    state::Preset preset;
    preset.meta = std::move(decoded.value().meta);
    preset.meta.name = std::string(name);
    preset.modules = std::move(decoded.value().modules);
    const std::string text = state::json::encode(state::presetToTree(preset), true);
    KEEL_TRY(base::writeFileAtomic(*nrt_, entry.path.c_str(), std::as_bytes(std::span<const char>(text.data(), text.size()))));
    const std::string path = uniquePath(name, entry.path);
    if (path != entry.path) {
        std::error_code ec;
        fs::rename(pathOf(entry.path), pathOf(path), ec);
        if (ec) {
            return base::baseError(base::BaseError::Io, "cannot move the preset file");
        }
    }
    const bool wasCurrent = current_ == index;
    static_cast<void>(rescan());
    const std::optional<std::size_t> renamed = indexOfPath(path);
    if (!renamed.has_value()) {
        return base::baseError(base::BaseError::Io, "the renamed preset is not listed");
    }
    if (wasCurrent) {
        current_ = renamed;
        notify();
    }
    return *renamed;
}

base::Result<std::size_t> Library::retag(std::size_t index, std::span<const std::string> tags) {
    if (index >= entries_.size() || entries_[index].origin != Origin::User) {
        return base::baseError(base::BaseError::InvalidArgument, "only user presets can be retagged");
    }
    const Entry entry = entries_[index]; // a copy: the rescan below rebuilds the list
    const base::Result<std::vector<std::byte>> bytes = base::readFile(*nrt_, entry.path.c_str());
    if (!bytes.ok()) {
        return bytes.error();
    }
    base::Result<Decoded> decoded = decode(bytes.value());
    if (!decoded.ok()) {
        return decoded.error();
    }
    // The state, the name and the rest of the metadata stay; the tags change in the envelope.
    state::Preset preset;
    preset.meta = std::move(decoded.value().meta);
    preset.meta.tags.assign(tags.begin(), tags.end());
    preset.modules = std::move(decoded.value().modules);
    const std::string text = state::json::encode(state::presetToTree(preset), true);
    KEEL_TRY(base::writeFileAtomic(*nrt_, entry.path.c_str(), std::as_bytes(std::span<const char>(text.data(), text.size()))));
    fileMeta_.erase(entry.path); // re-read whatever the file's write time says
    const bool wasCurrent = current_ == index;
    static_cast<void>(rescan());
    const std::optional<std::size_t> retagged = indexOfPath(entry.path);
    if (!retagged.has_value()) {
        return base::baseError(base::BaseError::Io, "the retagged preset is not listed");
    }
    if (wasCurrent) {
        current_ = retagged;
    }
    notify(); // the list changed: the entry's category, and so the categories
    return *retagged;
}

void Library::detach() {
    current_.reset();
    currentState_.reset();
    notify();
}

void Library::notify() {
    if (onChange_) {
        onChange_();
    }
}

} // namespace keel::presets
