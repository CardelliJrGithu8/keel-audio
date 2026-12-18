#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/dsp/fft.hpp>
#include <keel/spectral/frame_ring.hpp>
#include <keel/spectral/window.hpp>

#include <cstdint>
#include <span>
#include <vector>

// The short-time Fourier transform engine (docs/SPECTRAL.md §2): per channel a FrameRing, an
// analysis window, a real FFT, the frame handler, the inverse transform, the synthesis window
// with the overlap-add normalisation, back into the ring. Block sizes are arbitrary and the
// latency is fftSize - 1 (frame_ring.hpp). The output is identical under every partition when the
// legacy handler keeps its mutable state per channel, or a linked handler updates shared state
// once per frame; the handler declarations give those contracts.
//
// Reconstruction: the synthesis frame is scaled by the synthesis window divided by the sum over
// the overlapping frames of analysis * synthesis window at that position (weighted overlap-add),
// so an identity handler reproduces the input exactly for every configuration configure accepts.
// configure refuses a window pair whose sum is at or below 1e-12 at any frame position (no frame
// carries that sample) or whose synthesis gain exceeds 4 at any position (stft.cpp says why 4).
// With Keel's windows that accepts every pair at every hop up to fftSize / 2 (measured for every
// power-of-two frame from 4 to 16384 by spectral_stft_window_rule_accepts_every_hop_up_to_half_the_frame),
// and at hop == fftSize only rectangular analysis into a synthesis window that never reaches zero
// (rectangular, Hamming, Blackman-Harris). A caller that uses the engine for analysis alone is
// held to the same rule. Any refusal leaves the engine inert, and its configuration the last one
// accepted: process on a refused engine is a failed precondition (it aborts under the default
// handler in a checked build) and writes nothing otherwise. A product that forwards this refusal
// from its own configure refuses to load (processor/model.hpp says why that needs a decision).
//
// configure allocates; process is realtime-safe when the handler is.

namespace keel::spectral {

struct StftConfig {
    std::uint32_t fftSize = 1024;
    std::uint32_t hop = 256;
    std::uint32_t channels = 1;
    WindowShape analysisWindow = WindowShape::Hann;
    WindowShape synthesisWindow = WindowShape::Hann;
};

/// Called once per channel per frame with the analysis bins (DC to Nyquist); the handler
/// rewrites them in place for the synthesis. `context` is the handler's own object.
///
/// Calls for one channel arrive in frame order, and the channels move in lockstep: within one process
/// call every channel handles the same frame indices, so channel c's frame k never falls in a different
/// call from channel d's frame k (a promise since 2026-09-27, asked by Velocity Magnet; it holds by
/// construction, since every channel is handed the same frames and the rings are built and reset
/// together). The order of calls across channels within one process call is unspecified: today a call runs every frame due in it for one channel before the
/// next channel's first, so how the frames of different channels interleave depends on how many
/// frames the host's block holds. A handler that writes state shared across channels therefore
/// gives output that depends on the block plan as soon as one call holds more than one frame per
/// channel. Keep what the handler writes per channel; state every channel only reads may change
/// between process calls. The order is not a promise because parallel channels (ADR-0019) may
/// change it without changing lockstep. The separate linked entry point below leaves this
/// legacy callback's current order intact.
///
/// What lockstep allows: a handler may decide a channel's frame from the other channels, one hop late.
/// With calls of at most `hop` samples a call holds at most one frame per channel, so a handler that
/// writes its channel's frame-k summary into slot k mod 2 and reads the other channels' frame k - 1 from
/// slot (k - 1) mod 2 sees the same values whatever order the channels run in: bit for bit under every
/// such block plan, and symmetric for identical inputs. With one slot per channel, a channel that runs
/// later reads its neighbour's frame k instead of k - 1; with longer calls a channel reads a neighbour
/// that has not reached that frame yet. `spectral_stft_the_one_hop_late_pattern_is_the_same_under_every_
/// plan_of_at_most_one_hop` holds all three. A decision for the same analysis frame is the linked
/// handler below, without that extra decision hop or call-size restriction.
struct FrameHandler {
    void (*process)(void* context, std::uint32_t channel, std::span<dsp::Complex> bins) noexcept = nullptr;
    void* context = nullptr;
};

/// One call per analysis frame, with every configured channel's bins for that SAME frame.
/// Channel order is configuration order; each writable span covers DC through Nyquist. All
/// analysis completes before the call, and all synthesis follows it. Borrowed spans/bins expire
/// when the call returns: do not retain them or reenter/configure/reset the engine in the callback.
/// Shared state may be updated once per frame. The callback must be bounded and realtime-safe;
/// partition independence requires state/control changes timed by frames, not process calls.
struct LinkedFrameHandler {
    using Process = void (*)(void* context, std::span<const std::span<dsp::Complex>> channels) noexcept KEEL_RT;
    Process process = nullptr;
    void* context = nullptr;
};

class Stft {
public:
    [[nodiscard]] base::Status configure(const base::NonRealtime& nrt, const StftConfig& config);
    void reset() noexcept KEEL_RT;

    [[nodiscard]] const StftConfig& config() const noexcept { return config_; }
    [[nodiscard]] std::uint32_t bins() const noexcept { return config_.fftSize / 2 + 1; }
    [[nodiscard]] std::uint32_t latency() const noexcept { return config_.fftSize == 0 ? 0 : config_.fftSize - 1; }
    [[nodiscard]] std::uint64_t framesProcessed() const noexcept { return framesProcessed_; }

    /// Streams `frames` samples of every channel through the engine. `in[c]` and `out[c]` may be
    /// the same buffer. A null handler passes the bins through (the identity: a delay of latency()).
    void process(const float* const* in, float* const* out, std::uint32_t frames, FrameHandler handler) noexcept;

    /// Same stream/timing as process, but calls the handler once with all channels per frame.
    /// Arbitrary call lengths (including zero) and same-channel in-place buffers are supported;
    /// cross-channel overlapping buffers and concurrent/reentrant use are not. Null is identity.
    /// Either entry point may be used at a call boundary; framesProcessed counts channel-frames.
    /// Configuration allocates all scratch. A refused/unconfigured engine writes nothing and
    /// diagnoses a failed precondition just as process does. Rebuild consumers after this ABI change.
    void processLinked(const float* const* in, float* const* out, std::uint32_t frames,
                       LinkedFrameHandler handler) noexcept KEEL_RT;

    /// The windows as configured (fftSize values each).
    [[nodiscard]] std::span<const float> analysisWindow() const noexcept { return analysisWindow_; }
    [[nodiscard]] std::span<const float> synthesisWindow() const noexcept { return synthesisWindow_; }
    /// Sum of the analysis window: the magnitude of a full-scale sine's peak bin is amplitude * sum / 2.
    [[nodiscard]] float analysisWindowSum() const noexcept { return analysisSum_; }

private:
    void processFrame(std::uint32_t channel, FrameHandler handler) noexcept;
    void analyseFrame(std::uint32_t channel, std::span<dsp::Complex> bins) noexcept KEEL_RT;
    void synthesiseFrame(std::uint32_t channel, std::span<const dsp::Complex> bins) noexcept KEEL_RT;
    void processLinkedFrame(LinkedFrameHandler handler) noexcept KEEL_RT;

    StftConfig config_{};
    std::vector<FrameRing> rings_;
    std::vector<dsp::RealFft> ffts_;
    std::vector<float> analysisWindow_;
    std::vector<float> synthesisWindow_;
    std::vector<float> synthesisGain_; ///< synthesis window / overlap normalisation, per frame position
    std::vector<float> time_;          ///< one frame of samples
    std::vector<dsp::Complex> bins_;   ///< one bins slice per channel; legacy uses the first
    std::vector<std::span<dsp::Complex>> linkedBins_; ///< refreshed each frame (copies own their bins)
    float analysisSum_ = 0.0f;
    std::uint64_t framesProcessed_ = 0;
};

} // namespace keel::spectral
