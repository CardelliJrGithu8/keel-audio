// Fuzz target: theme documents (colours, metrics, fonts as JSON) merged into a theme.
#include <keel/ui/core/theme.hpp>

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace keel;
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    ui::Theme theme = ui::Theme::defaultDark();
    static_cast<void>(theme.mergeJson(text));
    return 0;
}
