// Grain batch kernels, compiled once per instruction-set target (keel_add_simd_kernels).
// Everything below lives in keel::grains::detail::<target>; the dispatcher in ../kernels.cpp
// selects a table.
//
// One batch is eight pool slots, one lane each, walked frame by frame: the lane math follows the
// scalar loop of renderer.cpp operation for operation (the window and pan tables read by gathers,
// positions advanced in double, the envelope and gains multiplied in the same order), so a batched
// render agrees with the scalar reference to rounding and the positions and ages it writes back
// are the same numbers. Every lane addresses its own source: a ring lane masks every tap index,
// a linear lane clamps its position into the source and gates the result outside it, and the
// two forms are one computation with per-lane constants. A batch whose lanes all read mono
// sources gathers its taps once (a mono lane's right channel is its left one, so a stereo
// batch reads the same numbers twice for it). A lane adds nothing and stays frozen before its
// start frame and from its end frame on; the batch runs until its last lane's end. The sinc
// editions (M29) follow dsp::interp::SincPolicy::readWrapped: the fraction to a row index and a
// residual in double, the two rows gathered per lane from the batch's table and dotted with the
// taps in ascending order, blended by the residual; a stereo lane's two channels share the rows.

#include <keel/grains/detail/kernels.hpp>
#include <keel/simd/vec.hpp>

#include <cmath>
#include <cstdint>

namespace keel::grains::detail::KEEL_SIMD_TARGET_NAME {

using F8 = simd::Vec<float, 8>;
using I8 = simd::Vec<int32_t, 8>;
using D4 = simd::Vec<double, 4>;
using M8 = simd::Mask<float, 8>;

KEEL_SIMD_INLINE F8 clamp01(F8 x) noexcept { return simd::min(simd::max(x, F8::zero()), F8::broadcast(1.0f)); }

/// The per-lane source addressing: clamped positions become tap indices and fractions, and a
/// gate silences reads outside a linear source (a ring lane's gate bounds are never reached).
struct LaneReader {
    D4 gateLowLo;
    D4 gateLowHi;
    D4 gateHighLo;
    D4 gateHighHi;
    I8 mask;
    const float* rows;  ///< the sinc table's rows (the sinc kernels)
    D4 oversample;      ///< its oversample, as a double per lane

    // Explicit and target-attributed: clang refuses to inline Vec's always_inline members into an
    // implicit constructor, which carries no target attribute.
    KEEL_SIMD_INLINE explicit LaneReader(const GrainBatch& batch) noexcept
        : gateLowLo(D4::load(batch.gateLow)), gateLowHi(D4::load(batch.gateLow + 4)),
          gateHighLo(D4::load(batch.gateHigh)), gateHighHi(D4::load(batch.gateHigh + 4)), mask(I8::load(batch.mask)),
          rows(batch.sincRows), oversample(D4::broadcast(static_cast<double>(batch.sincOversample))) {}

    KEEL_SIMD_INLINE void locate(D4 posLo, D4 posHi, I8& index, F8& frac, F8& gate) const noexcept {
        const D4 clampedLo = simd::min(simd::max(posLo, gateLowLo), gateHighLo);
        const D4 clampedHi = simd::min(simd::max(posHi, gateLowHi), gateHighHi);
        const D4 floorLo = simd::floor(clampedLo);
        const D4 floorHi = simd::floor(clampedHi);
        // Modulo 2^32, not saturated: a ring lane's position is the frames written so far less
        // its delay, and it passes 2^31 after hours of a live ring (12 h 26 min at 48 kHz). The
        // mask then keeps the right low bits, as the scalar path's 64-bit index does. A linear
        // lane's index is inside int32 and is what it was.
        index = I8::join(simd::toInt32Wrapped(floorLo), simd::toInt32Wrapped(floorHi));
        frac = F8::join(simd::toFloat(clampedLo - floorLo), simd::toFloat(clampedHi - floorHi));
        const D4 zero = D4::zero();
        const D4 one = D4::broadcast(1.0);
        const D4 insideLo = simd::select(simd::greaterEqual(posLo, gateLowLo) & simd::lessEqual(posLo, gateHighLo), one, zero);
        const D4 insideHi = simd::select(simd::greaterEqual(posHi, gateLowHi) & simd::lessEqual(posHi, gateHighHi), one, zero);
        gate = F8::join(simd::toFloat(insideLo), simd::toFloat(insideHi));
    }

    /// The sample `offset` frames after each lane's index, from that lane's channel.
    KEEL_SIMD_INLINE F8 tap(const float* const* channels, I8 index, int32_t offset) const noexcept {
        return simd::gatherLanes(channels, (index + I8::broadcast(offset)) & mask);
    }
};

/// One lane's tap in scalar code: the index arithmetic wraps like the lanes' int32 add and the
/// mask applies to it; a linear lane (mask -1) may address the guard frame before the source.
KEEL_SIMD_INLINE float tapScalar(const float* channel, std::int32_t index, std::int32_t offset, std::int32_t mask) noexcept {
    const auto wrapped = static_cast<std::int32_t>(static_cast<std::uint32_t>(index) + static_cast<std::uint32_t>(offset));
    return channel[wrapped & mask];
}

struct LinearBatch {
    KEEL_SIMD_INLINE static void readBoth(const LaneReader& reader, const float* const* left, const float* const* right, bool stereo,
                                          I8 index, F8 frac, F8& outLeft, F8& outRight) noexcept {
        outLeft = read(reader, left, index, frac);
        outRight = stereo ? read(reader, right, index, frac) : outLeft;
    }
    KEEL_SIMD_INLINE static void readBothScalar(const GrainBatch& batch, int lane, bool stereo, std::int32_t index, float frac,
                                                float& outLeft, float& outRight) noexcept {
        outLeft = readScalar(batch.left[lane], index, batch.mask[lane], frac);
        outRight = stereo ? readScalar(batch.right[lane], index, batch.mask[lane], frac) : outLeft;
    }
    KEEL_SIMD_INLINE static F8 read(const LaneReader& reader, const float* const* channels, I8 index, F8 frac) noexcept {
        const F8 y0 = reader.tap(channels, index, 0);
        const F8 y1 = reader.tap(channels, index, 1);
        return y0 + frac * (y1 - y0);
    }
    KEEL_SIMD_INLINE static float readScalar(const float* channel, std::int32_t index, std::int32_t mask, float frac) noexcept {
        const float y0 = tapScalar(channel, index, 0, mask);
        const float y1 = tapScalar(channel, index, 1, mask);
        return y0 + frac * (y1 - y0);
    }
};

struct HermiteBatch {
    KEEL_SIMD_INLINE static void readBoth(const LaneReader& reader, const float* const* left, const float* const* right, bool stereo,
                                          I8 index, F8 frac, F8& outLeft, F8& outRight) noexcept {
        outLeft = read(reader, left, index, frac);
        outRight = stereo ? read(reader, right, index, frac) : outLeft;
    }
    KEEL_SIMD_INLINE static void readBothScalar(const GrainBatch& batch, int lane, bool stereo, std::int32_t index, float frac,
                                                float& outLeft, float& outRight) noexcept {
        outLeft = readScalar(batch.left[lane], index, batch.mask[lane], frac);
        outRight = stereo ? readScalar(batch.right[lane], index, batch.mask[lane], frac) : outLeft;
    }
    KEEL_SIMD_INLINE static F8 read(const LaneReader& reader, const float* const* channels, I8 index, F8 frac) noexcept {
        const F8 y0 = reader.tap(channels, index, -1);
        const F8 y1 = reader.tap(channels, index, 0);
        const F8 y2 = reader.tap(channels, index, 1);
        const F8 y3 = reader.tap(channels, index, 2);
        // dsp::interp::Hermite4::evaluate, lane-wise and in the same order.
        const F8 half = F8::broadcast(0.5f);
        const F8 c0 = y1;
        const F8 c1 = half * (y2 - y0);
        const F8 c2 = y0 - F8::broadcast(2.5f) * y1 + F8::broadcast(2.0f) * y2 - half * y3;
        const F8 c3 = half * (y3 - y0) + F8::broadcast(1.5f) * (y1 - y2);
        return ((c3 * frac + c2) * frac + c1) * frac + c0;
    }
    KEEL_SIMD_INLINE static float readScalar(const float* channel, std::int32_t index, std::int32_t mask, float frac) noexcept {
        const float y0 = tapScalar(channel, index, -1, mask);
        const float y1 = tapScalar(channel, index, 0, mask);
        const float y2 = tapScalar(channel, index, 1, mask);
        const float y3 = tapScalar(channel, index, 2, mask);
        const float c0 = y1;
        const float c1 = 0.5f * (y2 - y0);
        const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
        const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * frac + c2) * frac + c1) * frac + c0;
    }
};

/// Windowed sinc with N taps (dsp::interp::SincPolicy<N>) from the batch's table: the fraction
/// times the oversample in double gives a row and a residual; the two rows are gathered per
/// lane (row p at p * N, row p + 1 after it), dotted with the taps in ascending order and blended
/// by the residual. A stereo lane's channels share the rows and the index arithmetic.
template <int N>
struct SincBatch {
    static constexpr int kTapsBefore = N / 2 - 1;
    static constexpr int kShift = N == 8 ? 3 : 4;
    static_assert(N == 8 || N == 16, "the shipped sinc policies");

    KEEL_SIMD_INLINE static void readBoth(const LaneReader& reader, const float* const* left, const float* const* right, bool stereo,
                                          I8 index, F8 frac, F8& outLeft, F8& outRight) noexcept {
        const D4 pfLo = simd::toDouble(frac.low()) * reader.oversample;
        const D4 pfHi = simd::toDouble(frac.high()) * reader.oversample;
        const I8 row = simd::shiftLeft<kShift>(I8::join(simd::toInt32(pfLo), simd::toInt32(pfHi)));
        const F8 tf = F8::join(simd::toFloat(pfLo - simd::floor(pfLo)), simd::toFloat(pfHi - simd::floor(pfHi)));
        F8 a0Left = F8::zero();
        F8 a1Left = F8::zero();
        F8 a0Right = F8::zero();
        F8 a1Right = F8::zero();
        for (int k = 0; k < N; ++k) {
            const F8 r0 = simd::gather(reader.rows, row + I8::broadcast(k));
            const F8 r1 = simd::gather(reader.rows, row + I8::broadcast(N + k));
            const F8 sLeft = reader.tap(left, index, k - kTapsBefore);
            a0Left = a0Left + r0 * sLeft;
            a1Left = a1Left + r1 * sLeft;
            if (stereo) {
                const F8 sRight = reader.tap(right, index, k - kTapsBefore);
                a0Right = a0Right + r0 * sRight;
                a1Right = a1Right + r1 * sRight;
            }
        }
        outLeft = a0Left + tf * (a1Left - a0Left);
        outRight = stereo ? a0Right + tf * (a1Right - a0Right) : outLeft;
    }
    KEEL_SIMD_INLINE static void readBothScalar(const GrainBatch& batch, int lane, bool stereo, std::int32_t index, float frac,
                                                float& outLeft, float& outRight) noexcept {
        const double pf = static_cast<double>(frac) * static_cast<double>(batch.sincOversample);
        const auto p = static_cast<std::int32_t>(pf);
        const auto tf = static_cast<float>(pf - std::floor(pf));
        const float* r0 = batch.sincRows + static_cast<std::ptrdiff_t>(p) * N;
        const float* r1 = r0 + N;
        float a0Left = 0.0f;
        float a1Left = 0.0f;
        float a0Right = 0.0f;
        float a1Right = 0.0f;
        for (int k = 0; k < N; ++k) {
            const float sLeft = tapScalar(batch.left[lane], index, k - kTapsBefore, batch.mask[lane]);
            a0Left = a0Left + r0[k] * sLeft;
            a1Left = a1Left + r1[k] * sLeft;
            if (stereo) {
                const float sRight = tapScalar(batch.right[lane], index, k - kTapsBefore, batch.mask[lane]);
                a0Right = a0Right + r0[k] * sRight;
                a1Right = a1Right + r1[k] * sRight;
            }
        }
        outLeft = a0Left + tf * (a1Left - a0Left);
        outRight = stereo ? a0Right + tf * (a1Right - a0Right) : outLeft;
    }
};

template <class Interp>
KEEL_SIMD_ATTR void renderBatchImpl(GrainBatch& batch, const float* panTable, float* accLeft, float* accRight,
                                    std::uint32_t frames) noexcept {
    const LaneReader reader(batch);
    D4 positionLo = D4::load(batch.position);
    D4 positionHi = D4::load(batch.position + 4);
    const D4 incrementLo = D4::load(batch.increment);
    const D4 incrementHi = D4::load(batch.increment + 4);
    const D4 spanLo = D4::load(batch.incrementSpan);
    const D4 spanHi = D4::load(batch.incrementSpan + 4);
    F8 age = F8::load(batch.age);
    F8 fade = F8::broadcast(1.0f);
    const F8 startMinusOne = F8::load(batch.start) - F8::broadcast(1.0f); // frame > start - 1: exact on whole numbers
    const F8 endV = F8::load(batch.end);
    F8 frame = F8::zero();
    const F8 phaseInc = F8::load(batch.phaseInc);
    const F8 ampBase = F8::load(batch.ampBase);
    const F8 ampSpan = F8::load(batch.ampSpan);
    const F8 panBase = F8::load(batch.panBase);
    const F8 panSpan = F8::load(batch.panSpan);
    const F8 fadeStep = F8::load(batch.fadeStep);
    const float* const* tables = batch.windowTable;
    const float* const* left = batch.left;
    const float* const* right = batch.right;
    const bool stereo = batch.anyStereo != 0; // mono batches read their taps once
    const F8 zero = F8::zero();
    const F8 one = F8::broadcast(1.0f);
    const F8 minusOne = F8::broadcast(-1.0f);
    const F8 grid = F8::broadcast(1024.0f);    // dsp::WindowTable::GridPoints
    const F8 panScale = F8::broadcast(256.0f); // Renderer::kPanTableSteps / 2
    const I8 oneI = I8::broadcast(1);

    for (std::uint32_t f = 0; f < frames; ++f) {
        const M8 active = simd::greaterThan(frame, startMinusOne) & simd::greaterThan(endV, frame);
        const F8 phase = clamp01(age * phaseInc);
        // The window, from each lane's own table.
        const F8 wx = phase * grid;
        const I8 wi = simd::toIntTruncate(wx);
        const F8 wf = wx - simd::toFloat(wi);
        const F8 w0 = simd::gatherLanes(tables, wi);
        const F8 w1 = simd::gatherLanes(tables, wi + oneI);
        const F8 window = w0 + wf * (w1 - w0);
        const F8 envelope = fade * window * (ampBase + ampSpan * phase);
        // Constant-power pan from the shared table (pairs of left, right).
        const F8 pan = simd::min(simd::max(panBase + panSpan * phase, minusOne), one);
        const F8 px = (pan + one) * panScale;
        const I8 pi = simd::toIntTruncate(px);
        const F8 pt = px - simd::toFloat(pi);
        const I8 pe = simd::shiftLeft<1>(pi);
        const F8 gainLeft0 = simd::gather(panTable, pe);
        const F8 gainRight0 = simd::gather(panTable, pe + oneI);
        const F8 gainLeft1 = simd::gather(panTable, pe + I8::broadcast(2));
        const F8 gainRight1 = simd::gather(panTable, pe + I8::broadcast(3));
        const F8 gainLeft = gainLeft0 + pt * (gainLeft1 - gainLeft0);
        const F8 gainRight = gainRight0 + pt * (gainRight1 - gainRight0);
        // The sources.
        I8 index;
        F8 frac;
        F8 gate;
        reader.locate(positionLo, positionHi, index, frac, gate);
        F8 readLeft;
        F8 readRight;
        Interp::readBoth(reader, left, right, stereo, index, frac, readLeft, readRight);
        const F8 sampleLeft = gate * readLeft;
        const F8 sampleRight = stereo ? gate * readRight : sampleLeft;
        const F8 outLeft = simd::select(active, sampleLeft * envelope * gainLeft, zero);
        const F8 outRight = simd::select(active, sampleRight * envelope * gainRight, zero);
        accLeft[f] += simd::horizontalSum(outLeft);
        accRight[f] += simd::horizontalSum(outRight);
        // Advance the lanes that rendered: position += increment + span * phase (exactly the
        // scalar sum, times one), age + 1, fade - step; the rest keep their values.
        const F8 step = simd::select(active, one, zero);
        positionLo = positionLo + (incrementLo + spanLo * simd::toDouble(phase.low())) * simd::toDouble(step.low());
        positionHi = positionHi + (incrementHi + spanHi * simd::toDouble(phase.high())) * simd::toDouble(step.high());
        age = simd::select(active, age + one, age);
        fade = simd::select(active, fade - fadeStep, fade);
        frame = frame + one;
    }
    positionLo.store(batch.position);
    positionHi.store(batch.position + 4);
    age.store(batch.age);
    simd::finishKernel();
}

/// simd::toInt32Wrapped on a whole number: its value modulo 2^32, the same int32 the lanes get.
/// (Until 2026-11-12 both editions saturated at INT32_MIN, so they agreed with each other and
/// with no ring.)
KEEL_SIMD_INLINE std::int32_t toInt32Scalar(double whole) noexcept {
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(static_cast<std::int64_t>(whole)));
}

// The sparse edition: renderBatchImpl's arithmetic one live lane at a time in scalar code (the
// same operations in the same order, clamps written as the lanes' one-sided compares, the
// conversions as the lanes convert) and the same horizontal sum over the eight lane values,
// silent lanes contributing +0. Its output and its write-back are therefore bit-identical to
// the lanes on this target, which is what lets the renderer choose it by how many lanes are
// live: that count can depend on where the host cut the block, and the choice must not show.
template <class Interp>
KEEL_SIMD_ATTR void renderSparseImpl(GrainBatch& batch, const float* panTable, float* accLeft, float* accRight,
                                     std::uint32_t frames) noexcept {
    int live[GrainBatch::kLanes];
    int count = 0;
    for (int i = 0; i < GrainBatch::kLanes; ++i) {
        if (batch.end[i] > batch.start[i]) {
            live[count++] = i;
        }
    }
    const bool stereo = batch.anyStereo != 0;
    float fade[GrainBatch::kLanes];
    for (float& f : fade) {
        f = 1.0f;
    }
    alignas(32) float outLeft[GrainBatch::kLanes] = {};
    alignas(32) float outRight[GrainBatch::kLanes] = {};
    for (std::uint32_t f = 0; f < frames; ++f) {
        const auto frame = static_cast<float>(f);
        for (int n = 0; n < count; ++n) {
            const int i = live[n];
            const bool active = frame > batch.start[i] - 1.0f && batch.end[i] > frame;
            const float phaseRaw = batch.age[i] * batch.phaseInc[i];
            const float phaseLow = phaseRaw > 0.0f ? phaseRaw : 0.0f;
            const float phase = phaseLow < 1.0f ? phaseLow : 1.0f;
            const double advance = (batch.increment[i] + batch.incrementSpan[i] * static_cast<double>(phase)) * (active ? 1.0 : 0.0);
            if (!active) {
                outLeft[i] = 0.0f;
                outRight[i] = 0.0f;
                batch.position[i] = batch.position[i] + advance;
                continue;
            }
            const float wx = phase * 1024.0f;
            const int wi = static_cast<int>(wx);
            const float wf = wx - static_cast<float>(wi);
            const float* const table = batch.windowTable[i];
            const float w0 = table[wi];
            const float w1 = table[wi + 1];
            const float window = w0 + wf * (w1 - w0);
            const float envelope = fade[i] * window * (batch.ampBase[i] + batch.ampSpan[i] * phase);
            const float panRaw = batch.panBase[i] + batch.panSpan[i] * phase;
            const float panLow = panRaw > -1.0f ? panRaw : -1.0f;
            const float pan = panLow < 1.0f ? panLow : 1.0f;
            const float px = (pan + 1.0f) * 256.0f;
            const int pi = static_cast<int>(px);
            const float pt = px - static_cast<float>(pi);
            const int pe = pi << 1;
            const float gainLeft0 = panTable[pe];
            const float gainRight0 = panTable[pe + 1];
            const float gainLeft1 = panTable[pe + 2];
            const float gainRight1 = panTable[pe + 3];
            const float gainLeft = gainLeft0 + pt * (gainLeft1 - gainLeft0);
            const float gainRight = gainRight0 + pt * (gainRight1 - gainRight0);
            const double position = batch.position[i];
            const double clampedLow = position > batch.gateLow[i] ? position : batch.gateLow[i];
            const double clamped = clampedLow < batch.gateHigh[i] ? clampedLow : batch.gateHigh[i];
            const double floored = std::floor(clamped);
            const std::int32_t index = toInt32Scalar(floored);
            const auto frac = static_cast<float>(clamped - floored);
            const float gate = (position >= batch.gateLow[i] && position <= batch.gateHigh[i]) ? 1.0f : 0.0f;
            float readLeft = 0.0f;
            float readRight = 0.0f;
            Interp::readBothScalar(batch, i, stereo, index, frac, readLeft, readRight);
            const float sampleLeft = gate * readLeft;
            const float sampleRight = stereo ? gate * readRight : sampleLeft;
            outLeft[i] = sampleLeft * envelope * gainLeft;
            outRight[i] = sampleRight * envelope * gainRight;
            batch.position[i] = position + advance;
            batch.age[i] = batch.age[i] + 1.0f;
            fade[i] = fade[i] - batch.fadeStep[i];
        }
        accLeft[f] += simd::horizontalSum(F8::load(outLeft));
        accRight[f] += simd::horizontalSum(F8::load(outRight));
    }
    simd::finishKernel();
}

void renderLinear(GrainBatch& batch, const float* panTable, float* accLeft, float* accRight, std::uint32_t frames) noexcept KEEL_RT {
    renderBatchImpl<LinearBatch>(batch, panTable, accLeft, accRight, frames);
}

void renderHermite(GrainBatch& batch, const float* panTable, float* accLeft, float* accRight, std::uint32_t frames) noexcept KEEL_RT {
    renderBatchImpl<HermiteBatch>(batch, panTable, accLeft, accRight, frames);
}

void renderSinc8(GrainBatch& batch, const float* panTable, float* accLeft, float* accRight, std::uint32_t frames) noexcept KEEL_RT {
    renderBatchImpl<SincBatch<8>>(batch, panTable, accLeft, accRight, frames);
}

void renderSinc16(GrainBatch& batch, const float* panTable, float* accLeft, float* accRight, std::uint32_t frames) noexcept KEEL_RT {
    renderBatchImpl<SincBatch<16>>(batch, panTable, accLeft, accRight, frames);
}

void renderLinearSparse(GrainBatch& batch, const float* panTable, float* accLeft, float* accRight, std::uint32_t frames) noexcept KEEL_RT {
    renderSparseImpl<LinearBatch>(batch, panTable, accLeft, accRight, frames);
}

void renderHermiteSparse(GrainBatch& batch, const float* panTable, float* accLeft, float* accRight, std::uint32_t frames) noexcept KEEL_RT {
    renderSparseImpl<HermiteBatch>(batch, panTable, accLeft, accRight, frames);
}

void renderSinc8Sparse(GrainBatch& batch, const float* panTable, float* accLeft, float* accRight, std::uint32_t frames) noexcept KEEL_RT {
    renderSparseImpl<SincBatch<8>>(batch, panTable, accLeft, accRight, frames);
}

void renderSinc16Sparse(GrainBatch& batch, const float* panTable, float* accLeft, float* accRight, std::uint32_t frames) noexcept KEEL_RT {
    renderSparseImpl<SincBatch<16>>(batch, panTable, accLeft, accRight, frames);
}

const GrainKernels kTable{&renderLinear,       &renderHermite,       &renderSinc8,       &renderSinc16,
                          &renderLinearSparse, &renderHermiteSparse, &renderSinc8Sparse, &renderSinc16Sparse,
                          KEEL_SIMD_TARGET_STRING};

const GrainKernels& table() noexcept KEEL_RT { return kTable; }

} // namespace keel::grains::detail::KEEL_SIMD_TARGET_NAME
