#include <keel/ui/core/visual_design.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    namespace v = keel::ui::visual;
    auto d = v::fromJson(std::string_view(reinterpret_cast<const char*>(data), size));
    if (!d.ok())
        return 0;
    const auto encoded = v::toJson(d.value());
    auto again = v::fromJson(encoded);
    if (!again.ok() || v::toJson(again.value()) != encoded)
        std::abort();
    static_cast<void>(v::compose(again.value()));
    static_cast<void>(v::assess(again.value().palette));
    return 0;
}
