#include <keel/spectral/voice_shifter.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

// The arithmetic below is Spectral Scrambler's (engine/src/voice_shifter.cpp at 5479559d), operation
// for operation: only names changed, and its std::fill and std::copy calls became plain loops, which
// the fuzz preset's effect analysis can check inside KEEL_RT functions and std::fill it cannot
// (docs/CLAUDE_ARCHITECT_BRIEF.md §11). docs/SPECTRAL.md §8 records the sample-identity check against
// the product's copy; a change here needs it run again.

namespace keel::spectral {

namespace ops = detail::shifter;

namespace {

[[nodiscard]] std::size_t idx(int i) noexcept { return static_cast<std::size_t>(i); }

/// A linear read at a fractional position, silent outside the buffer.
[[nodiscard]] float readLerp(const float* p, int len, double pos) noexcept {
    if (pos < 0.0 || pos >= static_cast<double>(len - 1)) {
        return 0.0f;
    }
    const auto i = static_cast<int>(pos);
    const auto f = static_cast<float>(pos - static_cast<double>(i));
    return p[i] + f * (p[i + 1] - p[i]);
}

/// The energy of a one-sided spectrum of `nb` bins: DC and Nyquist once, every bin between twice.
[[nodiscard]] double frameEnergy(const float* re, const float* im, int nb) noexcept {
    double sum = 0.0;
    for (int b = 0; b < nb; ++b) {
        const double e = static_cast<double>(re[b]) * static_cast<double>(re[b]) + static_cast<double>(im[b]) * static_cast<double>(im[b]);
        sum += (b == 0 || b == nb - 1) ? e : 2.0 * e;
    }
    return sum;
}

} // namespace

void ShifterContext::configure(const base::NonRealtime& nrt, double sampleRate, int fftOrder) {
    const int order = std::clamp(fftOrder, ops::kMinFftOrder, ops::kFftOrder);
    size_ = 1 << order;
    hopSize_ = size_ / 4;
    bins_ = size_ / 2 + 1;
    fft_.prepare(nrt, size_);

    window_.assign(idx(size_), 0.0f);
    ops::fillHann(window_.data(), size_);
    fftBuf_.assign(idx(2 * size_), 0.0f);
    for (std::vector<float>* v : {&re_, &im_, &mag_, &outRe_, &outIm_}) {
        v->assign(idx(bins_), 0.0f);
    }
    envBandOfBin_.assign(idx(bins_), 0);
    lowBin_ = ops::lowBinFor(sampleRate, size_);
    ops::fillEnvBands(envBandOfBin_.data(), lowBin_, bins_);
    // A Hann window at 75 % overlap sums its squares to 1.5 at any length, so this is the coherent
    // reconstruction divisor for either size. The vocoder path is phase-coherent, so it is the right one.
    olaNorm_ = 1.0f / 1.5f;
    ready_ = true;
}

//==================================================================================================

void VoiceShifter::configure(const base::NonRealtime& nrt, int maxChannels) {
    static_cast<void>(nrt);
    // Allocated for the longest window, used up to whichever context a note starts with. A short frame
    // therefore costs no allocation, only less work.
    ch_.assign(idx(std::max(1, maxChannels)), Channel());
    for (Channel& c : ch_) {
        c.accum.assign(idx(ops::kFftSize), 0.0f);
        c.ready.assign(idx(ops::kHop), 0.0f);
        c.rotPhase.assign(idx(ops::kNumBins), 0.0f);
    }
}

void VoiceShifter::start(ShifterContext& context, audio::View<const float> source, int numChannels, double startPosition,
                         double sourceStep, double pitchRatio, bool preserveFormants) noexcept KEEL_RT {
    context_ = &context;
    source_ = source;
    numCh_ = std::clamp(std::min(numChannels, static_cast<int>(source.numChannels())), 1, static_cast<int>(ch_.size()));
    srcStep_ = sourceStep;
    pitchRatio_ = pitchRatio;
    formants_ = preserveFormants;
    seek(startPosition);
}

void VoiceShifter::seek(double startPosition) noexcept KEEL_RT {
    if (context_ == nullptr || source_.empty()) {
        return;
    }
    const int h = context_->hopSize_;
    for (int c = 0; c < numCh_; ++c) {
        Channel& chan = ch_[idx(c)];
        for (std::size_t i = 0; i < chan.accum.size(); ++i) {
            chan.accum[i] = 0.0f;
        }
        for (std::size_t i = 0; i < chan.ready.size(); ++i) {
            chan.ready[i] = 0.0f;
        }
        for (std::size_t i = 0; i < chan.rotPhase.size(); ++i) {
            chan.rotPhase[i] = 0.0f;
        }
    }

    // Prime so that the first sample handed out is the one AT startPosition, at full level. Overlap-add
    // needs the three preceding windows in the accumulator before a position is fully reconstructed,
    // so back up three hops and run them through with their output discarded. Reading before the start
    // is deliberate: it gives the vocoder the true phase history leading into the note. Off the front
    // of the buffer it simply reads silence.
    framePos_ = startPosition - 3.0 * static_cast<double>(h) * srcStep_;
    for (int i = 0; i < 3; ++i) {
        processFrame();
    }
    readIdx_ = h; // forces the first pull to produce the frame at startPosition
}

void VoiceShifter::wrap(double frames) noexcept KEEL_RT {
    // Only the position moves. The accumulators and the phase history belong to the sound, not to
    // where in the source it is read, so a move across a period of the source is invisible.
    framePos_ += frames;
}

void VoiceShifter::setPitchRatio(double pitchRatio) noexcept KEEL_RT {
    // The next frame's relocation uses it. Each partial's accumulator carries its phase on from
    // where the old ratio left it, so the frequency changes and the phase does not jump.
    pitchRatio_ = pitchRatio;
}

void VoiceShifter::setFormantsKeepLevel(bool keep) noexcept KEEL_RT {
    keepLevel_ = keep;
}

void VoiceShifter::pullFrame(float* out) noexcept KEEL_RT {
    if (context_ == nullptr || source_.empty()) {
        for (int c = 0; c < std::max(1, numCh_); ++c) {
            out[c] = 0.0f;
        }
        return;
    }
    if (readIdx_ >= context_->hopSize_) {
        processFrame();
        readIdx_ = 0;
    }
    for (int c = 0; c < numCh_; ++c) {
        out[c] = ch_[idx(c)].ready[idx(readIdx_)];
    }
    ++readIdx_;
}

//==================================================================================================

void VoiceShifter::processFrame() noexcept KEEL_RT {
    ShifterContext& ctx = *context_;
    const auto srcLen = static_cast<int>(source_.numFrames());
    const int n = ctx.size_;
    const int nb = ctx.bins_;
    const int h = ctx.hopSize_;

    for (int c = 0; c < numCh_; ++c) {
        const float* sp = source_.data(static_cast<std::uint32_t>(std::min(c, static_cast<int>(source_.numChannels()) - 1)));

        // ---- the analysis window, resampled to the output rate as it is read
        for (int i = 0; i < n; ++i) {
            ctx.fftBuf_[idx(i)] = readLerp(sp, srcLen, framePos_ + static_cast<double>(i) * srcStep_) * ctx.window_[idx(i)];
        }
        ctx.fft_.forward(ctx.fftBuf_.data(), ctx.fftBuf_.data());
        for (int b = 0; b < nb; ++b) {
            const float rr = ctx.fftBuf_[idx(2 * b)];
            const float ii = ctx.fftBuf_[idx(2 * b + 1)];
            ctx.re_[idx(b)] = rr;
            ctx.im_[idx(b)] = ii;
            ctx.mag_[idx(b)] = std::sqrt(rr * rr + ii * ii);
        }

        // ---- the pitch shift itself
        ops::shiftByRatio(ctx.re_.data(), ctx.im_.data(), ctx.mag_.data(), pitchRatio_, ctx.lowBin_,
                          ch_[idx(c)].rotPhase.data(), ctx.outRe_.data(), ctx.outIm_.data(), nb);

        // ---- formant preservation: put the ORIGINAL spectral envelope back on. A plain shift drags the
        // formants along with the pitch, which is what makes transposed voices sound like cartoons.
        // Matching the envelope back to the source's own leaves the pitch moved and the character intact.
        if (formants_) {
            const double shifted = keepLevel_ ? frameEnergy(ctx.outRe_.data(), ctx.outIm_.data(), nb) : 0.0;
            ops::matchEnvelope(ctx.outRe_.data(), ctx.outIm_.data(), ctx.mag_.data(), 1.0f, ctx.envBandOfBin_.data(),
                               ctx.lowBin_, ctx.envScratch_, nb);
            // Kept level (off by default, and then nothing below runs): the match decided the shape,
            // the shifted frame decides the energy.
            if (keepLevel_) {
                const double matched = frameEnergy(ctx.outRe_.data(), ctx.outIm_.data(), nb);
                if (matched > 1.0e-30) {
                    const auto gain = static_cast<float>(std::sqrt(shifted / matched));
                    for (int b = 0; b < nb; ++b) {
                        ctx.outRe_[idx(b)] *= gain;
                        ctx.outIm_[idx(b)] *= gain;
                    }
                }
            }
        }

        // ---- back to the time domain
        for (int b = 0; b < nb; ++b) {
            ctx.fftBuf_[idx(2 * b)] = ctx.outRe_[idx(b)];
            ctx.fftBuf_[idx(2 * b + 1)] = ctx.outIm_[idx(b)];
        }
        ctx.fftBuf_[1] = 0.0f;
        ctx.fftBuf_[idx(2 * (nb - 1) + 1)] = 0.0f;
        ctx.fft_.inverse(ctx.fftBuf_.data(), ctx.fftBuf_.data());

        // ---- shift the accumulator on by a hop, add this frame, hand out the hop
        std::vector<float>& acc = ch_[idx(c)].accum;
        for (int i = 0; i < n - h; ++i) {
            acc[idx(i)] = acc[idx(i + h)];
        }
        for (int i = n - h; i < n; ++i) {
            acc[idx(i)] = 0.0f;
        }
        for (int i = 0; i < n; ++i) {
            acc[idx(i)] += ctx.fftBuf_[idx(i)] * ctx.window_[idx(i)];
        }
        for (int i = 0; i < h; ++i) {
            ch_[idx(c)].ready[idx(i)] = acc[idx(i)] * ctx.olaNorm_;
        }
    }
    framePos_ += static_cast<double>(h) * srcStep_;
}

} // namespace keel::spectral
