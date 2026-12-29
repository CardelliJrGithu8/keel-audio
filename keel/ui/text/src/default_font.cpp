#include <keel/ui/text/font.hpp>

// The embedded Inter variable font (third_party/inter, SIL OFL 1.1), generated into the build
// tree by scripts/embed_binary.py.
extern "C" const unsigned char keelInterVariableFont[];
extern const unsigned long long keelInterVariableFontSize;

namespace keel::ui::text {

std::span<const std::byte> defaultFontData() noexcept {
    return {reinterpret_cast<const std::byte*>(keelInterVariableFont), static_cast<std::size_t>(keelInterVariableFontSize)};
}

} // namespace keel::ui::text
