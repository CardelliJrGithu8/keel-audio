#pragma once

#include <keel/audio/view.hpp>
#include <keel/base/platform.hpp>
#include <keel/base/roles.hpp>
#include <keel/spectral/detail/spectrum_fft.hpp>
#include <keel/spectral/detail/voice_shift_ops.hpp>

#include <vector>

// A sampler voice's pitch shifter (docs/SPECTRAL.md §8): plays an already-rendered buffer at its own
// speed with the pitch moved, with no added latency. Promoted from Spectral Scrambler's engine at
// 5479559d so that Spectral Scrambler and A Moment In Time share one copy; its output is
// sample-identical to the product's.
//
// The contract, which both products' voices keep:
//  * A ShifterContext is shared scratch at ONE analysis length. It is used by one thread, one voice
//    at a time: a voice's call runs to its end before another voice's call on the same context
//    begins. Nothing in it carries from one call to the next, so voices may take turns on it in any
//    order, down to one sample each. It stays at one address and is not reconfigured while any voice
//    holds it.
//  * A VoiceShifter holds a view of its source for the life of the note. The samples it plays must
//    stay alive and unchanged until every voice on them has stopped (or started on another source).
//
// Threads: Control (configure), then the audio thread (start, seek, wrap, setPitchRatio,
// setFormantsKeepLevel, pullFrame). configure allocates; the rest allocate nothing, lock nothing and
// are KEEL_RT.

namespace keel::spectral {

class VoiceShifter;

/// The analysis scratch shared by every VoiceShifter, at one analysis length. A product keeps one
/// per length it offers and a voice borrows whichever the player has chosen: the FFT tables and the
/// window are identical for all voices, and voices are processed one at a time, so duplicating them
/// per voice would waste hundreds of kilobytes for nothing.
///
/// The length trades time resolution against frequency resolution, and nothing else. Measured by
/// keel/spectral/tests/voice_shifter_test.cpp at 44.1 kHz:
///
///   2048 (kMaxFftOrder, Spectral Scrambler's "Smooth"): a drum hit is smeared across the whole
///        window, pre-echo at 17.1x the source's own, but the fine bins keep bass in tune (41.2 Hz up
///        a fifth lands 1.2 cents flat) and resolve 220 and 300 Hz as two tones (0.24 Hz off an
///        octave up).
///   1024 (kMinFftOrder, "Sharp"): attacks stay put, pre-echo 3.4x. It pays in the bins: the same
///        41.2 Hz comes out 95 cents flat, and 220 and 300 Hz an octave up land 65 Hz off.
///
/// It is not a performance choice, though it looks like one. At a fixed 75 % overlap the hop follows
/// the window, so halving the window halves the work per frame and doubles the number of frames.
/// Nothing else changes with the length: the hop stays a quarter of it, so a bin's per-frame rotation
/// is still a quarter turn, and a Hann window at 75 % overlap still sums its squares to 1.5.
///
/// Threads: Control (configure), then read and written by one voice's call at a time.
class ShifterContext {
public:
    static constexpr int kMaxFftOrder = detail::shifter::kFftOrder;    ///< 2048 samples
    static constexpr int kMinFftOrder = detail::shifter::kMinFftOrder; ///< 1024 samples

    /// Sets the analysis length to 2^fftOrder, clamped to [kMinFftOrder, kMaxFftOrder], for audio at
    /// `sampleRate` (> 0; the rate the voices output, which decides the lowest bin the shift moves,
    /// ~32 Hz). Allocates. Not while a voice holds this context.
    void configure(const base::NonRealtime& nrt, double sampleRate, int fftOrder = kMaxFftOrder);

    /// Whether configure has run: a voice may start on this context only then.
    [[nodiscard]] bool ready() const noexcept { return ready_; }
    [[nodiscard]] int fftSize() const noexcept { return size_; } ///< the analysis window in samples
    [[nodiscard]] int hop() const noexcept { return hopSize_; }  ///< always fftSize() / 4
    [[nodiscard]] int bins() const noexcept { return bins_; }    ///< fftSize() / 2 + 1
    /// The first bin the shift moves; the bins below it pass through.
    [[nodiscard]] int lowBin() const noexcept { return lowBin_; }

private:
    friend class VoiceShifter;

    detail::SpectrumFft fft_;
    std::vector<float> window_, fftBuf_, re_, im_, mag_, outRe_, outIm_;
    std::vector<int> envBandOfBin_;
    detail::shifter::EnvScratch envScratch_{};
    int size_ = detail::shifter::kFftSize;
    int hopSize_ = detail::shifter::kHop;
    int bins_ = detail::shifter::kNumBins;
    int lowBin_ = 2;
    float olaNorm_ = 1.0f;
    bool ready_ = false;
};

/// A per-voice pitch shifter: changes the pitch of an already-rendered buffer WITHOUT changing how
/// fast it plays back. Plain sampler playback cannot: stepping through a buffer faster raises the
/// pitch and shortens the sound together, the tape-speed effect.
///
/// A phase vocoder built on peak-locked, phase-exact relocation (detail::shifter::shiftByRatio):
/// for a steady partial at fractional bin p moved by `sh` bins, the relocation's accumulator advances
/// the phase by sh quarter turns per frame, which is exactly the phase rate a real partial at bin
/// p + sh would have. That identity is what makes it a pitch shifter and not a spectral smear. Each
/// channel's partials are located on that channel's own magnitudes.
///
/// It adds NO latency. The source is already rendered, so the vocoder may read ahead of what it
/// outputs: at note-on it runs the three frames that overlap the start position, which begin up to
/// three hops before it (silence before the buffer's first sample), and the first output sample is
/// the one at the start position, at full level, on time.
///
/// Cost: every hop()-th pullFrame runs one analysis and synthesis frame per channel (two FFTs and the
/// shift); the calls between copy one sample. start and seek run three frames per channel.
///
/// Threads: Control (configure), then the audio thread. A voice is used by one thread at a time.
class VoiceShifter {
public:
    /// Allocates for `maxChannels` channels (at least 1) at the LONGEST analysis length, so a voice
    /// can be started on a context of either length afterwards.
    void configure(const base::NonRealtime& nrt, int maxChannels);

    /// Begins playing `source` at `startPosition` (in source frames), consuming `sourceStep` source
    /// frames per output sample (sample-rate conversion only, no musical transposition), with the
    /// pitch multiplied by `pitchRatio`. `preserveFormants` re-imposes the source's own spectral
    /// envelope after shifting, which keeps the character of the sound where a plain shift would make
    /// it a cartoon. The voice plays min(numChannels, source channels) channels, at least 1 and at
    /// most configure's `maxChannels` (channels()).
    ///
    /// The voice holds `context` and `source` for the life of the note (the contract at the top of
    /// this header), so changing the analysis length mid-note is impossible by construction: notes
    /// already sounding finish on the window they started with.
    ///
    /// Preconditions, not checked: configure has run on this voice and on `context` (ready()), and the
    /// positions and steps are finite. Reads outside the source are silence.
    void start(ShifterContext& context, audio::View<const float> source, int numChannels, double startPosition,
               double sourceStep, double pitchRatio, bool preserveFormants) noexcept KEEL_RT;

    /// Re-primes at a new source position, keeping the note's context, source, step, ratio and
    /// formant choice: what follows is what start at that position would give. A fresh start, so
    /// the output steps where it was: to loop a held note without a seam, use wrap.
    void seek(double startPosition) noexcept KEEL_RT;

    /// Moves the read position by `frames` source frames and keeps everything else: the overlap-add
    /// in progress, the phase accumulators, the ratio. Not a fresh start. On a source that repeats
    /// with a period of |frames| around the read position (a loop with a periodic extension beyond
    /// its end at least fftSize() x sourceStep frames long, which the windows read before the move),
    /// the note continues as it would on an endless source: sample for sample when `frames` is whole
    /// and sourceStep is 1, and within the last bit of the reads' fractional positions otherwise.
    /// Added for A Moment In Time's held keys (2026-09-25).
    void wrap(double frames) noexcept KEEL_RT;

    /// The source position the next analysis window starts at, where a looping voice decides to
    /// wrap: at most hop() x sourceStep frames ahead of the sample pullFrame last handed out, and
    /// that window reads fftSize() x sourceStep frames from here.
    [[nodiscard]] double readPosition() const noexcept { return framePos_; }

    /// Changes the pitch ratio from the next analysis frame on, keeping the overlap-add and the phase
    /// accumulators, so the pitch moves across one window instead of restarting: a pitch wheel's
    /// steps. Added for A Moment In Time (2026-09-25).
    void setPitchRatio(double pitchRatio) noexcept KEEL_RT;

    /// Whether formant mode keeps each frame's level. The envelope match re-imposes the source's
    /// spectral envelope with no constraint on energy, so without this the level swings with the
    /// material, both ways: a sine shifted an octave lands where its own envelope is near zero and
    /// drops by about 20 dB, and sparse harmonics gain where empty bands are raised. Kept, each
    /// matched frame is scaled back to the energy the shifted frame had before the match, so the
    /// level follows the plain shift and the resonances still stay where they were. Off by default,
    /// and then the output is Spectral Scrambler's, sample for sample. It applies from the next frame,
    /// stays with the voice across notes, and does nothing without preserveFormants. Asked by
    /// A Moment In Time (2026-09-25).
    void setFormantsKeepLevel(bool keep) noexcept KEEL_RT;
    [[nodiscard]] bool formantsKeepLevel() const noexcept { return keepLevel_; }

    /// The next output sample of every channel, written into out[0 .. max(1, channels())). Call
    /// exactly once per output sample. Before start, or on an empty source, it writes zeros.
    void pullFrame(float* out) noexcept KEEL_RT;

    /// The channels the current note plays.
    [[nodiscard]] int channels() const noexcept { return numCh_; }

private:
    void processFrame() noexcept KEEL_RT;

    struct Channel {
        std::vector<float> accum;    ///< the overlap-add tail, detail::shifter::kFftSize long
        std::vector<float> ready;    ///< the completed hop waiting to be handed out
        std::vector<float> rotPhase; ///< the relocation's per-bin phase accumulator
    };

    ShifterContext* context_ = nullptr;
    audio::View<const float> source_{};
    std::vector<Channel> ch_;

    double framePos_ = 0.0; ///< the source position of the current analysis window's first sample
    double srcStep_ = 1.0;
    double pitchRatio_ = 1.0;
    int numCh_ = 0;
    int readIdx_ = 0;
    bool formants_ = false;
    bool keepLevel_ = false;
};

} // namespace keel::spectral
