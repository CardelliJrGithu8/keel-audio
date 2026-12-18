#pragma once

#include <keel/base/platform.hpp>
#include <keel/base/types.hpp>

#include <atomic>
#include <cstdint>

// What a model tells its Instance after configure, from either role (docs/ARCHITECTURE.md §4
// `processor`). A model is built before its Instance exists and never holds it, so this is its one
// way back: `Configure::link` points here from configure() until the next configure() or the
// Instance's end, and a model keeps the pointer if it needs it. Null when something configures a
// model without an Instance (a unit test calling configure() directly).
//
// Asked for by Spectral Scrambler (2026-09-24): its LIVE switch moves the latency between 0 and 2048
// frames, the host may automate it with no editor open, and nothing a model could reach would tell the
// host.

namespace keel::processor {

class Instance;

class ModelLink {
public:
    /// The model's latency is now `frames`. Either role, realtime-safe: one atomic store, so process()
    /// may call it the block a parameter moves. From then on the model's latency() returns `frames`.
    /// The Instance takes it up on the Control side (Instance::service()), tells the host once through
    /// HostLink::latencyChanged, and the host's restart brings a configure that sizes the bypass delay
    /// for it. Reporting the latency the host already has does nothing.
    void latencyChanged(base::Frames frames) noexcept KEEL_RT { reported_.store(frames, std::memory_order_release); }

private:
    friend class Instance;
    static constexpr base::Frames kNothing = ~base::Frames{0}; ///< no report since the Instance last looked

    /// Control: the report waiting, or kNothing; clears it.
    [[nodiscard]] base::Frames take() noexcept { return reported_.exchange(kNothing, std::memory_order_acq_rel); }
    /// Either role: whether a report is waiting.
    [[nodiscard]] bool pending() const noexcept KEEL_RT { return reported_.load(std::memory_order_acquire) != kNothing; }

    std::atomic<base::Frames> reported_{kNothing};
};

} // namespace keel::processor
