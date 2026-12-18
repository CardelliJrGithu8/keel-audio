#pragma once

#include <cstddef>

// The frames a measurement of the kit reads (docs/TESTING.md "Measurement kit").

namespace keel::testing::measure {

/// The frames [begin, end) of a render: an event region, where a fault is expected if there is one.
struct Region {
    std::size_t begin = 0;
    std::size_t end = 0;
};

} // namespace keel::testing::measure
