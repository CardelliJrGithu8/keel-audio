// The CLAP preset-discovery provider (clap.preset-discovery-factory/2; docs/PRESETS.md §3): one
// provider per bundle that declares the keel-preset file type, the product's factory presets and
// the user's preset directory as file locations, and answers the host's metadata queries from
// the presets' envelopes. The factory presets are embedded in the product; at each indexing the
// provider installs them as files under <data>/<vendor>/<product>/Factory (refreshed when the
// embedded bytes change, and removed when a later build stops shipping them), because hosts crawl
// files one preset at a time, and clap-validator 0.4.1 deadlocks on a plugin (container) location
// with more than one preset (its begin_preset re-locks its result mutex). Runs on the host's
// indexer thread; nothing here touches an instance.

#include <keel/formats/clap/plugin.hpp>

#include <keel/base/file.hpp>
#include <keel/base/path.hpp>
#include <keel/presets/library.hpp>
#include <clap/factory/preset-discovery.h>
#include <clap/universal-plugin-id.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace keel::formats::clap {
namespace {

constexpr const char* kFileTypeName = "Keel preset";
constexpr const char* kFileTypeDescription = "A Keel preset: the keel-preset envelope as JSON or binary";
constexpr const char* kFileExtension = "keelpreset"; // without the dot, as CLAP wants it

struct Provider {
    clap_preset_discovery_provider_t provider{};
    const Definition* definition = nullptr;
    const clap_preset_discovery_indexer_t* indexer = nullptr;
    base::NonRealtime nrt;
    std::string factoryDirectory; ///< native path; the embedded presets installed as files
    std::string factoryLocation;  ///< the same as hosts index it (hostFileLocation)
    std::string userDirectory;    ///< native path (created on init)
    std::string userLocation;
    std::string factoryLocationName;
    std::string userLocationName;

    static Provider& self(const clap_preset_discovery_provider_t* p) noexcept { return *static_cast<Provider*>(p->provider_data); }

    [[nodiscard]] std::span<const presets::FactoryPreset> factory() const noexcept {
        return definition->factoryPresets != nullptr ? definition->factoryPresets() : std::span<const presets::FactoryPreset>{};
    }

    /// The provider's record of the files it installed: <product>/Factory.installed, one file name
    /// per line. It sits beside the factory directory, not in it, so no host crawling that
    /// directory meets a file it cannot read.
    [[nodiscard]] std::string installedRecord() const { return factoryDirectory + ".installed"; }

    /// A name the provider could have installed: one path component with the preset extension (so
    /// never "." or ".."), no separator or drive colon, no control character (a NUL would end the
    /// name early), so no line of the record, however it came to be there, names anything but a
    /// file in the factory directory. A leading dot is allowed: safeFileName keeps one.
    [[nodiscard]] static bool installable(std::string_view name) noexcept {
        if (name.size() <= presets::kFileExtension.size() || !name.ends_with(presets::kFileExtension)) {
            return false;
        }
        return std::none_of(name.begin(), name.end(), [](char c) {
            return static_cast<unsigned char>(c) < 0x20 || c == '/' || c == '\\' || c == ':';
        });
    }

    /// Brings the factory directory to the presets this build embeds. First it removes each file
    /// the record says an earlier build installed and this one no longer ships, because hosts list
    /// everything in the directory as factory content: a preset dropped or renamed would otherwise
    /// stay in their browsers for good (A Moment In Time, 2026-09-23). Only files named in the
    /// record go, never one the provider did not write, and before anything is written, so a
    /// rename that differs only in case ends with the new file. Then it writes every embedded
    /// preset unless the file already holds the same bytes, and records what it installed, with
    /// every name it failed to remove (a host holding the file open), so the next indexing tries
    /// again. A failure leaves a preset out of the host's index or an old one in it for now,
    /// nothing worse. Files installed before the record existed are in no record, and stay.
    void installFactoryPresets() const {
        const std::span<const presets::FactoryPreset> table = factory();
        std::vector<std::string> shipped;
        for (const presets::FactoryPreset& preset : table) {
            shipped.push_back(presets::safeFileName(preset.name) + std::string(presets::kFileExtension));
        }
        std::string previous;
        if (base::Result<std::vector<std::byte>> record = base::readFile(nrt, installedRecord().c_str()); record.ok()) {
            previous.assign(reinterpret_cast<const char*>(record.value().data()), record.value().size());
        }
        std::error_code ec;
        std::string stuck; // recorded names whose removal failed, kept for the next indexing
        for (std::size_t start = 0; start < previous.size();) {
            std::size_t end = previous.find('\n', start);
            end = end == std::string::npos ? previous.size() : end;
            std::string name = previous.substr(start, end - start);
            start = end + 1;
            if (name.ends_with('\r')) {
                name.pop_back();
            }
            if (installable(name) && std::find(shipped.begin(), shipped.end(), name) == shipped.end()) {
                std::error_code removal;
                if (!std::filesystem::remove(base::pathFromUtf8(factoryDirectory) / base::pathFromUtf8(name), removal) && removal) {
                    stuck += name + '\n';
                }
            }
        }
        std::string installed;
        if (!shipped.empty()) {
            std::filesystem::create_directories(base::pathFromUtf8(factoryDirectory), ec);
        }
        for (std::size_t i = 0; i < shipped.size(); ++i) {
            const presets::FactoryPreset& preset = table[i];
            const std::string native = base::utf8FromPath(base::pathFromUtf8(factoryDirectory) / base::pathFromUtf8(shipped[i]));
            installed += shipped[i] + '\n';
            base::Result<std::vector<std::byte>> existing = base::readFile(nrt, native.c_str());
            if (existing.ok() && existing.value().size() == preset.bytes.size() &&
                std::equal(existing.value().begin(), existing.value().end(), preset.bytes.begin())) {
                continue;
            }
            static_cast<void>(base::writeFile(nrt, native.c_str(), preset.bytes));
        }
        installed += stuck;
        if (installed != previous) {
            static_cast<void>(base::writeFile(nrt, installedRecord().c_str(),
                                              std::as_bytes(std::span<const char>(installed.data(), installed.size()))));
        }
    }

    static bool CLAP_ABI init(const clap_preset_discovery_provider_t* p) {
        Provider& self = Provider::self(p);
        const clap_preset_discovery_filetype_t filetype{kFileTypeName, kFileTypeDescription, kFileExtension};
        if (!self.indexer->declare_filetype(self.indexer, &filetype)) {
            return false;
        }
        if (!self.factoryDirectory.empty()) {
            self.installFactoryPresets(); // with nothing embedded, it still removes what an earlier build installed
        }
        if (!self.factory().empty() && !self.factoryDirectory.empty()) {
            const clap_preset_discovery_location_t location{CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT, self.factoryLocationName.c_str(),
                                                            CLAP_PRESET_DISCOVERY_LOCATION_FILE, self.factoryLocation.c_str()};
            static_cast<void>(self.indexer->declare_location(self.indexer, &location));
        }
        if (!self.userDirectory.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(base::pathFromUtf8(self.userDirectory), ec); // the library does the same on first use
            const clap_preset_discovery_location_t location{CLAP_PRESET_DISCOVERY_IS_USER_CONTENT, self.userLocationName.c_str(),
                                                            CLAP_PRESET_DISCOVERY_LOCATION_FILE, self.userLocation.c_str()};
            static_cast<void>(self.indexer->declare_location(self.indexer, &location));
        }
        return true;
    }

    static void CLAP_ABI destroy(const clap_preset_discovery_provider_t* p) { delete &self(p); }

    static const void* CLAP_ABI getExtension(const clap_preset_discovery_provider_t*, const char*) { return nullptr; }

    /// Sends one preset's metadata; false when the receiver asked to stop. Flags are set only
    /// for embedded presets: a file's flags come from its location (factory or user directory).
    bool describe(const clap_preset_discovery_metadata_receiver_t* receiver, const presets::Decoded& decoded, const char* name,
                  const char* loadKey, std::uint32_t flags) const {
        if (!receiver->begin_preset(receiver, name, loadKey)) {
            return false;
        }
        const clap_universal_plugin_id_t pluginId{"clap", definition->spec->id};
        receiver->add_plugin_id(receiver, &pluginId);
        if (flags != 0) {
            receiver->set_flags(receiver, flags);
        }
        if (!decoded.meta.author.empty()) {
            receiver->add_creator(receiver, decoded.meta.author.c_str());
        }
        if (!decoded.meta.description.empty()) {
            receiver->set_description(receiver, decoded.meta.description.c_str());
        }
        if (decoded.meta.createdUnixTime > 0) {
            // Only with a known time: hosts refuse two unknowns and read the file's own times instead.
            receiver->set_timestamps(receiver, static_cast<clap_timestamp>(decoded.meta.createdUnixTime), CLAP_TIMESTAMP_UNKNOWN);
        }
        for (const std::string& tag : decoded.meta.tags) {
            receiver->add_feature(receiver, tag.c_str());
        }
        for (const char* feature : definition->features) { // the plugin's own categories, so hosts sort by kind
            if (feature != nullptr) {
                receiver->add_feature(receiver, feature);
            }
        }
        return true;
    }

    static bool CLAP_ABI getMetadata(const clap_preset_discovery_provider_t* p, uint32_t locationKind, const char* location,
                                     const clap_preset_discovery_metadata_receiver_t* receiver) {
        const Provider& self = Provider::self(p);
        if (receiver == nullptr) {
            return false;
        }
        if (locationKind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN) {
            // The embedded presets as one container (not declared while clap-validator deadlocks
            // on containers; hosts that ask anyway get them, and clap.preset-load takes the keys).
            for (const presets::FactoryPreset& preset : self.factory()) {
                base::Result<presets::Decoded> decoded = presets::decode(preset.bytes);
                if (!decoded.ok()) {
                    receiver->on_error(receiver, 0, decoded.error().message);
                    continue;
                }
                const std::string name(preset.name);
                // The table's category is a feature too when the envelope's tags do not carry it
                // (categories are tags: docs/PRESETS.md 1).
                std::vector<std::string>& tags = decoded.value().meta.tags;
                const std::string category = presets::categoryOf(tags, preset.category);
                bool tagged = category.empty();
                for (const std::string& tag : tags) {
                    tagged = tagged || tag == category;
                }
                if (!tagged) {
                    tags.push_back(category);
                }
                if (!self.describe(receiver, decoded.value(), name.c_str(), name.c_str(), CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT)) {
                    return true; // the host has what it wants
                }
            }
            return true;
        }
        if (locationKind != CLAP_PRESET_DISCOVERY_LOCATION_FILE || location == nullptr) {
            receiver->on_error(receiver, 0, "unsupported preset location");
            return false;
        }
        const std::string path = nativeFileLocation(location);
        base::Result<std::vector<std::byte>> bytes = base::readFile(self.nrt, path.c_str());
        if (!bytes.ok()) {
            receiver->on_error(receiver, 0, bytes.error().message);
            return false;
        }
        base::Result<presets::Decoded> decoded = presets::decode(bytes.value());
        if (!decoded.ok()) {
            receiver->on_error(receiver, 0, decoded.error().message);
            return false;
        }
        std::string name = decoded.value().meta.name;
        if (name.empty()) {
            // The host's location is UTF-8, and path::string() would end the process on a name the
            // host's code page cannot hold (keel/base/path.hpp).
            name = base::utf8FromPath(base::pathFromUtf8(path).stem());
        }
        static_cast<void>(self.describe(receiver, decoded.value(), name.c_str(), nullptr, 0));
        return true;
    }
};

} // namespace

std::string nativeFileLocation(const char* location) {
    std::string path = location != nullptr ? location : "";
    // "/C:/Users/..." is how CLAP hosts (and clap-validator) spell an absolute Windows path.
    if (path.size() > 2 && path[0] == '/' && std::isalpha(static_cast<unsigned char>(path[1])) != 0 && path[2] == ':') {
        path.erase(0, 1);
    }
    return path;
}

std::string hostFileLocation(const std::string& path) {
    std::string location = path;
    std::replace(location.begin(), location.end(), '\\', '/');
    if (location.size() > 1 && std::isalpha(static_cast<unsigned char>(location[0])) != 0 && location[1] == ':') {
        location.insert(location.begin(), '/');
    }
    return location;
}

const clap_preset_discovery_provider_descriptor_t* presetProviderDescriptor(const Definition& definition) {
    return &definition.presetDescriptor;
}

const clap_preset_discovery_provider_t* createPresetProvider(const Definition& definition, const clap_preset_discovery_indexer_t* indexer,
                                                             const char* providerId) {
    if (indexer == nullptr || providerId == nullptr || definition.presetProviderId != providerId) {
        return nullptr;
    }
    auto* provider = new (std::nothrow) Provider;
    if (provider == nullptr) {
        return nullptr;
    }
    provider->definition = &definition;
    provider->indexer = indexer;
    provider->factoryDirectory = presets::defaultFactoryDirectory(definition.spec->vendor, definition.spec->name);
    provider->factoryLocation = hostFileLocation(provider->factoryDirectory);
    provider->userDirectory = presets::defaultUserDirectory(definition.spec->vendor, definition.spec->name);
    provider->userLocation = hostFileLocation(provider->userDirectory);
    provider->factoryLocationName = std::string(definition.spec->name) + " factory presets";
    provider->userLocationName = std::string(definition.spec->name) + " user presets";
    provider->provider.desc = &definition.presetDescriptor;
    provider->provider.provider_data = provider;
    provider->provider.init = &Provider::init;
    provider->provider.destroy = &Provider::destroy;
    provider->provider.get_metadata = &Provider::getMetadata;
    provider->provider.get_extension = &Provider::getExtension;
    return &provider->provider;
}

} // namespace keel::formats::clap
