// The translation unit of keel_function_effects_canary_flags, a target that exists only so that
// keel_target_defaults gives it Keel's compile flags, which the function-effects canary test then
// reads (tests/CMakeLists.txt). It is excluded from the default build and holds nothing.

#include <keel/base/platform.hpp>

namespace keel_function_effects_canary {
inline int carrier() noexcept KEEL_RT { return 0; }
} // namespace keel_function_effects_canary
