#pragma once

#include <keel/base/platform.hpp>
#include <keel/base/roles.hpp>
#include <keel/graph/plan.hpp>
#include <keel/rt/generation.hpp>
#include <keel/rt/handoff.hpp>

#include <cstdint>
#include <memory>

// The publish / adopt / retire protocol for plans (ADR-0008, RS-6), on top of rt::Handoff:
//
//   Control   publish(plan)      writes the pending slot; a superseded, never-adopted plan
//                                comes back for deletion (returned)
//             reclaim()          deletes retired plans every attached realtime thread has
//                                finished with
//             drain()            deletes everything; only while the realtime side is quiescent
//                                (after deactivate)
//   Realtime  beginBlock()       advances the generation, adopts a pending plan at this block
//                                boundary, hands the previous plan's state to the new one by
//                                pointer swap (Plan::adoptStateFrom, RS-16), returns the active
//                                plan (null before the first publish)
//             endBlock()         publishes the finished generation for reclamation
//
// One audio thread is attached at construction (Control side, so the attach's compare-exchange
// never runs on the realtime thread). Workers attach no slots: a retired plan whose task set a
// dispatched worker still holds says so (Plan::releasable) and reclaim() leaves it in the lane
// until the worker has left (M27).

namespace keel::graph {

class PlanSwap {
public:
    explicit PlanSwap(const base::NonRealtime& nrt, std::uint32_t retireCapacity = 8) noexcept
        : handoff_(nrt, generations_, retireCapacity), slot_(generations_.attach()) {}

    ~PlanSwap() noexcept { generations_.detach(slot_); }

    PlanSwap(const PlanSwap&) = delete;
    PlanSwap& operator=(const PlanSwap&) = delete;

    // ---- Control ---------------------------------------------------------------------------------
    [[nodiscard]] std::unique_ptr<Plan> publish(std::unique_ptr<Plan> plan) noexcept { return handoff_.publish(std::move(plan)); }
    std::uint32_t reclaim() noexcept { return handoff_.reclaim(); }
    void drain() noexcept { handoff_.drainAll(); }
    [[nodiscard]] bool hasPending() const noexcept { return handoff_.hasPending(); }
    [[nodiscard]] std::uint32_t retiredCount() const noexcept { return handoff_.retiredCount(); }
    [[nodiscard]] std::uint64_t adoptions() const noexcept { return handoff_.adoptions(); }
    [[nodiscard]] std::uint64_t skippedAdoptions() const noexcept { return handoff_.skippedAdoptions(); }
    [[nodiscard]] std::uint64_t generation() const noexcept { return generations_.current(); }
    [[nodiscard]] std::uint64_t stateAdoptions() const noexcept { return stateAdoptions_; }

    // ---- Realtime --------------------------------------------------------------------------------
    [[nodiscard]] Plan* beginBlock() noexcept KEEL_RT {
        generation_ = generations_.advance();
        Plan* previous = handoff_.active();
        // The retired plan is still read below (state adoption), so it is tagged with this
        // block's generation rather than the previous one: Control reclaims it only after
        // endBlock() has published this generation as finished.
        Plan* current = handoff_.adopt(generation_ + 1);
        if (current != previous && current != nullptr && previous != nullptr) {
            stateAdoptions_ += current->adoptStateFrom(*previous);
        }
        return current;
    }

    void endBlock() noexcept KEEL_RT { generations_.finish(slot_, generation_); }

    [[nodiscard]] Plan* active() const noexcept KEEL_RT { return handoff_.active(); }

private:
    rt::GenerationSet generations_;
    rt::Handoff<Plan> handoff_;
    std::int32_t slot_ = -1;
    std::uint64_t generation_ = 0;
    std::uint64_t stateAdoptions_ = 0;
};

} // namespace keel::graph
