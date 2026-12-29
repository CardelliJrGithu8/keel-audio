// Fuzz target: the JSON codec on arbitrary text. Whatever decodes must encode, decode again and
// encode to the same text (the codec is lossless for every value type; the encodings are
// compared rather than the trees because a NaN never equals itself).
#include <keel/state/json_codec.hpp>
#include <keel/state/tree.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace keel;
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    base::Result<state::Tree> tree = state::json::decode(text);
    if (!tree.ok()) {
        return 0;
    }
    const std::string again = state::json::encode(tree.value(), false);
    base::Result<state::Tree> back = state::json::decode(again);
    if (!back.ok() || state::json::encode(back.value(), false) != again) {
        std::abort(); // a decoded tree must round-trip
    }
    return 0;
}
