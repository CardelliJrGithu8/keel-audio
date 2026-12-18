#include "payload.hpp"

#include <algorithm>
#include <cstring>
#include <set>
#include <utility>

namespace keel::installer {
namespace {

constexpr char kPayloadMagic[8] = {'K', 'E', 'E', 'L', 'P', 'A', 'Y', '1'};
constexpr char kTrailerMagic[8] = {'K', 'E', 'E', 'L', 'E', 'N', 'D', '1'};
constexpr std::uint32_t kMaximumComponents = 64;
constexpr std::uint32_t kMaximumFiles = 100000;
constexpr std::size_t kMaximumText = 4096;
constexpr std::size_t kMaximumLicense = std::size_t{1} << 20;

class Writer {
public:
    void u8(std::uint8_t value) { bytes.push_back(value); }
    void u32(std::uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
        }
    }
    void u64(std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
        }
    }
    void text(std::string_view value) {
        u32(static_cast<std::uint32_t>(value.size()));
        bytes.insert(bytes.end(), value.begin(), value.end());
    }
    void raw(std::span<const std::uint8_t> value) { bytes.insert(bytes.end(), value.begin(), value.end()); }

    std::vector<std::uint8_t> bytes;
};

/// Reads little-endian fields and length-prefixed text without ever reading past its span; the first
/// failure sticks, so a caller checks once at the end.
class Reader {
public:
    explicit Reader(std::span<const std::uint8_t> data) noexcept : data_(data) {}
    bool u8(std::uint8_t& value) noexcept {
        if (!need(1)) {
            return false;
        }
        value = data_[position_++];
        return true;
    }
    bool u32(std::uint32_t& value) noexcept {
        if (!need(4)) {
            return false;
        }
        value = 0;
        for (std::size_t i = 0; i < 4; ++i) {
            value |= static_cast<std::uint32_t>(data_[position_ + i]) << (8 * i);
        }
        position_ += 4;
        return true;
    }
    bool u64(std::uint64_t& value) noexcept {
        if (!need(8)) {
            return false;
        }
        value = 0;
        for (std::size_t i = 0; i < 8; ++i) {
            value |= static_cast<std::uint64_t>(data_[position_ + i]) << (8 * i);
        }
        position_ += 8;
        return true;
    }
    bool text(std::string& value, std::size_t limit) {
        std::uint32_t size = 0;
        if (!u32(size) || size > limit || !need(size)) {
            failed_ = true;
            return false;
        }
        value.assign(reinterpret_cast<const char*>(data_.data() + position_), size);
        position_ += size;
        return true;
    }
    bool raw(std::span<std::uint8_t> out) noexcept {
        if (!need(out.size())) {
            return false;
        }
        std::memcpy(out.data(), data_.data() + position_, out.size());
        position_ += out.size();
        return true;
    }
    [[nodiscard]] bool failed() const noexcept { return failed_; }
    [[nodiscard]] bool atEnd() const noexcept { return position_ == data_.size(); }

private:
    bool need(std::size_t count) noexcept {
        if (failed_ || data_.size() - position_ < count) {
            failed_ = true;
            return false;
        }
        return true;
    }

    std::span<const std::uint8_t> data_;
    std::size_t position_ = 0;
    bool failed_ = false;
};

[[nodiscard]] std::uint64_t little(std::span<const std::uint8_t> bytes, std::size_t at, std::size_t width) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < width; ++i) {
        value |= static_cast<std::uint64_t>(bytes[at + i]) << (8 * i);
    }
    return value;
}

/// The Authenticode certificate table's file offset and size from a PE image's security directory;
/// false when the image is not a PE image that has one.
[[nodiscard]] bool securityDirectory(std::span<const std::uint8_t> image, std::uint64_t& offset, std::uint64_t& size) noexcept {
    if (image.size() < 0x40 || image[0] != 'M' || image[1] != 'Z') {
        return false;
    }
    const std::uint64_t header = little(image, 0x3c, 4);
    if (header > image.size() || image.size() - header < 26) {
        return false;
    }
    if (image[header] != 'P' || image[header + 1] != 'E' || image[header + 2] != 0 || image[header + 3] != 0) {
        return false;
    }
    const std::uint64_t optional = header + 24;
    const std::uint64_t magic = little(image, static_cast<std::size_t>(optional), 2);
    std::uint64_t countAt = 0;
    std::uint64_t directoriesAt = 0;
    if (magic == 0x20b) { // PE32+
        countAt = optional + 108;
        directoriesAt = optional + 112;
    } else if (magic == 0x10b) { // PE32
        countAt = optional + 92;
        directoriesAt = optional + 96;
    } else {
        return false;
    }
    constexpr std::uint64_t kSecurityEntry = 4;
    if (directoriesAt + (kSecurityEntry + 1) * 8 > image.size() || little(image, static_cast<std::size_t>(countAt), 4) <= kSecurityEntry) {
        return false;
    }
    offset = little(image, static_cast<std::size_t>(directoriesAt + kSecurityEntry * 8), 4);
    size = little(image, static_cast<std::size_t>(directoriesAt + kSecurityEntry * 8 + 4), 4);
    return true;
}

[[nodiscard]] Outcome damaged() { return Outcome::failure(L"The installer's data is damaged. Download the installer again."); }

[[nodiscard]] std::string destinationKey(Root root, std::string_view path) {
    std::string key(1, static_cast<char>(root));
    for (const char c : path) {
        key.push_back(c >= 'a' && c <= 'z' ? static_cast<char>(c - ('a' - 'A')) : c);
    }
    return key;
}

} // namespace

std::vector<std::uint8_t> encodeManifest(const Manifest& manifest) {
    Writer w;
    w.u32(kManifestVersion);
    w.text(manifest.product.id);
    w.text(manifest.product.name);
    w.text(manifest.product.vendor);
    w.text(manifest.product.version);
    w.text(manifest.product.url);
    w.text(manifest.license);
    w.u32(static_cast<std::uint32_t>(manifest.components.size()));
    for (const Component& component : manifest.components) {
        w.text(component.id);
        w.text(component.title);
        w.text(component.description);
        w.u8(static_cast<std::uint8_t>((component.selectedByDefault ? 1 : 0) | (component.required ? 2 : 0)));
    }
    w.u32(static_cast<std::uint32_t>(manifest.files.size()));
    for (const FileEntry& file : manifest.files) {
        w.u32(file.component);
        w.u8(static_cast<std::uint8_t>(file.root));
        w.text(file.path);
        w.u64(file.size);
        w.u64(file.offset);
        w.u64(file.storedSize);
        w.u8(static_cast<std::uint8_t>(file.method));
        w.raw(file.sha256);
    }
    w.text(manifest.application);
    w.text(manifest.uninstaller);
    return std::move(w.bytes);
}

std::uint64_t payloadHeaderSize(std::size_t manifestBytes) noexcept { return 8 + 4 + static_cast<std::uint64_t>(manifestBytes); }

Outcome decodeManifest(std::span<const std::uint8_t> payload, Manifest& manifest) {
    if (payload.size() < 12 || std::memcmp(payload.data(), kPayloadMagic, 8) != 0) {
        return damaged();
    }
    const std::uint64_t manifestSize = little(payload, 8, 4);
    if (manifestSize > payload.size() - 12) {
        return damaged();
    }
    const std::uint64_t dataStart = payloadHeaderSize(static_cast<std::size_t>(manifestSize));
    Reader r(payload.subspan(12, static_cast<std::size_t>(manifestSize)));
    Manifest m;
    std::uint32_t version = 0;
    r.u32(version);
    r.text(m.product.id, kMaximumText);
    r.text(m.product.name, kMaximumText);
    r.text(m.product.vendor, kMaximumText);
    r.text(m.product.version, kMaximumText);
    r.text(m.product.url, kMaximumText);
    r.text(m.license, kMaximumLicense);
    std::uint32_t components = 0;
    r.u32(components);
    if (r.failed() || version != kManifestVersion) {
        return version != kManifestVersion && !r.failed()
                   ? Outcome::failure(L"This installer was made for a newer installer format than it contains.")
                   : damaged();
    }
    if (components == 0 || components > kMaximumComponents) {
        return damaged();
    }
    m.components.resize(components);
    for (Component& component : m.components) {
        std::uint8_t flags = 0;
        r.text(component.id, kMaximumText);
        r.text(component.title, kMaximumText);
        r.text(component.description, kMaximumText);
        r.u8(flags);
        if (flags > 3) { // only the two flags a manifest defines: one encoding per manifest
            return damaged();
        }
        component.selectedByDefault = (flags & 1) != 0;
        component.required = (flags & 2) != 0;
    }
    std::uint32_t files = 0;
    r.u32(files);
    if (r.failed() || files > kMaximumFiles) {
        return damaged();
    }
    m.files.resize(files);
    for (FileEntry& file : m.files) {
        std::uint8_t root = 0;
        std::uint8_t method = 0;
        r.u32(file.component);
        r.u8(root);
        r.text(file.path, kMaximumText);
        r.u64(file.size);
        r.u64(file.offset);
        r.u64(file.storedSize);
        r.u8(method);
        r.raw(file.sha256);
        if (r.failed()) {
            return damaged();
        }
        if (root < static_cast<std::uint8_t>(Root::Vst3) || root > static_cast<std::uint8_t>(Root::Product) ||
            method > static_cast<std::uint8_t>(Method::Lzms)) {
            return damaged();
        }
        file.root = static_cast<Root>(root);
        file.method = static_cast<Method>(method);
    }
    r.text(m.application, kMaximumText);
    r.text(m.uninstaller, kMaximumText);
    if (r.failed() || !r.atEnd()) {
        return damaged();
    }

    if (m.product.id.empty() || m.product.name.empty()) {
        return damaged();
    }
    std::set<std::string> destinations;
    for (const FileEntry& file : m.files) {
        const bool rangeInside = file.offset >= dataStart && file.offset <= payload.size() && file.storedSize <= payload.size() - file.offset;
        const bool sizeSane = file.size <= kMaximumFileSize &&
                              (file.method == Method::Stored ? file.storedSize == file.size : file.storedSize <= kMaximumFileSize);
        if (file.component >= components || !isSafeRelativePath(file.path) || !rangeInside || !sizeSane) {
            return damaged();
        }
        if (!destinations.insert(destinationKey(file.root, file.path)).second) {
            return damaged();
        }
    }
    const auto installs = [&m](std::string_view path, bool mustBeRequired) {
        return std::any_of(m.files.begin(), m.files.end(), [&](const FileEntry& file) {
            return file.root == Root::Product && file.path == path && (!mustBeRequired || m.components[file.component].required);
        });
    };
    if (!m.application.empty() && (!isSafeRelativePath(m.application) || !installs(m.application, false))) {
        return damaged();
    }
    if (m.uninstaller.empty() || !isSafeRelativePath(m.uninstaller) || !installs(m.uninstaller, true)) {
        return damaged();
    }
    manifest = std::move(m);
    return Outcome::success();
}

std::vector<std::uint8_t> encodeTrailer(const PayloadLocation& location) {
    Writer w;
    w.u64(location.offset);
    w.u64(location.size);
    w.raw(location.sha256);
    w.raw(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(kTrailerMagic), sizeof kTrailerMagic));
    return std::move(w.bytes);
}

std::vector<std::uint8_t> buildPayload(Manifest& manifest, const std::vector<std::vector<std::uint8_t>>& stored) {
    // The manifest's size does not depend on the offsets it records (fixed-width fields), so a first
    // encoding with no offsets tells where the data begins.
    for (FileEntry& file : manifest.files) {
        file.offset = 0;
    }
    std::uint64_t offset = payloadHeaderSize(encodeManifest(manifest).size());
    for (std::size_t i = 0; i < manifest.files.size(); ++i) {
        manifest.files[i].offset = offset;
        manifest.files[i].storedSize = stored[i].size();
        offset += stored[i].size();
    }
    const std::vector<std::uint8_t> bytes = encodeManifest(manifest);
    Writer w;
    w.raw(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(kPayloadMagic), sizeof kPayloadMagic));
    w.u32(static_cast<std::uint32_t>(bytes.size()));
    w.raw(bytes);
    for (const std::vector<std::uint8_t>& data : stored) {
        w.raw(data);
    }
    return std::move(w.bytes);
}

Outcome locatePayload(std::span<const std::uint8_t> image, PayloadLocation& location, bool& found) {
    found = false;
    std::uint64_t end = image.size();
    std::uint64_t certificateOffset = 0;
    std::uint64_t certificateSize = 0;
    if (securityDirectory(image, certificateOffset, certificateSize) && certificateSize != 0) {
        if (certificateOffset > image.size() || certificateSize > image.size() - certificateOffset) {
            return damaged();
        }
        end = certificateOffset;
    }
    for (std::uint64_t pad = 0; pad < 8; ++pad) {
        if (end < kTrailerSize + pad) {
            break;
        }
        const std::uint64_t start = end - pad - kTrailerSize;
        if (std::memcmp(image.data() + start + 48, kTrailerMagic, 8) != 0) {
            continue;
        }
        bool zeroPadding = true;
        for (std::uint64_t i = 0; i < pad; ++i) {
            zeroPadding = zeroPadding && image[static_cast<std::size_t>(end - pad + i)] == 0;
        }
        if (!zeroPadding) {
            continue;
        }
        found = true;
        PayloadLocation candidate;
        candidate.offset = little(image, static_cast<std::size_t>(start), 8);
        candidate.size = little(image, static_cast<std::size_t>(start + 8), 8);
        std::memcpy(candidate.sha256.data(), image.data() + start + 16, candidate.sha256.size());
        if (candidate.offset > start || candidate.size > start - candidate.offset || candidate.size < 12 ||
            std::memcmp(image.data() + candidate.offset, kPayloadMagic, 8) != 0) {
            return damaged();
        }
        location = candidate;
        return Outcome::success();
    }
    return Outcome::failure(L"This program carries no installation payload.");
}

} // namespace keel::installer
