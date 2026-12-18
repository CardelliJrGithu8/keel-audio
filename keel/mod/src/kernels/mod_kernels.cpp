// The modulation runtime's kernels, compiled once per instruction-set target
// (keel_add_simd_kernels); the dispatcher in ../mod_kernels.cpp selects a table. The envelope
// tick steps a source's lanes through dsp::lanes::adsrTickLanes; the sum shapes each term as
// mod::shape does (the polarity mapping, then the curve, then the depth) and accumulates the
// terms in their order, for eight voices per vector, so a voice's sum is the scalar loop's bit
// for bit.

#include <keel/mod/detail/mod_kernels.hpp>

#include <keel/dsp/detail/envelope_lane_kernels.hpp>

#include <cstdint>

namespace keel::mod::detail::KEEL_SIMD_TARGET_NAME {

using F8 = simd::Vec<float, 8>;
using M8 = simd::Mask<float, 8>;

KEEL_SIMD_ATTR void envelopeTickImpl(dsp::AdsrLanes<kMaxVoices>& lanes, std::uint32_t voices, float* out) noexcept {
    dsp::lanes::KEEL_SIMD_TARGET_NAME::adsrTickLanes(lanes, static_cast<int>(voices < kMaxVoices ? voices : kMaxVoices), out);
}

/// mod::shape for a term over eight voices.
KEEL_SIMD_INLINE F8 shapeTerm(F8 value, const SumTerm& term) noexcept {
    F8 v = value;
    if (term.mode == 1) {
        v = (v + F8::broadcast(1.0f)) * F8::broadcast(0.5f);
    } else if (term.mode == 2) {
        v = v * F8::broadcast(2.0f) - F8::broadcast(1.0f);
    }
    if (term.curve == Curve::Squared) {
        const F8 square = v * v;
        v = simd::select(simd::lessThan(v, F8::zero()), -square, square);
    } else if (term.curve == Curve::Cubed) {
        v = v * v * v;
    }
    return v * F8::broadcast(term.depth);
}

KEEL_SIMD_ATTR void sumTermsImpl(const SumTerm* terms, std::uint32_t count, const float* active, std::uint32_t voices, float* out) noexcept {
    const F8 zero = F8::zero();
    std::uint32_t v = 0;
    for (; v + 8 <= voices; v += 8) {
        F8 sum = zero;
        for (std::uint32_t t = 0; t < count; ++t) {
            const SumTerm& term = terms[t];
            const F8 value = term.broadcast ? F8::broadcast(*term.values) : F8::load(term.values + v);
            sum = sum + shapeTerm(value, term);
        }
        sum = simd::select(simd::greaterThan(F8::load(active + v), zero), sum, zero);
        sum.store(out + v);
    }
    if (const auto tail = static_cast<int>(voices - v); tail > 0) {
        F8 sum = zero;
        for (std::uint32_t t = 0; t < count; ++t) {
            const SumTerm& term = terms[t];
            const F8 value = term.broadcast ? F8::broadcast(*term.values) : F8::loadPartial(term.values + v, tail);
            sum = sum + shapeTerm(value, term);
        }
        sum = simd::select(simd::greaterThan(F8::loadPartial(active + v, tail), zero), sum, zero);
        sum.storePartial(out + v, tail);
    }
}

// The table's entries are plain functions with the realtime attribute that call the target-attributed
// bodies (clang does not inline a target-attributed function into a plain one, so the bodies are not
// force-inlined).
void envelopeTick(dsp::AdsrLanes<kMaxVoices>& lanes, std::uint32_t voices, float* out) noexcept KEEL_RT {
    envelopeTickImpl(lanes, voices, out);
}

void sumTerms(const SumTerm* terms, std::uint32_t count, const float* active, std::uint32_t voices, float* out) noexcept KEEL_RT {
    sumTermsImpl(terms, count, active, voices, out);
}

const ModKernels kTable{&envelopeTick, &sumTerms, KEEL_SIMD_TARGET_STRING};

const ModKernels& table() noexcept KEEL_RT { return kTable; }

} // namespace keel::mod::detail::KEEL_SIMD_TARGET_NAME
