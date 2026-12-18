// Fuzz target: the Windows installer's parsers of bytes it did not write (docs/INSTALLER.md §2 and §5) on
// arbitrary input - the payload's trailer in an executable image, the manifest it points at, and the install
// record an elevated uninstaller trusts with deletions. Every input goes through all three. A manifest that
// decodes must encode to exactly the bytes it came from (the format has one encoding per manifest), and a
// record that decodes must encode to a text that decodes and encodes the same.
#include "payload.hpp"
#include "record.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace keel::installer;
    const std::span<const std::uint8_t> bytes(data, size);

    PayloadLocation location;
    bool found = false;
    if (locatePayload(bytes, location, found).ok) {
        if (!found || location.offset > size || location.size > size - location.offset) {
            std::abort(); // a located payload lies inside the image
        }
        Manifest manifest;
        static_cast<void>(decodeManifest(bytes.subspan(static_cast<std::size_t>(location.offset), static_cast<std::size_t>(location.size)), manifest));
    }

    Manifest manifest;
    if (decodeManifest(bytes, manifest).ok) {
        const std::size_t manifestSize = static_cast<std::size_t>(data[8]) | static_cast<std::size_t>(data[9]) << 8 |
                                         static_cast<std::size_t>(data[10]) << 16 | static_cast<std::size_t>(data[11]) << 24;
        const std::vector<std::uint8_t> encoded = encodeManifest(manifest);
        if (encoded.size() != manifestSize || !std::equal(encoded.begin(), encoded.end(), bytes.begin() + 12)) {
            std::abort(); // a decoded manifest must encode to its own bytes
        }
    }

    InstallRecord record;
    if (decodeRecord(std::string_view(reinterpret_cast<const char*>(data), size), record).ok) {
        const std::string text = encodeRecord(record);
        InstallRecord again;
        if (!decodeRecord(text, again).ok || encodeRecord(again) != text) {
            std::abort(); // a decoded record must round-trip
        }
    }
    return 0;
}
