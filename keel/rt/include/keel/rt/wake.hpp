#pragma once

#include <keel/base/platform.hpp>

#include <atomic>
#include <cstdint>

// The wake and park primitives between the audio thread and threads that wait on it
// (docs/REALTIME_SAFETY.md RS-5, ADR-0009).
// wakeWorkers() is the single kernel wake a realtime thread may issue: one call per block wakes
// every worker parked on the address; it is the one guard-allowed scope in the framework (the
// RealtimeSanitizer exemption RS-5 plans for it is not implemented). parkOn() is the waiting side (a
// kernel wait on a worker, or on a thread that is not realtime, waiting on the audio thread; never
// on the audio thread). spinPause() is the bounded-spin hint used between checks of an atomic.
//
// The same pair serves a thread that is not realtime waiting on the audio thread - a product's
// render thread told that the audio thread has posted it work - so it need not poll. The audio thread
// publishes, bumps the epoch and calls wakeWorkers() at most once per block for that epoch; the
// waiting thread parks with parkOn() and checks its mailbox after every return, since a wake can be
// spurious or cover several posts. The audio thread never waits for it (RS-5). Spectral Scrambler's
// render thread polled every 20 ms for want of knowing this (2026-09-25). keel/rt/tests/wake_test.cpp
// holds the pattern: the loop, the wake from inside the audio thread's scope, and a burst.

namespace keel::rt {

/// Wakes every thread parked on `epoch` (Windows: WakeByAddressAll; elsewhere atomic notify).
void wakeWorkers(std::atomic<std::uint64_t>& epoch) noexcept KEEL_RT;

/// Parks the calling thread until `epoch` differs from `seen` (or a spurious wake). A worker, or
/// a thread that is not realtime, waiting on the audio thread, which is allowed (RS-5); never the
/// audio thread waiting on anyone.
void parkOn(std::atomic<std::uint64_t>& epoch, std::uint64_t seen) noexcept KEEL_BLOCKING;

/// A pause between spins (x86 PAUSE, ARM YIELD).
void spinPause() noexcept KEEL_RT;

} // namespace keel::rt
