#include <keel/params/params.hpp>

#include <keel/base/memory.hpp>  // every module may depend on core (cmake/dependency_matrix.txt)

namespace keel::params {

const char* moduleName() noexcept
{
    static_assert(keel::base::isPowerOfTwo(32), "core is reachable from param");
    static_assert(kMaxParams >= 1, "the umbrella header exposes the whole module");
    return "params";
}

}  // namespace keel::params
