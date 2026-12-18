#pragma once

#include <keel/testing/measure/fft.hpp>
#include <keel/testing/measure/region.hpp>
#include <keel/testing/measure/sidebands.hpp>
#include <keel/testing/measure/windows.hpp>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <initializer_list>
#include <span>
#include <utility>
#include <vector>

// The level gate for periodic artefacts (the DSP roadmap's E2; docs/TESTING.md "Measurement kit"). A control read
// once per P frames - a staircase where a ramp was meant - modulates every partial it touches, and the images sit at
// |f -+ k fs / P| around each partial f. The sideband meter (sidebands.hpp) says whether they are there; this says
// whether they MATTER, by the DSP library's DL-009 measure (lab/dl009/dl009_measure.py, docs/dsplib-research.md
// DL-009), which judges by level rather than by excess: Keel's smoothers advance once per control tick by design, so
// a smoothed parameter driving a per-tick coefficient always leaves something at fs / P (about -82 dB re the
// strongest harmonic in EARTHQUAKE), and "anything above the still render" would flag every one.
//
// Per window (10 ms Blackman-Harris, hop 1 ms, the FFT at least 16 times the window, all DL-009's), each declared
// partial's harmonic sounding there has a CELL: its frequency range in the window widened by the window's main lobe
// (4 window bins, 400 Hz at 10 ms and 48 kHz), cut half way to the nearest other one sounding (DL-009 rendered each
// harmonic alone; here every partial shares one render, and harmonics 2.2 window bins apart would otherwise share one
// band). Two closer than one window bin are one partial. Then:
//   * its CARRIER is the moving render's energy in its cell, and its BAND the contiguous bins of the cell within 20 dB
//     of the peak there (DL-009's --band);
//   * it COUNTS when the partial it is a harmonic of holds at least 1.5 periods in the window and its carrier is within
//     60 dB of the window's strongest (DL-009's validity rule and --floor);
//   * every partial sounding in the window, counted or not, is GUARDED: no bin within its main lobe, widened by the
//     modulation the caller declares, is measured (the DSP library's review of 2026-10-06: the guard from the main
//     lobe plus declared modulation, not DL-009's fixed 1 kHz, which was sized for a vibrato);
//   * each counted partial's sideband bands sit at |c - f| and c + f for f across its band, c = k fs / P, inside
//     [0, fs / 2], less the guarded bins. Folded images, |f - c| for c below f, are counted; DL-009's loop clips them,
//     which matters for a partial above fs / P (3163 Hz at P = 32);
//   * a band that overlaps a band of a STRONGER counted partial is that partial's and is not measured against this
//     one, which is conservative for S (the review's word).
// The ARTEFACT in a band is estimated against FLOOR renders - the same script with the control held, standing in for
// DL-009's smooth arm (conformance has no per-sample counterfactual of an arbitrary model). Take them at several points
// along the move (0, 25, 50, 75 and 100 %): for a nonlinear model a setting in between can put content in a band that
// neither end has. Each window uses the floors that bracket every position the control takes inside it (`floorAt`) -
// not only where it is centred, since material that grows with the control passes the upper bracket within the
// window - or every floor when none is given. Which estimate is used depends on whether the material in the band
// MOVES with the control, which the bracketing floors say by disagreeing (the DSP library's rule, 2026-10-06):
//   * UNMOVING - the floors' signal difference in the band at least 20 dB under the floors themselves, or a single
//     floor: the band's energy in the moving render less the floor nearest the control, as signals. That is DL-009's
//     d, and with material that does not move it is exactly the artefact;
//   * MOVING - a saturator's harmonics following its drive: the band's power in the moving render less the largest of
//     the floors' powers there, never below 0, and the band is flagged. Material that moves sits between the floors
//     and leaves nothing.
// Neither estimate alone will do. Subtracting powers where the material does not move adds a cross term: an artefact
// 60 dB under its partial, under material 30 dB under it, read 18 dB high - or, with the opposite sign, cancelled
// (taking the smaller of the two estimates, the first build, could pick the cancelled one). Subtracting signals where
// the material moves counts its legitimate change as artefact.
// Then
//   S = artefact / the partial's carrier, and M = artefact / the moving render's own energy in the band,
// and the gate FAILS where some band has S >= -60 dB and M >= -20 dB: loud against the partial that made it, and not
// buried in what the render holds there anyway - and, a condition DL-009 did not need, at or above -100 dBFS (against
// a full-scale sine's energy in the same window). DL-009's renders held their level; a ramp across a level control
// drives the carrier itself toward silence, where any per-tick evaluation reads high against it: Keel's own smoother,
// read per frame, read S -49.5 dB at -109 dBFS at the bottom of such a ramp, while the same level read once per tick
// reached -86 dBFS. A floor relative to the render's loudest moment, the first build's, made a verdict depend on what
// else the script played (the review). Below the gate, S and M are reported. With no floor render the artefact is the
// band's whole energy and M is 0 dB.
//
// WHICH PERIOD. Two update periods whose images lie within the window's main lobe of each other read the same
// staircase - a 32-frame one failed 337 bands at P = 32 and 345 at P = 37, the grids 1500 and 1297 Hz apart and the
// lobe 400 Hz each side at 10 ms - so worst S and failing bands cannot name it. `exclusiveBands` measures only the
// bands no other period of the call shares; with a 50 ms window (a lobe of 80 Hz) the true period's exclusive failing
// bands outnumber the other's (the review's second pass).

namespace keel::testing::measure {

/// Where the gate looks and what it fails. The defaults are DL-009's, and the review's.
struct LevelGateOptions {
    double sampleRate = 48000.0;
    double windowSeconds = 0.010;
    double hopSeconds = 0.001;
    std::size_t zeroPad = 16;    ///< the FFT is at least this many times the window
    double bandDb = 20.0;        ///< a partial's band: the contiguous bins of its cell within this of its peak
    double floorDb = 60.0;       ///< a partial counts when its carrier is within this of the window's strongest
    double mainLobeBins = 4.0;   ///< the window's main lobe, half its width, in window bins (sampleRate / window length)
    double modulationHz = 0.0;   ///< how far a partial's own legitimate motion spreads it, beyond its trajectory
    double unmovingDb = -20.0;   ///< material is unmoving when the floors' difference is this far under them, or more
    double failSDb = -60.0;      ///< a band fails at S at or above this ...
    double failMDb = -20.0;      ///< ... where M is at or above this ...
    double failDbfs = -100.0;    ///< ... and the artefact at or above this against a full-scale sine's windowed energy
    bool exclusiveBands = false; ///< measure only the bands no other period of the call shares (naming the period)
};

/// One sideband band as measured.
struct LevelGateBand {
    bool measured = false;       ///< false: no band of this kind was measured
    std::size_t partial = 0;     ///< index into the declared partials
    int harmonic = 1;
    std::size_t image = 0;       ///< k: the band sits around k * fs / P
    bool upper = false;          ///< c + f; otherwise |c - f|
    double loHz = 0.0;
    double hiHz = 0.0;
    double sDb = -300.0;         ///< the artefact against the partial's carrier
    double mDb = -300.0;         ///< the artefact against the moving render's own energy in the band
    double dbfs = -300.0;        ///< the artefact against a full-scale sine's energy in the window
    double carrierDb = 0.0;      ///< the partial's carrier against the window's strongest
    bool movingMaterial = false; ///< the floors disagreed there: the power excess was used
    std::size_t windowBegin = 0;
};

/// What the gate found for one update period P.
struct LevelGateReport {
    double periodFrames = 0.0;
    bool applicable = false;      ///< some window held a counted partial with a band to measure
    std::size_t windows = 0;      ///< the windows measured
    std::size_t bands = 0;        ///< the bands measured, over every window
    std::size_t failingBands = 0; ///< the bands that fail, over every window (see "which period" above)
    std::size_t movingBands = 0;  ///< the bands whose floors disagreed, over every window
    LevelGateBand worst;          ///< the largest S, whatever its M
    LevelGateBand worstVisible;   ///< the largest S among bands with M at or above failMDb
    LevelGateBand worstFailing;   ///< the largest S among the failing bands
    bool fails = false;           ///< some band failed: S, M and its level in dBFS
};

namespace detail {

/// The interval {|c - f| : lo <= f <= hi}: the lower images of a partial band, folded at 0 Hz.
[[nodiscard]] constexpr std::pair<double, double> lowerImage(double c, double lo, double hi) noexcept {
    if (c >= hi) {
        return {c - hi, c - lo};
    }
    if (c <= lo) {
        return {lo - c, hi - c};
    }
    return {0.0, std::max(c - lo, hi - c)};
}

/// A declared partial's harmonic as one window sees it.
struct GatePartial {
    std::size_t partial = 0;
    int harmonic = 1;
    double fLo = 0.0;           ///< its frequency range in the window
    double fHi = 0.0;
    double fundamental = 0.0;   ///< the lowest frequency of the partial it is a harmonic of, for the validity rule
    double cellLo = 0.0;        ///< its cell, in Hz
    double cellHi = 0.0;
    double carrier = 0.0;       ///< the moving render's energy in its cell
    std::size_t bandLo = 0;     ///< its band, in bins
    std::size_t bandHi = 0;
};

/// A band in bins, for the attribution and exclusivity rules.
struct GateBandBins {
    std::size_t lo = 0;
    std::size_t hi = 0;
};

/// Whether [lo, hi] overlaps any band in `bands`.
[[nodiscard]] inline bool overlapsAny(std::span<const GateBandBins> bands, std::size_t lo, std::size_t hi) noexcept {
    for (const GateBandBins& band : bands) {
        if (lo <= band.hi && band.lo <= hi) {
            return true;
        }
    }
    return false;
}

/// The declared partials' harmonics sounding in [begin, end): merged where closer than `mergeHz`, each given its cell.
[[nodiscard]] inline std::vector<GatePartial> soundingPartials(std::span<const DeclaredPartial> partials, std::size_t begin,
                                                               std::size_t end, double nyquist, double lobeHz,
                                                               double mergeHz) {
    std::vector<GatePartial> found;
    for (std::size_t index = 0; index < partials.size(); ++index) {
        const DeclaredPartial& partial = partials[index];
        const std::size_t s = std::max(begin, partial.on);
        const std::size_t e = std::min(end, partial.off);
        if (e <= s) {
            continue;
        }
        double fmin = partial.hz;
        double fmax = partial.hz;
        if (!partial.trajectory.empty()) {
            const std::size_t last = std::min(e, partial.trajectory.size());
            if (last <= s) {
                continue;
            }
            const auto [lo, hi] = std::minmax_element(partial.trajectory.begin() + static_cast<std::ptrdiff_t>(s),
                                                      partial.trajectory.begin() + static_cast<std::ptrdiff_t>(last));
            fmin = *lo;
            fmax = *hi;
        }
        for (const int harmonic : partial.harmonics) {
            const double h = static_cast<double>(harmonic);
            GatePartial g;
            g.partial = index;
            g.harmonic = harmonic;
            g.fLo = h * fmin;
            g.fHi = h * fmax;
            g.fundamental = fmin;
            if (g.fHi > 0.0 && g.fLo < nyquist) {
                found.push_back(g);
            }
        }
    }
    std::stable_sort(found.begin(), found.end(), [](const GatePartial& x, const GatePartial& y) { return x.fLo < y.fLo; });
    std::vector<GatePartial> merged;
    for (const GatePartial& g : found) {
        if (!merged.empty() && g.fLo - merged.back().fHi <= mergeHz) {
            merged.back().fHi = std::max(merged.back().fHi, g.fHi);
            merged.back().fundamental = std::min(merged.back().fundamental, g.fundamental);
        } else {
            merged.push_back(g);
        }
    }
    for (std::size_t i = 0; i < merged.size(); ++i) {
        merged[i].cellLo = merged[i].fLo - lobeHz;
        merged[i].cellHi = merged[i].fHi + lobeHz;
        if (i > 0) {
            merged[i].cellLo = std::max(merged[i].cellLo, 0.5 * (merged[i - 1].fHi + merged[i].fLo));
        }
        if (i + 1 < merged.size()) {
            merged[i].cellHi = std::min(merged[i].cellHi, 0.5 * (merged[i].fHi + merged[i + 1].fLo));
        }
    }
    return merged;
}

} // namespace detail

/// Measures `moving` window by window over `region` for each update period in `periodsFrames`, one report per period,
/// against `floors`: renders of the same script with the control held, in the order of the values they hold it at.
/// `floorAt`, when not empty, says per frame of `moving` where its control is along them - 0 at the first floor's
/// value, floors.size() - 1 at the last's - and each window uses the floors bracketing every position it holds, its
/// nearest the one at its centre; empty, every window uses every floor, and the smallest signal difference stands for
/// the nearest. A floor shorter than region.end, or a `floorAt` shorter than it, makes the gate not applicable. The
/// spectra are taken once per window and shared between the periods.
[[nodiscard]] inline std::vector<LevelGateReport> levelGate(std::span<const float> moving,
                                                            std::span<const std::span<const float>> floors,
                                                            std::span<const double> floorAt, Region region,
                                                            std::span<const DeclaredPartial> partials,
                                                            std::span<const double> periodsFrames,
                                                            const LevelGateOptions& options = {}) {
    std::vector<LevelGateReport> reports(periodsFrames.size());
    for (std::size_t p = 0; p < periodsFrames.size(); ++p) {
        reports[p].periodFrames = periodsFrames[p];
    }
    const double fs = options.sampleRate;
    if (!(fs > 0.0) || region.end > moving.size() || region.end <= region.begin) {
        return reports;
    }
    for (const std::span<const float> floor : floors) {
        if (floor.size() < region.end) {
            return reports;
        }
    }
    if (!floorAt.empty() && floorAt.size() < region.end) {
        return reports;
    }
    const auto length = static_cast<std::size_t>(std::lround(options.windowSeconds * fs));
    const auto hop = std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(options.hopSeconds * fs)));
    if (length < 2 || length > region.end - region.begin) {
        return reports;
    }
    const std::size_t nfft = fftSizeAtLeast(options.zeroPad * length);
    const std::size_t bins = nfft / 2 + 1;
    const double binHz = fs / static_cast<double>(nfft);
    const double windowBinHz = fs / static_cast<double>(length);
    const double lobeHz = options.mainLobeBins * windowBinHz;
    const double bandRatio = std::pow(10.0, -options.bandDb / 10.0);
    const double floorRatio = std::pow(10.0, -options.floorDb / 10.0);
    const double unmovingRatio = std::pow(10.0, options.unmovingDb / 10.0);
    const std::vector<double> window = blackmanHarrisWindow(length);
    double windowSquares = 0.0;
    for (const double w : window) {
        windowSquares += w * w;
    }
    // A full-scale sine's energy in the one-sided windowed spectrum: (nfft / 2) sum (w x)^2, with x^2 averaging 1/2.
    const double fullScale = static_cast<double>(nfft) / 4.0 * windowSquares;
    const auto binAtOrAbove = [&](double hz) -> std::size_t {
        const double b = std::ceil(hz / binHz - 1e-9);
        return b <= 0.0 ? std::size_t{0} : std::min(bins - 1, static_cast<std::size_t>(b));
    };
    const auto binAtOrBelow = [&](double hz) -> std::ptrdiff_t {
        const double b = std::floor(hz / binHz + 1e-9);
        return b >= static_cast<double>(bins - 1) ? static_cast<std::ptrdiff_t>(bins - 1) : static_cast<std::ptrdiff_t>(b);
    };
    // Every band of partial `g` for images every `delta` Hz: visit(image, upper, loHz, hiHz, firstBin, lastBin).
    const auto forEachBand = [&](double delta, const detail::GatePartial& g, auto&& visit) {
        const double lo = binHz * static_cast<double>(g.bandLo);
        const double hi = binHz * static_cast<double>(g.bandHi);
        for (std::size_t image = 1;; ++image) {
            const double c = delta * static_cast<double>(image);
            if (c - hi >= fs / 2.0) {
                break;
            }
            for (const bool upper : {false, true}) {
                auto [bandLoHz, bandHiHz] =
                    upper ? std::pair<double, double>{c + lo, c + hi} : detail::lowerImage(c, lo, hi);
                bandLoHz = std::max(bandLoHz, 0.0);
                bandHiHz = std::min(bandHiHz, fs / 2.0);
                if (bandHiHz < bandLoHz) {
                    continue;
                }
                const std::size_t b0 = binAtOrAbove(bandLoHz);
                const std::ptrdiff_t last = binAtOrBelow(bandHiHz);
                if (last < static_cast<std::ptrdiff_t>(b0)) {
                    continue;
                }
                visit(image, upper, bandLoHz, bandHiHz, b0, static_cast<std::size_t>(last));
            }
        }
    };
    std::vector<unsigned char> guarded(bins);
    std::vector<double> freeCount(bins + 1);
    std::vector<double> movingFree(bins + 1);
    std::vector<std::vector<double>> floorFree(floors.size(), std::vector<double>(bins + 1));
    std::vector<std::vector<double>> differenceFree(floors.size(), std::vector<double>(bins + 1));
    std::vector<std::vector<double>> pairFree(floors.size() > 1 ? floors.size() - 1 : 0, std::vector<double>(bins + 1));
    std::vector<std::vector<std::complex<double>>> floorSpectra(floors.size());
    std::vector<std::size_t> around; // the floors this window uses, in order
    std::vector<detail::GateBandBins> claimed;
    std::vector<std::vector<detail::GateBandBins>> everyPeriodsBands(periodsFrames.size());
    std::vector<double> power(bins);
    constexpr std::size_t kNoFloor = ~std::size_t{0};
    for (std::size_t a = region.begin; a + length <= region.end; a += hop) {
        std::vector<detail::GatePartial> sounding =
            detail::soundingPartials(partials, a, a + length, fs / 2.0, lobeHz, windowBinHz);
        if (sounding.empty()) {
            continue;
        }
        const std::vector<std::complex<double>> movingSpectrum = spectrum(moving.subspan(a, length), nfft, window);
        for (std::size_t k = 0; k < bins; ++k) {
            power[k] = std::norm(movingSpectrum[k]);
        }
        std::fill(guarded.begin(), guarded.end(), static_cast<unsigned char>(0));
        double strongest = 0.0;
        for (detail::GatePartial& g : sounding) {
            const std::ptrdiff_t guardHi = binAtOrBelow(g.fHi + lobeHz + options.modulationHz);
            for (std::size_t k = binAtOrAbove(g.fLo - lobeHz - options.modulationHz);
                 static_cast<std::ptrdiff_t>(k) <= guardHi; ++k) {
                guarded[k] = 1;
            }
            const std::size_t cellLo = binAtOrAbove(g.cellLo);
            const std::ptrdiff_t cellHi = binAtOrBelow(g.cellHi);
            if (cellHi < static_cast<std::ptrdiff_t>(cellLo)) {
                continue; // carrier stays 0: never counted
            }
            std::size_t peak = cellLo;
            for (std::size_t k = cellLo; static_cast<std::ptrdiff_t>(k) <= cellHi; ++k) {
                g.carrier += power[k];
                peak = power[k] > power[peak] ? k : peak;
            }
            const double edge = power[peak] * bandRatio;
            g.bandLo = peak;
            while (g.bandLo > cellLo && power[g.bandLo - 1] >= edge) {
                --g.bandLo;
            }
            g.bandHi = peak;
            while (static_cast<std::ptrdiff_t>(g.bandHi) < cellHi && power[g.bandHi + 1] >= edge) {
                ++g.bandHi;
            }
            strongest = std::max(strongest, g.carrier);
        }
        std::erase_if(sounding, [&](const detail::GatePartial& g) {
            return g.fundamental * options.windowSeconds < 1.5 || !(g.carrier > 0.0) || g.carrier < strongest * floorRatio;
        });
        if (sounding.empty()) {
            continue;
        }
        // Strongest first, so that a band overlapping a stronger partial's band is found to be that partial's.
        std::stable_sort(sounding.begin(), sounding.end(),
                         [](const detail::GatePartial& x, const detail::GatePartial& y) { return x.carrier > y.carrier; });
        for (std::size_t k = 0; k < bins; ++k) {
            freeCount[k + 1] = freeCount[k] + (guarded[k] != 0 ? 0.0 : 1.0);
            movingFree[k + 1] = movingFree[k] + (guarded[k] != 0 ? 0.0 : power[k]);
        }
        around.clear();
        std::size_t nearest = kNoFloor;
        if (floorAt.empty()) {
            for (std::size_t f = 0; f < floors.size(); ++f) {
                around.push_back(f);
            }
        } else if (!floors.empty()) {
            const double top = static_cast<double>(floors.size() - 1);
            const auto [lowest, highest] = std::minmax_element(floorAt.begin() + static_cast<std::ptrdiff_t>(a),
                                                               floorAt.begin() + static_cast<std::ptrdiff_t>(a + length));
            const auto first = static_cast<std::size_t>(std::floor(std::clamp(*lowest, 0.0, top)));
            const auto last = static_cast<std::size_t>(std::ceil(std::clamp(*highest, 0.0, top)));
            for (std::size_t f = first; f <= last; ++f) {
                around.push_back(f);
            }
            nearest = static_cast<std::size_t>(std::lround(std::clamp(floorAt[a + length / 2], 0.0, top)));
        }
        for (const std::size_t f : around) {
            floorSpectra[f] = spectrum(floors[f].subspan(a, length), nfft, window);
            for (std::size_t k = 0; k < bins; ++k) {
                const bool counted = guarded[k] == 0;
                floorFree[f][k + 1] = floorFree[f][k] + (counted ? std::norm(floorSpectra[f][k]) : 0.0);
                differenceFree[f][k + 1] =
                    differenceFree[f][k] + (counted ? std::norm(movingSpectrum[k] - floorSpectra[f][k]) : 0.0);
            }
        }
        for (std::size_t q = 0; q + 1 < around.size(); ++q) {
            const std::vector<std::complex<double>>& x = floorSpectra[around[q]];
            const std::vector<std::complex<double>>& y = floorSpectra[around[q + 1]];
            for (std::size_t k = 0; k < bins; ++k) {
                pairFree[q][k + 1] = pairFree[q][k] + (guarded[k] == 0 ? std::norm(x[k] - y[k]) : 0.0);
            }
        }
        const bool exclusive = options.exclusiveBands && periodsFrames.size() > 1;
        if (exclusive) {
            for (std::size_t p = 0; p < periodsFrames.size(); ++p) {
                everyPeriodsBands[p].clear();
                if (!(periodsFrames[p] > 0.0)) {
                    continue;
                }
                for (const detail::GatePartial& g : sounding) {
                    forEachBand(fs / periodsFrames[p], g,
                                [&](std::size_t, bool, double, double, std::size_t b0, std::size_t b1) {
                                    everyPeriodsBands[p].push_back({b0, b1});
                                });
                }
            }
        }
        for (std::size_t p = 0; p < periodsFrames.size(); ++p) {
            LevelGateReport& report = reports[p];
            if (!(periodsFrames[p] > 0.0)) {
                continue;
            }
            claimed.clear();
            bool measuredHere = false;
            for (const detail::GatePartial& g : sounding) {
                const std::size_t claimedBefore = claimed.size();
                forEachBand(fs / periodsFrames[p], g, [&](std::size_t image, bool upper, double loHz, double hiHz,
                                                          std::size_t b0, std::size_t b1) {
                    const bool taken =
                        detail::overlapsAny(std::span<const detail::GateBandBins>(claimed.data(), claimedBefore), b0, b1);
                    claimed.push_back({b0, b1});
                    if (taken || freeCount[b1 + 1] - freeCount[b0] <= 0.0) {
                        return;
                    }
                    if (exclusive) {
                        for (std::size_t q = 0; q < periodsFrames.size(); ++q) {
                            if (q != p && detail::overlapsAny(everyPeriodsBands[q], b0, b1)) {
                                return;
                            }
                        }
                    }
                    const double inMoving = movingFree[b1 + 1] - movingFree[b0];
                    double artefact = inMoving;
                    bool movingMaterial = false;
                    if (!around.empty()) {
                        double largestFloor = 0.0;
                        double smallestDifference = 0.0;
                        for (std::size_t n = 0; n < around.size(); ++n) {
                            const std::size_t f = around[n];
                            largestFloor = std::max(largestFloor, floorFree[f][b1 + 1] - floorFree[f][b0]);
                            const double d = differenceFree[f][b1 + 1] - differenceFree[f][b0];
                            smallestDifference = n == 0 ? d : std::min(smallestDifference, d);
                        }
                        double disagreement = 0.0;
                        for (std::size_t q = 0; q + 1 < around.size(); ++q) {
                            disagreement = std::max(disagreement, pairFree[q][b1 + 1] - pairFree[q][b0]);
                        }
                        movingMaterial = largestFloor > 0.0 && disagreement > unmovingRatio * largestFloor;
                        if (movingMaterial) {
                            artefact = std::max(inMoving - largestFloor, 0.0);
                        } else if (nearest != kNoFloor) {
                            artefact = differenceFree[nearest][b1 + 1] - differenceFree[nearest][b0];
                        } else {
                            artefact = smallestDifference;
                        }
                    }
                    LevelGateBand band;
                    band.measured = true;
                    band.partial = g.partial;
                    band.harmonic = g.harmonic;
                    band.image = image;
                    band.upper = upper;
                    band.loHz = loHz;
                    band.hiHz = hiHz;
                    band.sDb = powerRatioDb(artefact, g.carrier);
                    band.mDb = powerRatioDb(artefact, inMoving);
                    band.dbfs = powerRatioDb(artefact, fullScale);
                    band.carrierDb = powerRatioDb(g.carrier, strongest);
                    band.movingMaterial = movingMaterial;
                    band.windowBegin = a;
                    measuredHere = true;
                    report.bands += 1;
                    report.movingBands += movingMaterial ? 1u : 0u;
                    if (!report.worst.measured || band.sDb > report.worst.sDb) {
                        report.worst = band;
                    }
                    const bool visible = band.mDb >= options.failMDb;
                    if (visible && (!report.worstVisible.measured || band.sDb > report.worstVisible.sDb)) {
                        report.worstVisible = band;
                    }
                    if (visible && band.sDb >= options.failSDb && band.dbfs >= options.failDbfs) {
                        report.failingBands += 1;
                        report.fails = true;
                        if (!report.worstFailing.measured || band.sDb > report.worstFailing.sDb) {
                            report.worstFailing = band;
                        }
                    }
                });
            }
            report.windows += measuredHere ? 1u : 0u;
            report.applicable = report.applicable || measuredHere;
        }
    }
    return reports;
}

/// The gate for one update period.
[[nodiscard]] inline LevelGateReport levelGate(std::span<const float> moving, std::span<const std::span<const float>> floors,
                                               std::span<const double> floorAt, Region region,
                                               std::span<const DeclaredPartial> partials, double periodFrames,
                                               const LevelGateOptions& options = {}) {
    const double periods[] = {periodFrames};
    return levelGate(moving, floors, floorAt, region, partials, std::span<const double>(periods), options).front();
}

} // namespace keel::testing::measure
