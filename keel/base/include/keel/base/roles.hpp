#pragma once

#include <keel/base/assert.hpp>
#include <keel/base/rt_registry.hpp>

// Capability token for non-realtime code (docs/REALTIME_SAFETY.md L1, docs/ARCHITECTURE.md §5).
// Framework APIs that allocate, block or perform I/O take a `const NonRealtime&`. The token is
// constructed only by non-realtime entry points; constructing it on a registered realtime thread
// is a precondition violation in checked builds. The realtime counterpart (rt::Realtime) carries
// services and lives in the rt module.

namespace keel::base {

class NonRealtime {
public:
    NonRealtime() noexcept { KEEL_EXPECT(!rtreg::isCurrentThreadRealtime()); }
    NonRealtime(const NonRealtime&) = delete;
    NonRealtime& operator=(const NonRealtime&) = delete;
    NonRealtime(NonRealtime&&) = delete;
    NonRealtime& operator=(NonRealtime&&) = delete;
};

} // namespace keel::base
