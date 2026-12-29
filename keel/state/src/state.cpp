#include <keel/state/state.hpp>

#include <keel/base/memory.hpp>  // every module may depend on core (cmake/dependency_matrix.txt)

namespace keel::state {

const char* moduleName() noexcept
{
    static_assert(keel::base::isPowerOfTwo(32), "core is reachable from state");
    return "state";
}

}  // namespace keel::state
