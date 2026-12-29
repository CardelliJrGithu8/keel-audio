#pragma once

#include <keel/base/platform.hpp>

// Contract checks. See docs/CODING_STANDARD.md §5.
//   KEEL_EXPECT(cond)  precondition, active in Debug and Guarded builds
//   KEEL_ASSERT(cond)  internal invariant, active in Debug and Guarded builds
//   KEEL_VERIFY(cond)  always active; for non-realtime validation where termination is the policy
// A failed check calls the installed handler. The default handler prints and aborts; tests may
// install a recording handler that returns, in which case the caller continues on a bounded path.

namespace keel::base {

using AssertHandler = void (*)(const char* kind, const char* expression, const char* file, int line) noexcept KEEL_RT;

/// Installs a handler; nullptr restores the default. Threads: Control.
void setAssertHandler(AssertHandler handler) noexcept;

/// Returns the installed handler.
AssertHandler assertHandler() noexcept;

/// Invoked by the check macros. Threads: any (the default handler terminates the process).
void assertFailed(const char* kind, const char* expression, const char* file, int line) noexcept KEEL_RT;

} // namespace keel::base

// The file a failed check names. A shipped configuration names no machine path (docs/SDK.md), and MSVC has
// no documented way to trim __FILE__ (ADR-0024), so outside Debug and Guarded builds a check that stays on
// - KEEL_VERIFY, and any like it - names this placeholder instead; its expression and line still say which
// check failed. A raw __FILE__ in a module's sources fails scripts/check_layering.py.
#if KEEL_CHECKS_ENABLED
#define KEEL_CONTRACT_FILE __FILE__
#else
#define KEEL_CONTRACT_FILE "(no file named in a shipped build)"
#endif

#if KEEL_CHECKS_ENABLED
#define KEEL_ASSERT(cond)                                                                                    \
    (static_cast<bool>(cond) ? static_cast<void>(0)                                                          \
                             : ::keel::base::assertFailed("assertion", #cond, KEEL_CONTRACT_FILE, __LINE__))
#define KEEL_EXPECT(cond)                                                                                    \
    (static_cast<bool>(cond) ? static_cast<void>(0)                                                          \
                             : ::keel::base::assertFailed("precondition", #cond, KEEL_CONTRACT_FILE, __LINE__))
#else
#define KEEL_ASSERT(cond) static_cast<void>(0)
#define KEEL_EXPECT(cond) static_cast<void>(0)
#endif

#define KEEL_VERIFY(cond)                                                                                    \
    (static_cast<bool>(cond) ? static_cast<void>(0)                                                          \
                             : ::keel::base::assertFailed("verification", #cond, KEEL_CONTRACT_FILE, __LINE__))
