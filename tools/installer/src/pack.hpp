#pragma once

#include "payload.hpp"
#include "text.hpp"

#include <cstdint>
#include <string>
#include <vector>

// keel-pack's work (docs/INSTALLER.md §2): read the installer spec `keel package --installer` writes,
// gather the product's files, hash and compress them, and append the payload to a copy of the Setup
// program. The result is read back the way the Setup program will read it before it is written.

namespace keel::installer {

struct PackSource {
    std::wstring source; ///< a file, or a folder whose files go under `path`
    Root root = Root::Product;
    std::string path; ///< the destination under its root
    std::uint32_t component = 0;
};

struct PackSpec {
    Manifest manifest; ///< the product, the license, the components and the application; the files come from `sources`
    std::vector<PackSource> sources;
    std::wstring stub;        ///< the Setup program the payload is appended to
    std::wstring uninstaller; ///< the program installed as the uninstaller: a signed copy of the stub, or the stub itself
    std::wstring output;
    bool compress = true;
};

struct PackReport {
    std::uint32_t files = 0;
    std::uint64_t installedBytes = 0;
    std::uint64_t payloadBytes = 0;
};

/// Reads an installer spec (JSON, format "keel-installer-spec" version 1).
[[nodiscard]] Outcome readSpec(const std::wstring& path, PackSpec& spec);
/// Builds the Setup program `spec.output` names.
[[nodiscard]] Outcome pack(const PackSpec& spec, PackReport& report);

} // namespace keel::installer
