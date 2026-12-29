#include <keel/presets/bank.hpp>

#include <keel/base/file.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/state/preset.hpp>
#include <keel/state/tree.hpp>

#include <ctime>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace keel::presets::bank {
namespace {

[[nodiscard]] std::string_view textOf(const std::vector<std::byte>& bytes) noexcept {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

[[nodiscard]] std::span<const std::byte> bytesOf(std::string_view text) noexcept {
    return std::as_bytes(std::span<const char>(text.data(), text.size()));
}

[[nodiscard]] std::string productIdOf(Library& library) { return metadataFor(library.instance(), "").productId; }

/// Where an imported preset goes: its safe name, then "<name> (2)" and on, which is the spelling
/// High Wired Nerves' imports used, so that a bank imported there and here again is recognised.
[[nodiscard]] std::string pathFor(const Library& library, std::string_view name, int copy) {
    std::string file = safeFileName(name);
    if (copy > 1) {
        file += " (" + std::to_string(copy) + ")";
    }
    return library.userDirectory() + "/" + file + std::string(presets::kFileExtension);
}

/// A user preset's file as the tree a bank carries, or why it cannot be carried: it must be a JSON
/// preset, as the library writes them, and one of this product's, as an import would demand.
[[nodiscard]] std::optional<state::Tree> carried(const base::NonRealtime& nrt, const Entry& entry, const std::string& ours,
                                                 std::string& why) {
    auto bytes = base::readFile(nrt, entry.path.c_str());
    if (!bytes.ok()) {
        why = "\"" + entry.name + "\" could not be read";
        return std::nullopt;
    }
    auto tree = state::json::decode(textOf(bytes.value()));
    auto preset = decode(bytes.value());
    if (!tree.ok() || !preset.ok()) {
        why = "\"" + entry.name + "\" is not a JSON preset file";
        return std::nullopt;
    }
    // A preset that names no product is this one's, as loading takes it (Library::loadBytes): files written
    // before the id was recorded were left out of every backup (the review of 2026-11-12, host F9).
    if (!preset.value().meta.productId.empty() && preset.value().meta.productId != ours) {
        why = "\"" + entry.name + "\" is for another plug-in";
        return std::nullopt;
    }
    return std::move(tree).value();
}

} // namespace

base::Result<Encoded> encode(const base::NonRealtime& nrt, Library& library, std::string_view bankName) {
    const std::string ours = productIdOf(library);
    state::Tree bank;
    bank.set("format", std::string(kFormat));
    bank.set("version", kVersion);
    bank.set("productId", ours);
    bank.set("name", std::string(bankName));
    bank.set("created", static_cast<std::int64_t>(std::time(nullptr)));
    state::Array& items = bank.array("presets");
    Exported exported;
    for (const Entry& entry : library.entries()) {
        if (entry.origin != Origin::User) {
            continue;
        }
        std::string why;
        std::optional<state::Tree> preset = carried(nrt, entry, ours, why);
        if (!preset.has_value()) {
            ++exported.skipped;
            if (exported.problem.empty()) {
                exported.problem = std::move(why);
            }
            continue;
        }
        state::Tree item;
        item.set("name", entry.name);
        item.set("preset", std::move(*preset));
        items.push_back(state::Value(std::move(item)));
        ++exported.presets;
    }
    if (exported.presets == 0) {
        if (exported.skipped == 0) {
            return base::baseError(base::BaseError::NotFound, "there are no user presets to export");
        }
        return base::baseError(base::BaseError::Corrupt, "no user preset could be read");
    }
    return Encoded{state::json::encode(bank, true), std::move(exported)};
}

base::Result<Exported> exportFile(const base::NonRealtime& nrt, Library& library, const char* path,
                                  std::string_view bankName) {
    auto encoded = encode(nrt, library, bankName);
    if (!encoded.ok()) {
        return encoded.status().error();
    }
    if (const base::Status written = base::writeFile(nrt, path, bytesOf(encoded.value().text)); !written.ok()) {
        return written.error();
    }
    return std::move(encoded.value().exported);
}

base::Result<Imported> importText(const base::NonRealtime& nrt, Library& library, std::string_view text) {
    auto decoded = state::json::decode(text);
    if (!decoded.ok()) {
        return base::baseError(base::BaseError::Corrupt, "the file is not a preset bank");
    }
    const state::Tree& bank = decoded.value();
    if (bank.get<std::string>("format", {}) != kFormat) {
        return base::baseError(base::BaseError::Corrupt, "the file is not a preset bank");
    }
    if (bank.get<std::int64_t>("version", 0) > kVersion) {
        return base::baseError(base::BaseError::VersionTooNew, "the bank was made by a newer version");
    }
    const std::string ours = productIdOf(library);
    if (bank.get<std::string>("productId", {}) != ours) {
        return base::baseError(base::BaseError::InvalidArgument, "the bank is for another plug-in");
    }
    const state::Array* items = bank.findArray("presets");
    if (items == nullptr) {
        return base::baseError(base::BaseError::Corrupt, "the bank holds no presets");
    }
    if (library.userDirectory().empty()) {
        return base::baseError(base::BaseError::Unsupported, "there is no user preset folder");
    }

    Imported imported;
    const auto refuse = [&imported](std::string why) {
        ++imported.refused;
        if (imported.problem.empty()) {
            imported.problem = std::move(why);
        }
    };
    for (const state::Value& value : *items) {
        const state::Tree* item = value.asTree();
        const state::Tree* preset = item != nullptr ? item->findChild("preset") : nullptr;
        if (preset == nullptr) {
            refuse("an entry of the bank is not a preset");
            continue;
        }
        const std::string presetText = state::json::encode(*preset, true);
        auto meta = decode(bytesOf(presetText));
        if (!meta.ok()) {
            refuse("\"" + item->get<std::string>("name", "a preset") + "\" could not be read");
            continue;
        }
        if (!meta.value().meta.productId.empty() && meta.value().meta.productId != ours) {
            refuse("\"" + item->get<std::string>("name", "a preset") + "\" is for another plug-in");
            continue;
        }
        const std::string name =
            !meta.value().meta.name.empty() ? meta.value().meta.name : item->get<std::string>("name", "Preset");
        bool placed = false;
        for (int copy = 1; copy < 1000 && !placed; ++copy) {
            const std::string path = pathFor(library, name, copy);
            if (base::fileExists(nrt, path.c_str())) {
                auto existing = base::readFile(nrt, path.c_str());
                if (existing.ok() && textOf(existing.value()) == presetText) {
                    ++imported.alreadyHere;
                    placed = true;
                }
                continue;
            }
            if (const base::Status written = base::writeFile(nrt, path.c_str(), bytesOf(presetText)); !written.ok()) {
                refuse("\"" + name + "\" could not be written to the preset folder");
            } else {
                ++imported.added;
            }
            placed = true;
        }
        if (!placed) {
            refuse("\"" + name + "\" has too many copies already");
        }
    }
    static_cast<void>(library.rescan());
    return imported;
}

base::Result<Imported> importFile(const base::NonRealtime& nrt, Library& library, const char* path) {
    auto bytes = base::readFile(nrt, path);
    if (!bytes.ok()) {
        return bytes.status().error();
    }
    return importText(nrt, library, textOf(bytes.value()));
}

std::string describe(const Exported& exported, std::string_view where) {
    std::string text = "Exported " + std::to_string(exported.presets) + (exported.presets == 1 ? " preset" : " presets");
    if (!where.empty()) {
        text += " to ";
        text += where;
    }
    if (exported.skipped > 0) {
        text += "; " + std::to_string(exported.skipped) + (exported.skipped == 1 ? " was" : " were") +
                " left out: " + exported.problem;
    }
    return text;
}

std::string describe(const Imported& imported) {
    std::string text = "Imported " + std::to_string(imported.added) + (imported.added == 1 ? " preset" : " presets");
    if (imported.alreadyHere > 0) {
        text += ", " + std::to_string(imported.alreadyHere) + " already here";
    }
    if (imported.refused > 0) {
        text += ", " + std::to_string(imported.refused) + " refused: " + imported.problem;
    }
    return text;
}

} // namespace keel::presets::bank
