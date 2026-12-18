#include <keel/ui/core/semantics.hpp>

namespace keel::ui {

base::Error semanticError(SemanticError code, const char* message) noexcept {
    return base::makeError(base::Domain::Ui, static_cast<std::uint32_t>(code), message);
}

} // namespace keel::ui
