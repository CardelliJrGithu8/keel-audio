// Check 7 of the DSP-unit template - liveness as a relation between renders - and the proof that it
// can fail.
//
// THE PROOF IS WHY THIS FILE EXISTS. The check it replaces, `nonZeroOutputs > 0`, was written to ask
// whether a unit still does its job and could only ever fail against silence; nobody noticed for a
// year because a check that has never been seen to fail looks exactly like a check that works. So
// every assertion here is exercised twice: once on a unit that is right, and once on the same unit
// with a defect put in on purpose, against a silent context whose failures are counted rather than
// printed (keel::testing::Context::kSilent). If a fault stops failing, this file goes red.
//
// The defects are the ones that matter rather than the ones that are easy to write. A unit that
// returns silence is caught by the oldest check in the file; what is not caught, and what cost a
// shipped product its character, is a unit that STAYS LOUD while the thing it is for stops
// happening - EARTHQUAKE's nonlinear loop whose growl collapsed while the level stayed roughly put,
// and their example of a split that returns its input unsplit on both outputs. `StopsShaping` here
// is that shape in miniature, and it passes checks 1 to 6 of this very template: the test says so
// rather than claiming it.
//
// Check 8, the control in motion, is proved the same way at the end of the file, on the defect it
// exists for: a lowpass that is exact at every settled corner - so it passes checks 1 to 7, and its
// sweep reads the same levels as Keel's Svf to the tenth of a decibel - and blows up when its corner
// jumps. The Svf beside it is the honest unit, and both print what every jump read.

#include "dsp_unit_conformance.hpp"

#include <keel/dsp/adaa_clipper.hpp>
#include <keel/dsp/filters.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdint>
#include <numbers>
#include <string>
#include <vector>

using namespace keel;
using conformance::DspEvidence;
using conformance::DspLiveness;
using conformance::DspRun;

namespace {

/// What the demonstrator does wrong, chosen at compile time so that every edition is the same code
/// path with one thing changed.
enum class Defect {
    None,         ///< the honest unit
    StopsShaping, ///< above the break it passes its input at the same loudness: alive, and idle
    Deaf,         ///< the control does nothing at all
    Ducks,        ///< it rises with the control and stays below what it was given
};

/// A drive control into a soft clipper: the smallest unit with the shape this check is for.
///
/// The tone sits 53 bins up at N = 4096 and 48 kHz - 621.09 Hz - so the fundamental and every
/// harmonic land on bin centres and what leaks under them is the Hann window's own and nothing
/// else. The curve is SoftCubic rather than Hard because a cubic bends at every amplitude: the
/// third harmonic is there at the bottom of the sweep as well as the top, so the sweep measures a
/// character growing rather than a threshold being crossed.
template <Defect kDefect>
class DriveFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 1;
    static constexpr std::uint32_t kOutputs = 1;
    static constexpr double kSampleRate = 48000.0;
    static constexpr const char* kName =
        kDefect == Defect::None           ? "AdaaClipper<float> soft cubic, driven"
        : kDefect == Defect::StopsShaping ? "driven clipper that stops shaping and stays loud"
        : kDefect == Defect::Deaf         ? "driven clipper whose drive does nothing"
                                          : "driven clipper quieter than its own input";

    static constexpr double kToneHz = 53.0 * kSampleRate / 4096.0;
    static constexpr double kAmplitude = 0.25;
    /// Drive above which `StopsShaping` gives up, and the peak the honest unit reaches by then.
    static constexpr double kBreak = 4.0;

    base::Status prepare(const base::NonRealtime&, std::uint32_t maxFrames) {
        scratch_.assign(maxFrames == 0 ? 1u : maxFrames, 0.0f);
        reset();
        return {};
    }
    void reset() noexcept { unit_.reset(); }
    /// Control-side, on a prepared fixture and never during a render (SweptDspFixture).
    void setSweptControl(double drive) noexcept { drive_ = drive; }

    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        if constexpr (kDefect == Defect::Ducks) {
            for (std::uint32_t f = 0; f < frames; ++f) {
                outputs[0][f] = static_cast<Sample>(static_cast<double>(inputs[0][f]) * drive_ / 160.0);
            }
            return;
        }
        if constexpr (kDefect == Defect::StopsShaping) {
            if (drive_ > kBreak) {
                // Still audible, still finite, still non-zero, and no longer shaping anything: the
                // input at the loudness the shaped signal would have had.
                for (std::uint32_t f = 0; f < frames; ++f) {
                    outputs[0][f] = static_cast<Sample>(static_cast<double>(inputs[0][f]) * (1.0 / kAmplitude));
                }
                return;
            }
        }
        const double drive = kDefect == Defect::Deaf ? 1.0 : drive_;
        for (std::uint32_t f = 0; f < frames; ++f) {
            scratch_[f] = static_cast<Sample>(static_cast<double>(inputs[0][f]) * drive);
        }
        unit_.process(scratch_.data(), outputs[0], frames);
    }

    static Sample input(std::uint32_t, std::uint64_t frame) noexcept {
        constexpr double kTwoPi = 2.0 * std::numbers::pi;
        return static_cast<Sample>(kAmplitude * std::sin(kTwoPi * kToneHz / kSampleRate * static_cast<double>(frame)));
    }

private:
    dsp::AdaaClipper<float> unit_{dsp::ClipCurve::SoftCubic};
    std::vector<float> scratch_;
    double drive_ = 1.0;
};

/// The declaration the honest unit is gated by. The band starts above the second harmonic and ends
/// at 20 kHz rather than at Nyquist, because what lives in the last four kilohertz of a nonlinearity
/// is whatever aliasing survives and not the character being asked about. No floor against the
/// input: this band is one the input does not occupy, so sitting below it there is what every
/// distortion does at rest and is not a defect.
///
/// **Both thresholds are derived from both sides, and both sides are printed by the tests below.**
/// A bound chosen against the working case alone can sit anywhere and happen to work (EARTHQUAKE,
/// who has made that mistake three times for three in one product). Measured here, drive 1 to 16:
///
///   honest         -57.2, -39.2, -21.1, -12.0, -9.4 dB   rises 47.8 dB, smallest step +2.6 dB
///   stops shaping  -57.2, -39.2, -21.1, -140.3, -140.3   rises 36.1 then FALLS 119.2 dB
///   deaf control   -57.2 five times                      rises 0.0 dB, exactly
///
/// So the fall allowance separates +2.6 from -119.2 and the rise bound separates 47.8 from 0.0.
/// 1 dB and 6 dB sit between them with room on both sides rather than against either.
const DspLiveness kDriveLiveness{
    .lowHz = 1500.0,
    .highHz = 20000.0,
    .sweep = {1.0, 2.0, 4.0, 8.0, 16.0}, // the ends of the control's real range, not a spread inside it
    .maxFallDb = 1.0,
    .minRiseDb = 6.0,
};

/// The same unit measured where its input DOES live, which is the only place a floor means
/// anything: the fundamental. Both sides again, at the top of the sweep, against an input of
/// -15.1 dB in this band: the honest unit reads -1.0 dB, which is 14.1 dB ABOVE what it was given,
/// and `Ducks` reads -35.1 dB, which is 20.0 dB below it. A floor of 1 dB sits between two
/// measurements 34 dB apart.
///
/// Note how much smaller the honest unit's spread is here than in the band above - 10.7 dB against
/// 47.8 - for the same unit and the same sweep. That is the band choice doing the work, and the
/// reason the header says to pick one with the fixture's own signal in front of you.
const DspLiveness kFundamentalLiveness{
    .lowHz = 500.0,
    .highHz = 800.0,
    .sweep = {1.0, 2.0, 4.0, 8.0, 16.0},
    .maxFallDb = 1.0,
    .minRiseDb = 6.0,
    .belowInputDb = 1.0,
};

const DspRun kRun{.maxFrames = 256, .totalFrames = 8192};

/// What check 7 did when it was run alone against a context that counts without printing: how many
/// comparisons failed, the text of the ones that did, and the line the summary would have carried.
/// The text matters as much as the count - a fault injection that asserts only that something failed
/// passes when the wrong check fires.
struct Probe {
    std::uint32_t failures = 0;
    std::string caught;
    std::string summary;
};

template <Defect kDefect>
[[nodiscard]] Probe livenessProbe(const DspLiveness& declared) {
    const base::NonRealtime nrt;
    keel::testing::Context silent{keel::testing::Context::kSilent};
    DspEvidence evidence;
    conformance::checkDspLiveness<DriveFixture<kDefect>>(silent, nrt, kRun, declared, evidence);
    return Probe{silent.failures(), silent.caught(), evidence.liveness};
}

/// Prints what an injected defect actually reads. A verdict is something to believe and a row of
/// numbers is something to look at: these are the numbers the thresholds in `kDriveLiveness` are
/// derived from, and if a change to the demonstrator moves them, the log says so on every leg
/// rather than the next person re-deriving them from a comment.
template <Defect kDefect>
void show(const char* what, const Probe& probe) {
    std::printf("    %s: %s\n", what, probe.summary.c_str());
}

} // namespace

// The honest unit, gated for real: this one reports into the run's own context, so the framework has
// a unit whose liveness is checked on every leg rather than only a mechanism that could check one.
KEEL_TEST(dsp_liveness_gates_a_driven_clipper) {
    const base::NonRealtime nrt;
    DspEvidence evidence;
    conformance::checkDspLiveness<DriveFixture<Defect::None>>(ctx, nrt, kRun, kDriveLiveness, evidence);
    std::printf("    %s\n", evidence.liveness.c_str());
    KEEL_CHECK(evidence.liveness.find("UNGATED") == std::string::npos);
}

// The defect that matters, and the reason this check exists rather than the one it replaces: it
// passes every other check in the template, including the one that asks whether there is output.
KEEL_TEST(dsp_liveness_catches_a_unit_that_stays_loud_and_stops_working) {
    using Broken = DriveFixture<Defect::StopsShaping>;
    const base::NonRealtime nrt;
    keel::testing::Context probe{keel::testing::Context::kSilent};
    DspEvidence evidence;
    conformance::checkDspRealtimeSafety<Broken>(probe, nrt, kRun);
    conformance::checkDspPartitionIndependence<Broken>(probe, nrt, kRun, evidence);
    conformance::checkDspResetDeterminism<Broken>(probe, nrt, kRun);
    conformance::checkDspZeroFrames<Broken>(probe, nrt, kRun);
    KEEL_CHECK_EQ(probe.failures(), 0u); // realtime, block plans, reset, zero-frame calls: all clean
    KEEL_CHECK(evidence.nonZeroOutputs > 0); // and the old liveness check passes on it too

    const Probe broken = livenessProbe<Defect::StopsShaping>(kDriveLiveness);
    show<Defect::StopsShaping>("stops shaping", broken);
    KEEL_CHECK(broken.failures > 0);
    KEEL_CHECK(broken.caught.find("FELL") != std::string::npos); // the fall check, not some other one
    KEEL_CHECK_EQ(livenessProbe<Defect::None>(kDriveLiveness).failures, 0u);
}

KEEL_TEST(dsp_liveness_catches_a_control_that_does_nothing) {
    const Probe deaf = livenessProbe<Defect::Deaf>(kDriveLiveness);
    show<Defect::Deaf>("deaf control", deaf);
    KEEL_CHECK(deaf.failures > 0);
    // A sweep that changes nothing tests nothing, and it does so by passing - so what must fire is
    // the rise check, not a fall that never happened.
    KEEL_CHECK(deaf.caught.find("changed by only") != std::string::npos);
    KEEL_CHECK(deaf.caught.find("FELL") == std::string::npos);
    KEEL_CHECK_EQ(livenessProbe<Defect::None>(kDriveLiveness).failures, 0u);
}

KEEL_TEST(dsp_liveness_catches_an_effect_quieter_than_its_own_input) {
    const Probe ducking = livenessProbe<Defect::Ducks>(kFundamentalLiveness);
    show<Defect::Ducks>("ducking, at the fundamental", ducking);
    show<Defect::None>("the honest unit, same band", livenessProbe<Defect::None>(kFundamentalLiveness));
    KEEL_CHECK(ducking.failures > 0);
    // The floor, and only the floor: this defect rises with its control and never falls, so a
    // failure naming the rise or the fall would be a different defect than the one injected.
    KEEL_CHECK(ducking.caught.find("BELOW the unit's own input") != std::string::npos);
    KEEL_CHECK(ducking.caught.find("FELL") == std::string::npos);
    KEEL_CHECK(ducking.caught.find("changed by only") == std::string::npos);
    // The same declaration on the honest unit passes, so what failed was the floor and not the band.
    KEEL_CHECK_EQ(livenessProbe<Defect::None>(kFundamentalLiveness).failures, 0u);
}

KEEL_TEST(dsp_liveness_refuses_a_sweep_that_changes_direction) {
    DspLiveness zigzag = kDriveLiveness;
    zigzag.sweep = {1.0, 4.0, 2.0, 8.0};
    const Probe refused = livenessProbe<Defect::None>(zigzag);
    KEEL_CHECK(refused.failures > 0);
    KEEL_CHECK(refused.caught.find("changes direction") != std::string::npos);
    KEEL_CHECK(refused.summary.find("changes direction") != std::string::npos);
}

KEEL_TEST(dsp_liveness_says_ungated_rather_than_passing_on_nothing) {
    const Probe silent = livenessProbe<Defect::None>(DspLiveness{});
    KEEL_CHECK_EQ(silent.failures, 0u);
    KEEL_CHECK(silent.summary.find("UNGATED") != std::string::npos);

    DspLiveness declared;
    declared.reasonOff = "a demonstrator with its sweep deliberately withheld";
    const Probe excused = livenessProbe<Defect::None>(declared);
    KEEL_CHECK_EQ(excused.failures, 0u);
    KEEL_CHECK(excused.summary.find("UNGATED") == std::string::npos);
    KEEL_CHECK(excused.summary.find("deliberately withheld") != std::string::npos);
}

// A set-aside that cannot notice its own repair is what this whole check exists against.
KEEL_TEST(dsp_liveness_finding_sets_failures_aside_and_fails_when_they_stop) {
    DspLiveness withFinding = kDriveLiveness;
    withFinding.finding = "the demonstrator's own StopsShaping defect, drive above 4, tone 621 Hz at 48 kHz";
    const Probe setAside = livenessProbe<Defect::StopsShaping>(withFinding);
    KEEL_CHECK_EQ(setAside.failures, 0u); // set aside, not red
    KEEL_CHECK(setAside.summary.find("set aside on finding") != std::string::npos);
    KEEL_CHECK(setAside.summary.find("FELL") != std::string::npos); // the numbers stay in the output

    // The unit that is well, declaring the same finding: every check passes, and THAT is the failure.
    const Probe repaired = livenessProbe<Defect::None>(withFinding);
    KEEL_CHECK(repaired.failures > 0);
    KEEL_CHECK(repaired.caught.find("NO LONGER REPRODUCES the finding") != std::string::npos);
    KEEL_CHECK(repaired.summary.find("NO LONGER REPRODUCED by this sweep") != std::string::npos);
}

// ---- Check 8: the control in motion ------------------------------------------------------------------

namespace {

/// The two forms of one lowpass that check 8's demonstrator puts side by side.
enum class Form {
    Svf,          ///< Keel's state-variable filter: right at rest, and right while its corner jumps
    DirectFormII, ///< the textbook canonical biquad: right at rest, wrong when its corner jumps UP
    SvfStoredOnly, ///< the Svf whose moveControl only STORES the corner, for the next re-design: it never moves
};

/// The canonical direct form II biquad, written here because nothing in Keel should be. Its one
/// state line holds the input filtered by the POLES ALONE, and at a low corner the poles' gain is
/// enormous - about 1 / (1 + a1 + a2) at DC - while the zeros, just as small, scale the state back
/// down to the output. So every settled corner is exact. Jump the corner up and the new zeros, far
/// larger, multiply a state built for the old ones: the output leaps by their ratio before the
/// state can drain. Keel's Biquad keeps its state after the zeros instead (transposed), and fails
/// the other way - on a downward jump, which its fixture in dsp_unit_conformance_test.cpp records.
struct DirectFormIILowpass {
    dsp::BiquadCoefficients c{};
    float w1 = 0.0f;
    float w2 = 0.0f;

    [[nodiscard]] float tick(float x) noexcept {
        const float w = x - c.a1 * w1 - c.a2 * w2;
        const float y = c.b0 * w + c.b1 * w1 + c.b2 * w2;
        w2 = w1;
        w1 = w;
        return y;
    }
};

/// One lowpass on white noise whose corner is the control, in either form. Both use Keel's own
/// designs - the Svf its coefficients, the direct form II the Biquad's RBJ lowpass - and at the
/// same corner and Q the two are the same filter, which is why their settled sweeps agree.
template <Form kForm>
class LowpassFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 1;
    static constexpr std::uint32_t kOutputs = 1;
    static constexpr double kSampleRate = 48000.0;
    static constexpr double kQ = 0.7071;
    static constexpr const char* kName = kForm == Form::Svf            ? "Svf lowpass, corner jumping"
                                         : kForm == Form::DirectFormII ? "direct form II lowpass, corner jumping"
                                                                       : "Svf lowpass, corner stored but never applied";

    base::Status prepare(const base::NonRealtime&, std::uint32_t) {
        design();
        reset();
        return {};
    }
    void reset() noexcept {
        svf_.reset();
        directForm_.w1 = 0.0f;
        directForm_.w2 = 0.0f;
    }
    /// Control-side, on a prepared fixture and never during a render (SweptDspFixture).
    void setSweptControl(double hz) noexcept {
        hz_ = hz;
        design();
    }
    /// Realtime, between two process() calls of a running render (MovingDspFixture): a re-design
    /// and nothing else, so the state the new corner finds is the state the old one left.
    void moveControl(double hz) noexcept {
        hz_ = hz;
        if constexpr (kForm != Form::SvfStoredOnly) {
            design();
        }
    }
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept {
        for (std::uint32_t f = 0; f < frames; ++f) {
            if constexpr (kForm != Form::DirectFormII) {
                outputs[0][f] = svf_.tick(inputs[0][f]).lp;
            } else {
                outputs[0][f] = directForm_.tick(inputs[0][f]);
            }
        }
    }
    static Sample input(std::uint32_t, std::uint64_t frame) noexcept {
        return static_cast<Sample>(conformance::conformanceNoise(0, frame));
    }

private:
    void design() noexcept {
        svf_.set(hz_, kQ, kSampleRate);
        directForm_.c = dsp::BiquadCoefficients::lowpass(hz_, kQ, kSampleRate);
    }

    dsp::Svf svf_;
    DirectFormIILowpass directForm_;
    double hz_ = 1000.0;
};

/// The declaration both forms are held to, and both sides of every bound in it, printed by the tests
/// below. At rest (check 7) the two forms read the same five levels, -35.4, -30.7, -25.9, -20.2 and
/// -15.5 dB: a rise of 19.9 dB with a smallest step of +4.7, where a corner that did nothing would
/// rise 0. Moving (check 8), 2048 frames apart - many time constants of the slowest corner,
/// 2Q / (2 pi 100 Hz) or 108 frames - the Svf's worst jump reads +0.0 dB and the direct form II's
/// failing ones +32.7 to +43.4. The 6 dB allowance is check 8's default, and these are the numbers
/// the default is derived from.
const DspLiveness kCornerLiveness{
    .lowHz = 20.0,
    .highHz = 20000.0,
    .sweep = {100.0, 300.0, 900.0, 2700.0, 8000.0},
    .maxFallDb = 1.0,
    .minRiseDb = 6.0,
    .motion = {.jumpSpacingFrames = 2048},
};

/// What check 8 did, run alone against a context that counts without printing.
template <Form kForm>
[[nodiscard]] Probe motionProbe(const DspLiveness& declared) {
    const base::NonRealtime nrt;
    keel::testing::Context silent{keel::testing::Context::kSilent};
    DspEvidence evidence;
    conformance::checkDspMotion<LowpassFixture<kForm>>(silent, nrt, kRun, declared, evidence);
    return Probe{silent.failures(), silent.caught(), evidence.motion};
}

/// Checks 1 to 7 of the template on one form, against a silent context: how many failed, and the
/// line check 7 would have printed.
template <Form kForm>
[[nodiscard]] Probe atRestProbe() {
    using Fixture = LowpassFixture<kForm>;
    const base::NonRealtime nrt;
    keel::testing::Context silent{keel::testing::Context::kSilent};
    DspEvidence evidence;
    conformance::checkDspRealtimeSafety<Fixture>(silent, nrt, kRun);
    conformance::checkDspPartitionIndependence<Fixture>(silent, nrt, kRun, evidence);
    conformance::checkDspResetDeterminism<Fixture>(silent, nrt, kRun);
    conformance::checkDspZeroFrames<Fixture>(silent, nrt, kRun);
    conformance::checkDspInPlace<Fixture>(silent, nrt, kRun);
    conformance::checkDspLiveness<Fixture>(silent, nrt, kRun, kCornerLiveness, evidence);
    return Probe{silent.failures(), silent.caught(), evidence.liveness};
}

void showMotion(const char* what, const Probe& probe) {
    std::printf("    %s: %s\n", what, probe.summary.c_str());
}

} // namespace

// The honest unit, gated for real on all eight checks: Keel's Svf, whose corner may jump.
KEEL_TEST(dsp_motion_gates_an_svf_whose_corner_jumps) {
    conformance::runDspUnitConformance<LowpassFixture<Form::Svf>>(ctx, conformance::DspClaims{.inPlace = true}, kRun,
                                                                  kCornerLiveness);
}

// The defect check 8 exists for, and the argument for it in one place: a filter that passes every
// check 1 to 7 - its settled sweep is the Svf's to the tenth of a decibel - and is still wrong,
// because it is wrong only while its control moves.
KEEL_TEST(dsp_motion_catches_a_filter_right_at_rest_and_wrong_while_its_corner_jumps) {
    const Probe svfAtRest = atRestProbe<Form::Svf>();
    const Probe directAtRest = atRestProbe<Form::DirectFormII>();
    std::printf("    at rest, direct form II: %s\n", directAtRest.summary.c_str());
    KEEL_CHECK_EQ(directAtRest.failures, 0u); // realtime, block plans, reset, zero frames, in place, liveness
    KEEL_CHECK_EQ(svfAtRest.failures, 0u);
    KEEL_CHECK(directAtRest.summary == svfAtRest.summary); // the same levels at every settled corner

    const Probe broken = motionProbe<Form::DirectFormII>(kCornerLiveness);
    const Probe honest = motionProbe<Form::Svf>(kCornerLiveness);
    showMotion("direct form II", broken);
    showMotion("Svf", honest);
    KEEL_CHECK_EQ(honest.failures, 0u);
    // What fired is the motion relation and not some other check, and it fired on UPWARD jumps
    // only. Not on all of them: the first reads +0.0 dB on this input while the next three read
    // tens of dB, because where a jump lands in the signal decides how large its transient is -
    // which is the reason the check jumps eight times rather than once.
    KEEL_CHECK(broken.failures > 0);
    KEEL_CHECK(broken.failures <= 4u);
    KEEL_CHECK(broken.caught.find("louder while its control moves") != std::string::npos);
    KEEL_CHECK(broken.caught.find("(100 -> 8000)") != std::string::npos);
    KEEL_CHECK(broken.caught.find("(8000 -> 100)") == std::string::npos);
}

KEEL_TEST(dsp_motion_says_ungated_for_a_swept_unit_that_cannot_move) {
    const base::NonRealtime nrt;
    // The driven clipper is swept (check 7) and has no moveControl: nothing runs, nothing passes.
    {
        keel::testing::Context silent{keel::testing::Context::kSilent};
        DspEvidence evidence;
        conformance::checkDspMotion<DriveFixture<Defect::None>>(silent, nrt, kRun, kDriveLiveness, evidence);
        KEEL_CHECK_EQ(silent.failures(), 0u);
        KEEL_CHECK_EQ(silent.passes(), 0u);
        KEEL_CHECK(evidence.motion.find("UNGATED") != std::string::npos);
    }
    {
        DspLiveness excused = kDriveLiveness;
        excused.motion.reasonOff = "a demonstrator whose drive is never automated";
        keel::testing::Context silent{keel::testing::Context::kSilent};
        DspEvidence evidence;
        conformance::checkDspMotion<DriveFixture<Defect::None>>(silent, nrt, kRun, excused, evidence);
        KEEL_CHECK_EQ(silent.failures(), 0u);
        KEEL_CHECK(evidence.motion.find("UNGATED") == std::string::npos);
        KEEL_CHECK(evidence.motion.find("never automated") != std::string::npos);
    }
    // No sweep, no line: a unit with nothing to move along has nothing to say about moving.
    {
        keel::testing::Context silent{keel::testing::Context::kSilent};
        DspEvidence evidence;
        conformance::checkDspMotion<LowpassFixture<Form::Svf>>(silent, nrt, kRun, conformance::noSweep("none"),
                                                               evidence);
        KEEL_CHECK_EQ(silent.failures(), 0u);
        KEEL_CHECK(evidence.motion.empty());
    }
}

// A control that moves on paper only - moveControl keeps the corner for the next re-design, as a
// unit that applies it on reset would - renders exactly the settled render it started from, and
// every window of that is inside the reference, so without a guard all eight jumps passed (the
// batch review of 2026-09-23 found the honest Svf corner and the reverb staying green with the
// fixtures' moves disabled). Check 8 refuses it before any jump is recorded as passing.
KEEL_TEST(dsp_motion_fails_a_control_that_never_moves) {
    const Probe stored = motionProbe<Form::SvfStoredOnly>(kCornerLiveness);
    showMotion("Svf, corner stored only", stored);
    KEEL_CHECK(stored.failures > 0);
    KEEL_CHECK(stored.caught.find("the control never moved") != std::string::npos);
    KEEL_CHECK(stored.summary.find("never moved") != std::string::npos);
    KEEL_CHECK(stored.summary.find("worst window per jump") == std::string::npos); // no jump verdict at all
}

KEEL_TEST(dsp_motion_refuses_jumps_with_no_declared_spacing) {
    DspLiveness undeclared = kCornerLiveness;
    undeclared.motion.jumpSpacingFrames = 0;
    const Probe refused = motionProbe<Form::Svf>(undeclared);
    KEEL_CHECK(refused.failures > 0);
    KEEL_CHECK(refused.caught.find("Declare jumpSpacingFrames") != std::string::npos);
}

// Check 7's set-aside, with check 7's safeguard: a finding that stops failing fails the run.
KEEL_TEST(dsp_motion_finding_sets_failures_aside_and_fails_when_they_stop) {
    DspLiveness withFinding = kCornerLiveness;
    withFinding.motion.finding = "the demonstrator's direct form II, upward jumps 100 -> 8000 Hz, Q 0.7071, 48 kHz";
    const Probe setAside = motionProbe<Form::DirectFormII>(withFinding);
    KEEL_CHECK_EQ(setAside.failures, 0u); // set aside, not red
    KEEL_CHECK(setAside.summary.find("of 8 jumps FAIL, set aside on finding") != std::string::npos);
    KEEL_CHECK(setAside.summary.find("louder while its control moves") != std::string::npos); // the numbers stay

    const Probe repaired = motionProbe<Form::Svf>(withFinding);
    KEEL_CHECK(repaired.failures > 0);
    KEEL_CHECK(repaired.caught.find("NO LONGER REPRODUCE the finding") != std::string::npos);
    KEEL_CHECK(repaired.summary.find("NO LONGER REPRODUCED by these jumps") != std::string::npos);
}
