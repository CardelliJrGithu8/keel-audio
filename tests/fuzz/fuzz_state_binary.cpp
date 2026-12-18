// Fuzz target: the binary codec on arbitrary bytes. Whatever decodes must encode, decode again
// and encode to the same bytes (encodings are compared: a NaN never equals itself).
#include <keel/state/binary_codec.hpp>
#include <keel/state/tree.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace keel;
    const std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(data), size);
    base::Result<state::Tree> tree = state::binary::decode(bytes);
    if (!tree.ok()) {
        return 0;
    }
    const std::vector<std::byte> again = state::binary::encode(tree.value());
    base::Result<state::Tree> back = state::binary::decode(again);
    if (!back.ok() || state::binary::encode(back.value()) != again) {
        std::abort();
    }
    return 0;
}
