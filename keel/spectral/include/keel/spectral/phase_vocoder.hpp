#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/dsp/fft.hpp>

#include <cstdint>
#include <span>
#include <vector>

// The phase vocoder of one channel (docs/SPECTRAL.md §3): analysis turns a frame's bins into
// magnitudes and true frequencies (in bins, from the phase advance since the previous frame);
// synthesis turns magnitudes and frequencies back into bins with phases accumulated at those
// frequencies, so held or altered spectra keep evolving coherently.
//
// Phase locking (identity locking, on by default): bins that belong to a spectral peak's region
// take the peak's phase advance and keep their analysis phase relative to the peak, which keeps
// the sidelobes of one sinusoid coherent across frames (less phasiness on freeze and shift).
//
// The synthesis phase starts from the analysis phase: on the first frame after configure or
// reset every bin's accumulator is set to the phase passed (the analysis phase unless a caller
// carries another), and from then on it advances by the frequency given. Since a frequency is the
// wrapped phase advance per hop, an unmodified spectrum comes out with exactly its own phases,
// and two channels keep whatever relationship they had. Until 2026-09-19 that seed was an accident:
// the accumulators started at zero and the first frame's frequency, measured against a previous
// phase of zero, carried the absolute phase in (binsPerTurn * hopTurns = 1) - right for an
// unmodified first frame, a scaled phase for a shifted or scaled one.
//
// Silence is a first frame too, bin by bin. A bin that is exactly zero has no phase (atan2(0, 0) is a
// convention), so a bin with no phase in the previous analysed frame - after configure or reset, or
// after a frame in which it was exactly zero - has no phase advance to measure: its frequency is its
// own centre, whatever the sign of the input. And an output bin whose last synthesised magnitude was
// exactly zero, rendering a source with no phase history, starts again from the phase passed, as every
// bin does on the first frame. It takes both conditions: an output bin left empty by a moving partial
// says nothing about the partial, which moved and did not go silent, so it carries on. An operator that
// starts every output at zero and fills only where partials land, as Velocity Magnet's attraction
// does, empties bins all the time, and they caught a first version keyed on the output bin alone.
//
// Until 2026-09-27 both were measured against a phase of zero, so x and -x came out of silence with
// estimates half a turn apart (two bins at a quarter-frame hop), and an operator that moves
// frequencies carried that difference into the output: 400 Hz against its negation, scaled by 1.5
// after 24200 samples of silence, gave a mono sum as loud as the side. An unmodified spectrum was right
// by the same accident as the old first frame. Velocity Magnet found it (their D-080, D-083). The
// output condition keys on what is synthesised, so a held frame, never silent, keeps evolving while
// the live input under it falls silent and returns; only exact zero counts, so a noise floor at any
// level keeps its phase history.
//
// The accumulator belongs to the partial, which is to say to the input bin it was analysed at. A
// relocating operator names, per output bin, the input bin whose partial it renders there
// (`from`): that bin's accumulator advances by the output frequency and is written back, so a
// partial moved to another bin keeps the phase it had rather than taking the phase of whatever
// occupied the destination. shiftSpectrum and scaleSpectrum write that map.
//
// A weak claim does not hold a bin (since 2026-09-27). With `to`, an output bin keeps last frame's
// source while that source still lands on it; an input bin under landingShare() of the source named
// for the bin it lands on no longer counts as landing there. Velocity Magnet found why (their
// EXP-M036): raise their attraction from zero and a partial moves onto bins that were rendering
// themselves - its own sidelobes, the floor - and still claim themselves, and it came out with those
// bins' phase histories, 11 dB down for as long as it stayed.
//
// An unmodified spectrum does not drift from its input with time (since 2026-09-27). A frequency is a
// float in bins, so at bin 341 of 2048 it resolves 3e-5 of a bin, and a steady tone's was rounded the
// same way every frame: the synthesis, advancing by it, walked away from the input by a fixed amount a
// frame - at 8 kHz, 2048/512 and 48 kHz, a null against the delayed input of 1.5e-3 after one second
// and 1.5e-2 after ten (Velocity Magnet's K-9). So analyse() measures each frame's advance as far as the
// phase the frequencies it has already returned imply, which carries each rounding into the next
// frequency instead of repeating it, and synthesise() accumulates in double: an unmodified bin stays
// within half a float step of its frequency, times the hop, of the input, however long the input lasts.
//
// Input that is not a finite number costs the frames it is in and nothing after them. analyse() reads
// a bin with a NaN or an infinity in it as an empty bin - magnitude zero, frequency its own centre, no
// phase - so a bad input sample, which a transform spreads over every bin of every frame that contains
// it, is silence for those frames, and the bins start again when it has left the window, as they do
// after silence. synthesise() is handed magnitudes, frequencies and phases an operator may have made:
// a value there that is not finite makes that frame's output what it makes it, and an accumulator it
// reached starts again from the analysis phase instead of staying NaN, which it otherwise would until
// reset() (it did until 2026-11-11, and so did analyse()'s lag). For finite input nothing is changed.
//
// Phases are kept in turns (1 = 2 pi) and the synthesis uses dsp::fastSin/fastCos; analysis uses
// atan2 from libm (no allocation). configure allocates; analyse and synthesise are realtime-safe.

namespace keel::spectral {

class PhaseVocoder {
public:
    [[nodiscard]] base::Status configure(const base::NonRealtime& nrt, std::uint32_t fftSize, std::uint32_t hop);
    void reset() noexcept;

    void setPhaseLocking(bool enabled) noexcept { phaseLocking_ = enabled; }
    [[nodiscard]] bool phaseLocking() const noexcept { return phaseLocking_; }
    /// How weak a landing claim (synthesise's `to`) may be and still count, as a share of the
    /// magnitude of the source named for the bin it lands on. Clamped to [0, 1]; 0 counts every claim,
    /// the rule until 2026-09-27. The default, a quarter, is the middle of the range Velocity Magnet's
    /// sweep found flat on every measure (0.05 to 0.35, their EXP-M036): it gives a partial moved onto
    /// claimed bins its level back and keeps what the landing map does for a merge, which starts to
    /// cost from a half. A setting, like phase locking: reset() leaves it.
    void setLandingShare(float share) noexcept;
    [[nodiscard]] float landingShare() const noexcept { return landingShare_; }
    static constexpr float kDefaultLandingShare = 0.25f;
    [[nodiscard]] std::uint32_t bins() const noexcept { return bins_; }
    [[nodiscard]] std::uint32_t fftSize() const noexcept { return fftSize_; }
    [[nodiscard]] std::uint32_t hop() const noexcept { return hop_; }

    /// bins -> magnitude and frequency (in bins) per bin, bins() values each.
    void analyse(std::span<const dsp::Complex> bins, std::span<float> magnitude, std::span<float> frequency) noexcept;
    /// magnitude and frequency (in bins) -> bins with the accumulated synthesis phases. With phase
    /// locking, `relativePhase` holds the analysis phases (turns) that belong to the magnitudes:
    /// a held frame passes the phases captured with it; empty means the last analysed frame's.
    /// `lock`, one flag per bin, chooses per bin whether it follows its region's peak (true) or runs
    /// free at its own frequency (false); empty means every bin follows, which is locking as it
    /// always was, and it is read only while phase locking is on. Velocity Magnet asked for it
    /// (2026-09-19): locking is right for a noise-like region and wrong for a merged tonal one, and
    /// which is which is the caller's call per region (docs/reviews/2026-09-19-region-criterion.md).
    /// `from`, one entry per output bin, names the input bin whose partial output bin t renders: a
    /// relocating operator's map (shiftSpectrum and scaleSpectrum write it). The accumulator of that
    /// input bin advances by t's frequency and is written back, so a partial moved from bin s to bin
    /// t carries its own phase and not the phase of whatever was at t. Empty means every output bin
    /// renders its own input bin; an entry of kNoSource (or any value out of range) means nothing
    /// landed on t, whose phase then holds and writes no accumulator. An input bin feeds at most one
    /// output bin per frame; copies made from one input bin share its accumulator, which then
    /// advances by the last copy's frequency. On the first frame after configure or reset the
    /// accumulators take the analysis phases and the output the phases passed; nothing advances.
    /// `to`, one entry per input bin, names the output bin each input bin landed on (kNoSource:
    /// nowhere) and is what a merge needs: every input bin that landed leaves the frame with the
    /// phase of the bin it landed on, so the contributors of a merge become one partial and
    /// whichever of them the operator names next frame continues without a jump; and an output bin
    /// keeps last frame's source while that source still lands on it, so the output does not jump
    /// when the strongest contributor changes. Without `to` only the named source's accumulator is
    /// written and a merge's other contributors go stale (Velocity Magnet's mono cost, 2026-09-19).
    /// A claim counts only if it is not weak: an input bin whose magnitude is under landingShare() of
    /// the magnitude of the source `from` names for the bin it lands on counts as landing nowhere.
    /// Counting every claim, an output bin that had been rendering its own weak bin - a sidelobe, the
    /// floor - kept that bin as its source when a strong partial moved onto it, and the partial came
    /// out with the weak bin's phase history for as long as it stayed: 11 dB down in Velocity
    /// Magnet's lab and 5 dB in their plug-in (their EXP-M036, 2026-09-27).
    /// An input bin rendered nowhere - its `to` entry kNoSource, a claim too weak to count, or with
    /// `from` alone no output bin naming it - takes its analysis phase, so that when it is rendered
    /// again it starts from where it is and not from where it was left.
    /// `sourceMagnitude`, one entry per input bin, is what the claims are weighed by: the magnitudes
    /// of the frame the operator relocated. A held frame passes the magnitudes captured with it;
    /// empty (or shorter than bins()) means the last analysed frame's.
    void synthesise(std::span<const float> magnitude, std::span<const float> frequency, std::span<dsp::Complex> bins,
                    std::span<const float> relativePhase = {}, std::span<const bool> lock = {},
                    std::span<const std::uint32_t> from = {}, std::span<const std::uint32_t> to = {},
                    std::span<const float> sourceMagnitude = {}) noexcept;
    /// The `from` entry of an output bin nothing landed on, and the `to` entry of an input bin that
    /// landed nowhere.
    static constexpr std::uint32_t kNoSource = ~std::uint32_t{0};
    /// The regions synthesise() locks to, from a frame's magnitudes: for every bin, the peak bin of
    /// its region. A peak is a local maximum; a region runs from the minimum after the previous peak
    /// to the minimum before the next; with no peak at all every bin is its own. This is the function
    /// synthesise() itself calls, so a caller scoring regions sees exactly the vocoder's. `peakOf`
    /// takes magnitude.size() entries. Realtime-safe.
    static void assignRegions(std::span<const float> magnitude, std::span<std::uint32_t> peakOf) noexcept;
    /// The analysis phases of the last analysed frame, in turns (for operators that relocate bins).
    [[nodiscard]] std::span<const float> analysisPhase() const noexcept { return analysisPhase_; }
    /// The synthesis accumulators after the last synthesised frame, in turns, one per input bin, as
    /// floats (they are kept in double): for an unmodified spectrum they equal the analysis phases
    /// modulo one. Read-only, for a product measuring what its relocations do to phase (Velocity
    /// Magnet, 2026-09-19).
    [[nodiscard]] std::span<const float> synthesisPhase() const noexcept { return synthesisPhase_; }

private:
    std::uint32_t fftSize_ = 0;
    std::uint32_t hop_ = 0;
    std::uint32_t bins_ = 0;
    bool phaseLocking_ = true;
    float landingShare_ = kDefaultLandingShare;
    bool seeded_ = false;               ///< the accumulators hold a phase since the last configure or reset
    std::vector<float> previousPhase_;  ///< analysis phase of the previous frame, turns
    /// Per input bin, how far the phase the returned frequencies imply lags the measured one, in turns: an
    /// unmodified spectrum's accumulator advances by each frequency times the hop, so the rounding of each
    /// float frequency leaves it this far behind, and the next frequency is measured to make it up. Zero
    /// when a bin has no history; never more than half a float step of its frequency, times the hop.
    std::vector<double> lag_;
    std::vector<double> expected_;      ///< per bin, its advance per hop without deviation, as a fraction of a turn
    /// Per input bin, whether the previous analysed frame had a phase there: false after configure or
    /// reset, and after a frame in which the bin was exactly zero.
    std::vector<std::uint8_t> previousDefined_;
    /// Per input bin, whether the last analysed frame had no phase advance to measure there: after
    /// configure or reset, or coming out of exact zero. Such a partial has no phase history.
    std::vector<std::uint8_t> restart_;
    /// Per output bin, whether the last synthesised magnitude there was exactly zero (or nothing has been
    /// synthesised since configure or reset). With `restart_` set for its source, it starts again.
    std::vector<std::uint8_t> silentBefore_;
    std::vector<float> analysisPhase_;  ///< analysis phase of the current frame, turns
    std::vector<float> analysisMagnitude_; ///< magnitude of the current frame, what claims are weighed by
    std::vector<double> accumulator_;   ///< accumulated synthesis phase per input bin, turns
    std::vector<float> synthesisPhase_; ///< the accumulators as floats, for synthesisPhase()
    std::vector<double> framePhase_;    ///< this frame's output phase per output bin, turns
    std::vector<std::uint32_t> peakOf_;  ///< per bin, the peak bin of its region (phase locking)
    std::vector<std::uint32_t> previousFrom_; ///< per output bin, the input bin rendered there last frame
    std::vector<std::uint8_t> rendered_;      ///< per input bin, whether an output bin rendered it this frame
    std::vector<std::uint32_t> claim_;        ///< per input bin, the output bin its claim counts on (`to`, weighed)
};

} // namespace keel::spectral
