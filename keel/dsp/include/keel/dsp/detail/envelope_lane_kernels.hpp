#pragma once

// keel:fragment keel_add_simd_kernels
// The lane-parallel step of the envelope lanes (envelope_lanes.hpp) over simd vectors: eight
// float lanes. Include from a translation unit compiled by keel_add_simd_kernels only: the vector
// types resolve to that unit's instruction-set target (the namespace carries the target's name).
// adsrTick computes every stage of Adsr::tick for all lanes and selects each lane's result by its
// stage, in the scalar expressions' order and without fused multiply-adds, so a lane's level,
// stage and attack count are AdsrLanes::tick's (and so dsp::Adsr's) bit for bit on every target.

#include <keel/dsp/envelope_lanes.hpp>
#include <keel/simd/vec.hpp>

#include <cstdint>

#if !defined(KEEL_SIMD_MULTI_TARGET)
#error "envelope_lane_kernels.hpp is for sources compiled by keel_add_simd_kernels"
#endif

namespace keel::dsp::lanes::KEEL_SIMD_TARGET_NAME {

using F8 = simd::Vec<float, 8>;
using M8 = simd::Mask<float, 8>;

/// Adsr::approach per lane: `target + coefficient * (y - target)`, snapped at the denormal guard.
KEEL_SIMD_INLINE F8 adsrApproach(F8 y, F8 target, F8 coefficient) noexcept {
    const F8 next = target + coefficient * (y - target);
    return simd::select(simd::lessEqual(simd::abs(next - target), F8::broadcast(kEnvelopeDenormalGuard)), target, next);
}

/// One tick of eight envelope lanes: the level, attack count and stage advance as Adsr::tick
/// advances them, whatever stage each lane is in.
KEEL_SIMD_INLINE void adsrTick(F8& y, F8 attackStep, F8& attackRemaining, F8& stage, F8 sustain, F8 decayCoef, F8 releaseCoef) noexcept {
    const F8 zero = F8::zero();
    const F8 one = F8::broadcast(1.0f);
    const F8 idleLevel = F8::broadcast(kEnvelopeIdleLevel);
    const M8 inAttack = simd::equal(stage, F8::broadcast(AdsrLanes<8>::kAttack));
    const M8 inDecay = simd::equal(stage, F8::broadcast(AdsrLanes<8>::kDecay));
    const M8 inSustain = simd::equal(stage, F8::broadcast(AdsrLanes<8>::kSustain));
    const M8 inRelease = simd::equal(stage, F8::broadcast(AdsrLanes<8>::kRelease));
    // Attack: a straight line, the last tick assigning exactly 1.
    const F8 attackY = y + attackStep;
    const F8 remaining = attackRemaining - one;
    const M8 attackDone = simd::lessEqual(remaining, zero);
    const F8 yAttack = simd::select(attackDone, one, attackY);
    const F8 stageAttack = simd::select(attackDone, F8::broadcast(AdsrLanes<8>::kDecay), F8::broadcast(AdsrLanes<8>::kAttack));
    // Decay and Sustain: the same one-pole approach; Decay reports Sustain once it has arrived.
    const F8 yApproach = adsrApproach(y, sustain, decayCoef);
    const M8 arrived = simd::lessEqual(simd::abs(yApproach - sustain), idleLevel);
    const F8 stageDecay = simd::select(arrived, F8::broadcast(AdsrLanes<8>::kSustain), F8::broadcast(AdsrLanes<8>::kDecay));
    // Release: a one-pole approach to 0, exactly 0 and idle at the idle level.
    const F8 yReleaseRaw = y * releaseCoef;
    const M8 released = simd::lessEqual(yReleaseRaw, idleLevel);
    const F8 yRelease = simd::select(released, zero, yReleaseRaw);
    const F8 stageRelease = simd::select(released, F8::broadcast(AdsrLanes<8>::kIdle), F8::broadcast(AdsrLanes<8>::kRelease));
    // Idle: exactly 0.
    y = simd::select(inAttack, yAttack, simd::select(inDecay, yApproach, simd::select(inSustain, yApproach, simd::select(inRelease, yRelease, zero))));
    attackRemaining = simd::select(inAttack, remaining, attackRemaining);
    stage = simd::select(inAttack, stageAttack, simd::select(inDecay, stageDecay, simd::select(inRelease, stageRelease, stage)));
}

/// Ticks the first `count` lanes of a lane set (N a multiple of eight) and writes their levels to
/// `out`; lanes past `count` are left as they are.
template <int N>
KEEL_SIMD_INLINE void adsrTickLanes(AdsrLanes<N>& lanes, int count, float* out) noexcept {
    static_assert(N % 8 == 0, "lane sets are whole vectors");
    const F8 sustain = F8::broadcast(lanes.sustain);
    const F8 decayCoef = F8::broadcast(lanes.decayCoef);
    const F8 releaseCoef = F8::broadcast(lanes.releaseCoef);
    int lane = 0;
    for (; lane + 8 <= count; lane += 8) {
        F8 y = F8::load(lanes.y + lane);
        F8 remaining = F8::load(lanes.attackRemaining + lane);
        F8 stage = F8::load(lanes.stage + lane);
        adsrTick(y, F8::load(lanes.attackStep + lane), remaining, stage, sustain, decayCoef, releaseCoef);
        y.store(lanes.y + lane);
        remaining.store(lanes.attackRemaining + lane);
        stage.store(lanes.stage + lane);
        y.store(out + lane);
    }
    if (const int tail = count - lane; tail > 0) {
        F8 y = F8::loadPartial(lanes.y + lane, tail);
        F8 remaining = F8::loadPartial(lanes.attackRemaining + lane, tail);
        F8 stage = F8::loadPartial(lanes.stage + lane, tail);
        adsrTick(y, F8::loadPartial(lanes.attackStep + lane, tail), remaining, stage, sustain, decayCoef, releaseCoef);
        y.storePartial(lanes.y + lane, tail);
        remaining.storePartial(lanes.attackRemaining + lane, tail);
        stage.storePartial(lanes.stage + lane, tail);
        y.storePartial(out + lane, tail);
    }
}

} // namespace keel::dsp::lanes::KEEL_SIMD_TARGET_NAME
