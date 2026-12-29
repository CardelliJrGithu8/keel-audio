#include <keel/spectral/stft.hpp>

#include <keel/base/assert.hpp>

#include <algorithm>
#include <cmath>

namespace keel::spectral {

namespace {

// The two limits configure holds a window pair to (docs/SPECTRAL.md §2). Weighted overlap-add
// divides the synthesis frame, position by position, by the sum over the overlapping frames of
// analysis * synthesis window there, norm[j mod hop]; the synthesis gain at j is synthesis[j] /
// norm[j mod hop].
//
// The floor. A position whose sum is at or below it is one that no frame carries: the sample
// there cannot come back, whatever the handler does. Before the refusal existed, configure set
// that position's gain to zero and accepted, and an identity handler lost the sample at that
// position in every frame (rectangular analysis into a Hann synthesis window at hop == fftSize,
// for one). The comparison is signed and inclusive: the float periodic Blackman window's first
// value is not an exact zero but a tiny negative number, so a sum there lies just below zero. A
// test for equality with zero lets that pair through (the window-rule test named at the bound
// fails if it does), and a sum below zero is refused whatever its size, not only when it is small.
//
// The bound. An identity handler cancels any gain exactly, but whatever a handler moves within the
// frame - a shift, a smear, a mask's time-domain ringing - arrives at positions the analysis window
// had attenuated and comes out multiplied by up to the gain, so a pair whose gain is large turns an
// ordinary spectral edit into a burst. 4 is a margin, not the point where reconstruction fails:
// the largest gain any accepted pair of Keel's windows reaches at a hop of at most fftSize / 2 is
// 2.667 (Blackman-Harris into Blackman-Harris at fftSize / 2), and the smallest gain of a pair
// refused by the bound is 12.5 (Hamming analysis at hop == fftSize, which an identity handler
// would still reconstruct; it is refused by policy). Both are printed by
// spectral_stft_window_rule_accepts_every_hop_up_to_half_the_frame, and any bound inside that gap
// sorts Keel's windows the same way.
constexpr double kOverlapFloor = 1e-12;
constexpr double kMaxSynthesisGain = 4.0;

} // namespace

base::Status Stft::configure(const base::NonRealtime& nrt, const StftConfig& config) {
    // Everything is built in locals and committed only once the configuration is accepted. A refusal
    // from any check below leaves the engine inert - no rings, so process() writes nothing until a
    // configure succeeds - which is what a refused frame geometry has always done. A refusal that
    // kept the previous rings would go on running a configuration the caller was told had failed.
    const auto refuse = [this](base::Status status) {
        rings_.clear();
        ffts_.clear();
        linkedBins_.clear();
        return status;
    };
    if (config.channels == 0) {
        return refuse(base::baseError(base::BaseError::InvalidArgument, "Stft: at least one channel"));
    }
    std::vector<FrameRing> rings;
    for (std::uint32_t c = 0; c < config.channels; ++c) {
        FrameRing ring;
        const base::Status status = ring.configure(nrt, config.fftSize, config.hop);
        if (!status.ok()) {
            return refuse(status);
        }
        rings.push_back(std::move(ring));
    }
    const std::uint32_t n = config.fftSize;
    const std::uint32_t hop = config.hop;
    std::vector<float> analysis(n, 0.0f);
    std::vector<float> synthesis(n, 0.0f);
    fillWindow(config.analysisWindow, analysis);
    fillWindow(config.synthesisWindow, synthesis);
    // Weighted overlap-add: at frame position j the overlapping frames contribute
    // norm[j mod hop] = sum over i == j (mod hop) of analysis[i] * synthesis[i], and scaling the
    // synthesis frame by synthesis[j] / norm[j mod hop] reconstructs the input exactly wherever that
    // quotient exists. The two limits above are where it stops existing, or stops being safe.
    std::vector<double> norm(hop, 0.0);
    for (std::uint32_t i = 0; i < n; ++i) {
        norm[i % hop] += static_cast<double>(analysis[i]) * static_cast<double>(synthesis[i]);
    }
    for (const double d : norm) {
        if (d <= kOverlapFloor) {
            return refuse(
                base::baseError(base::BaseError::InvalidArgument,
                                "Stft: the window pair leaves a frame position that no frame carries"));
        }
    }
    std::vector<float> gain(n, 0.0f);
    double largest = 0.0;
    for (std::uint32_t j = 0; j < n; ++j) {
        const double g = static_cast<double>(synthesis[j]) / norm[j % hop];
        largest = std::max(largest, std::fabs(g));
        gain[j] = static_cast<float>(g);
    }
    if (largest > kMaxSynthesisGain) {
        return refuse(
            base::baseError(base::BaseError::InvalidArgument,
                            "Stft: the window pair's synthesis gain exceeds 4 at some frame position"));
    }
    std::vector<dsp::RealFft> ffts;
    for (std::uint32_t c = 0; c < config.channels; ++c) {
        ffts.emplace_back(nrt, n);
    }
    rings_ = std::move(rings);
    ffts_ = std::move(ffts);
    config_ = config;
    analysisWindow_ = std::move(analysis);
    synthesisWindow_ = std::move(synthesis);
    synthesisGain_ = std::move(gain);
    double sum = 0.0;
    for (const float w : analysisWindow_) {
        sum += static_cast<double>(w);
    }
    analysisSum_ = static_cast<float>(sum);
    time_.assign(n, 0.0f);
    bins_.assign((static_cast<std::size_t>(n / 2) + 1) * config.channels, dsp::Complex{});
    linkedBins_.assign(config.channels, {});
    framesProcessed_ = 0;
    return {};
}

void Stft::reset() noexcept KEEL_RT {
    for (FrameRing& ring : rings_) {
        ring.reset();
    }
    framesProcessed_ = 0;
}

void Stft::processFrame(std::uint32_t channel, FrameHandler handler) noexcept {
    const std::span<dsp::Complex> bins(bins_.data(), config_.fftSize / 2 + 1);
    analyseFrame(channel, bins);
    if (handler.process != nullptr) {
        handler.process(handler.context, channel, bins);
    }
    synthesiseFrame(channel, bins);
}

void Stft::analyseFrame(std::uint32_t channel, std::span<dsp::Complex> bins) noexcept KEEL_RT {
    const std::uint32_t n = config_.fftSize;
    rings_[channel].readFrame(time_.data());
    for (std::uint32_t i = 0; i < n; ++i) {
        time_[i] *= analysisWindow_[i];
    }
    ffts_[channel].forward(time_, bins);
}

void Stft::synthesiseFrame(std::uint32_t channel, std::span<const dsp::Complex> bins) noexcept KEEL_RT {
    const std::uint32_t n = config_.fftSize;
    ffts_[channel].inverse(bins, time_);
    for (std::uint32_t i = 0; i < n; ++i) {
        time_[i] *= synthesisGain_[i];
    }
    rings_[channel].writeFrame(time_.data());
    ++framesProcessed_;
}

void Stft::processLinkedFrame(LinkedFrameHandler handler) noexcept KEEL_RT {
    const std::size_t count = config_.fftSize / 2 + 1;
    for (std::uint32_t c = 0; c < config_.channels; ++c) {
        // Refresh the borrowed views even after a default copy/move of Stft.
        linkedBins_[c] = std::span<dsp::Complex>(bins_.data() + count * c, count);
        analyseFrame(c, linkedBins_[c]);
    }
    if (handler.process != nullptr) {
        handler.process(handler.context, linkedBins_);
    }
    for (std::uint32_t c = 0; c < config_.channels; ++c) {
        synthesiseFrame(c, linkedBins_[c]);
    }
}

void Stft::processLinked(const float* const* in, float* const* out, std::uint32_t frames,
                         LinkedFrameHandler handler) noexcept KEEL_RT {
    KEEL_EXPECT(!rings_.empty());
    if (rings_.empty()) {
        return;
    }
    std::uint32_t consumed = 0;
    std::uint32_t produced = 0;
    while (consumed < frames) {
        // Every ring has the same timing. Read ALL channels before writing any output, so the
        // same-channel in-place case cannot overwrite input that another step still needs.
        std::uint32_t pushed = 0;
        for (std::uint32_t c = 0; c < config_.channels; ++c) {
            const std::uint32_t n = rings_[c].push(in[c] + consumed, frames - consumed);
            KEEL_EXPECT(c == 0 || n == pushed);
            pushed = n;
        }
        consumed += pushed;
        std::uint32_t pulled = 0;
        for (std::uint32_t c = 0; c < config_.channels; ++c) {
            const std::uint32_t n = rings_[c].pull(out[c] + produced, frames - produced);
            KEEL_EXPECT(c == 0 || n == pulled);
            pulled = n;
        }
        produced += pulled;
        if (rings_[0].frameDue()) {
            processLinkedFrame(handler);
            for (std::uint32_t c = 0; c < config_.channels; ++c) {
                const std::uint32_t n = rings_[c].pull(out[c] + produced, frames - produced);
                KEEL_EXPECT(c == 0 || n == pulled);
                pulled = n;
            }
            produced += pulled;
        }
    }
    KEEL_EXPECT(produced == frames);
}

void Stft::process(const float* const* in, float* const* out, std::uint32_t frames, FrameHandler handler) noexcept {
    KEEL_EXPECT(!rings_.empty());
    if (rings_.empty()) {
        return;
    }
    for (std::uint32_t c = 0; c < config_.channels; ++c) {
        FrameRing& ring = rings_[c];
        std::uint32_t consumed = 0;
        std::uint32_t produced = 0;
        while (consumed < frames) {
            consumed += ring.push(in[c] + consumed, frames - consumed);
            produced += ring.pull(out[c] + produced, frames - produced);
            if (ring.frameDue()) {
                processFrame(c, handler);
                produced += ring.pull(out[c] + produced, frames - produced);
            }
        }
        KEEL_EXPECT(produced == frames);
    }
}

} // namespace keel::spectral
