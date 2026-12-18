#pragma once

#include "text.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

// The installer's payload (docs/INSTALLER.md §2): what a Setup program carries after its own
// executable image - a manifest and the files' data - and the trailer that finds it again, which sits
// just before the Authenticode certificate table once the program is signed. The manifest is binary and
// read through a bounds-checked reader, because the program parsing it may be running elevated.

namespace keel::installer {

enum class Root : std::uint8_t {
    Vst3 = 1,    ///< %CommonProgramFiles%\VST3
    Clap = 2,    ///< %CommonProgramFiles%\CLAP
    Product = 3, ///< %ProgramFiles%\<vendor>\<product>
};

enum class Method : std::uint8_t { Stored = 0, Lzms = 1 };

struct ProductInfo {
    std::string id; ///< the Spec id: the installation's identity and the uninstall entry's key
    std::string name;
    std::string vendor;
    std::string version;
    std::string url;
};

struct Component {
    std::string id;
    std::string title;
    std::string description;
    bool selectedByDefault = true;
    bool required = false; ///< always installed and never offered as a choice
};

struct FileEntry {
    std::uint32_t component = 0;
    Root root = Root::Product;
    std::string path; ///< relative to its root, '/'-separated, isSafeRelativePath
    std::uint64_t size = 0;
    std::uint64_t offset = 0; ///< of the stored data, from the start of the payload
    std::uint64_t storedSize = 0;
    Method method = Method::Stored;
    Digest sha256{}; ///< of the file as installed
};

struct Manifest {
    ProductInfo product;
    std::string license; ///< shown for acceptance before anything is installed; empty for none
    std::vector<Component> components;
    std::vector<FileEntry> files;
    std::string application; ///< the standalone app under Root::Product, for its shortcut and icon; empty for none
    std::string uninstaller; ///< the uninstaller under Root::Product, in a required component
};

inline constexpr std::uint32_t kManifestVersion = 1;
/// The installer expands each file in memory, so a file is at most this large (docs/INSTALLER.md §7).
inline constexpr std::uint64_t kMaximumFileSize = 1ull << 30;
inline constexpr std::size_t kTrailerSize = 56;

/// The manifest's bytes. The payload is "KEELPAY1", the manifest's size (u32), the manifest, and then
/// the files' data at the offsets the manifest records.
[[nodiscard]] std::vector<std::uint8_t> encodeManifest(const Manifest& manifest);
/// Where the files' data may begin: after the magic, the size and a manifest of `manifestBytes`.
[[nodiscard]] std::uint64_t payloadHeaderSize(std::size_t manifestBytes) noexcept;
/// Reads a payload's manifest and checks everything a later step relies on: the paths, the components,
/// every data range inside `payload`, no two files at one destination, and the application and
/// uninstaller naming files the payload installs.
[[nodiscard]] Outcome decodeManifest(std::span<const std::uint8_t> payload, Manifest& manifest);

struct PayloadLocation {
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    Digest sha256{}; ///< of the whole payload
};
[[nodiscard]] std::vector<std::uint8_t> encodeTrailer(const PayloadLocation& location);
/// Finds the payload in an executable image. The trailer ends where the certificate table begins when
/// the image is signed - signtool pads the file to eight bytes first - and at the end of the file
/// otherwise. `found` says whether a trailer is there at all: a program without one is the uninstaller,
/// and one whose trailer does not check out is a damaged download.
[[nodiscard]] Outcome locatePayload(std::span<const std::uint8_t> image, PayloadLocation& location, bool& found);

/// Assembles a payload: gives each file of `manifest` its offset, in order, and appends `stored[i]` as
/// the data of `manifest.files[i]`. `stored` and `manifest.files` have the same length.
[[nodiscard]] std::vector<std::uint8_t> buildPayload(Manifest& manifest, const std::vector<std::vector<std::uint8_t>>& stored);

} // namespace keel::installer
