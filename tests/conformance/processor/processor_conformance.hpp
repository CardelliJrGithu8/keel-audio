#pragma once

#include "../common/band_level.hpp"
#include "../common/block_plans.hpp"

#include <keel/base/rt_guard.hpp>
#include <keel/events/event.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/state/tree.hpp>
#include <keel/testing/measure/levelgate.hpp>
#include <keel/testing/measure/switchclick.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <limits>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <vector>

// Processor conformance template (docs/REALTIME_SAFETY.md RS-9, RS-12b, ADR-0016). Every
// processor::Model instantiates runProcessorConformance() in a test with a Script: the automation,
// bypass toggles and events a render carries, and how long it runs. The model is driven the way an
// adapter drives it, through processor::Instance and processor::testing::Host, and every output bus
// is compared. The checks:
//
//   1. layout negotiation: the default layouts are accepted, an unsupported proposal is countered
//      with supported layouts, and the instance configures with every layout its first bus supports;
//   2. realtime safety: the script rendered with zero-frame calls among seeded random block sizes,
//      a reset, and the script again in maximum blocks, with a snapshot published after every
//      block, under KEEL_CHECK_REALTIME_SAFE and with no allocation in Guarded builds;
//   3. block-partition independence: the standard block plans (common/block_plans.hpp: single
//      frames, maximum blocks, primes, seeded random sizes, zero-frame calls interleaved) render
//      every output bus bit-identically to single frames, and so does a host's flush: a zero-frame
//      call at every automated frame, carrying that frame's points and bypass toggles (a zero-frame
//      call carries the points due at its frame in every plan); a zero-frame call writes no output
//      sample, no call returns ProcessStatus::Error and no event is dropped. The single-frame
//      reference must hold non-zero samples before the script first engages bypass (the model's
//      own output, not the framework's dry path), or every comparison would be vacuous;
//   4. reset determinism: an instance dirtied with the script's events and another stretch of
//      signal, then reset, renders what a fresh instance renders. The dirtying carries no
//      automation and no bypass, because reset() keeps parameter values by contract;
//   5. state round trip: the script's automation applied as Control-side values (and the script's
//      edits of the model's own state) saved as a preset and loaded into a fresh instance
//      reproduces every parameter and the output of the script's events and signal on every bus.
//      A model with parameters of its own must have moved one from its default, or the round trip
//      proves nothing. A model that keeps SESSION state - a clock, a preference, anything a preset
//      load must leave as it was - declares it (`Script::editSessionState`), and two more follow: a
//      preset saved with the session edited is the same tree as one saved without, and editing the
//      session then loading a preset gives the same project and the same output as loading the
//      preset then editing;
//   7. liveness: the model still does the thing it is for, as a relation between renders rather
//      than a property of one. The declared control is swept through its declared values and the
//      band level is taken from the tail of each render: it may not FALL as the control rises, by
//      more than the model declares, and - when the model declares a number for it - no swept point
//      may sit further below the same script bypassed than that number allows. A model that
//      declares no sweep is printed as UNGATED, or with the reason it gave, and nothing is recorded
//      as having passed. See `Liveness`, and why it exists;
//   8. in place: a host that shares buffers - each output bus on the input bus it is paired with, or
//      the main output on the main input - renders every output bus bit-identically to separate
//      buffers, the script's bypass toggles included, under the realtime guard and allocating
//      nothing. A model with CapabilityInPlace works on the shared buffer itself; one without never
//      sees it shared, because the Instance copies such an input first; and the framework bypass
//      plays the input as it arrived either way. A model with no output as wide as an input it could
//      share is printed as NOT APPLICABLE;
//   9. moving controls: every automatable parameter moving at once - a ramp across its range, a hold,
//      a step back, then a cycle with a phase of its own - rendered under the standard block plans, at
//      the script's rate and at twice it, bit-identically to single frames and finite throughout. A control evaluated once per block, or
//      per span between points, renders differently under different plans while it moves, and every
//      check above passes on a script that holds its controls still. Report-only unless the model
//      gates it (`MovingControls::gate`), as liveness was: landing it reddened no product's tests.
//      Its CLICK PART (`Clicks`, off unless the model turns it on) moves each control alone against
//      declared partials and measures what a plan-independent step leaves: images of a staircase by
//      DL-009's level gate, a switch's click by its far energy, both from keel/testing/measure.
//
// The factory builds a fresh Instance; models that need constructor arguments pass a lambda. A
// failure names the model, the check, the block plan and the first differing sample with its bits
// in hexadecimal; each model prints one line of what ran and what the reference render held.

namespace keel::conformance {

using processor::Frames;

/// No control declared for the liveness sweep.
inline constexpr std::uint32_t kNoControl = 0xFFFFFFFFu;

/// What "this processor is still doing the thing it is for" means for one model, declared so that
/// it can be measured rather than assumed (check 7 at the top of this file).
///
/// **The sweep is static.** Each point sets the control at frame 0 and renders, so what is measured
/// is a settled model at rest: a model whose steady-state response stops responding is caught, and a
/// model that is right at every settled value and wrong while the control MOVES - a click on a
/// coefficient update, an overshooting smoother, a dropped sample on a recompute - is not. "Check 7
/// passed" does not mean automation was exercised (EARTHQUAKE, 2026-09-20).
///
/// It exists because the liveness this template already had could not fail for the reason it was
/// written: the contract asked the reference render to hold non-zero samples, which a unit 200 dB
/// down satisfies. EARTHQUAKE shipped a drive whose top fifth made the instrument 25.3 dB quieter
/// than the same material undriven in the band it acts on, worsening as the control rose, while
/// staying plainly audible - and every gate passed. (Their EXP-006, and the conditions belong with
/// the number: one C1 note at A4 = 440, the band above 200 Hz, that control at 100 %.) Liveness is a
/// relation between two renders, not a property of one.
struct Liveness {
    /// The band the effect acts in. Energy outside it is not measured, because an effect that
    /// hollows out its own band while adding hiss elsewhere is the failure, not the pass. The band
    /// edges land on DFT bins of width sampleRate/N, where N is the largest power of two at or
    /// below `total` capped at 4096: a model measuring a narrow low band lengthens its script.
    ///
    /// **The band and the script are chosen together.** A band above the fundamental is not a fixed
    /// frequency: EARTHQUAKE's 200 Hz is right for their case at C1 and wrong an octave up. The
    /// check does not know what the script plays and should not, so an author who picks a band
    /// without looking at the score is picking it from nothing.
    ///
    /// **The top edge is a decision too, and Nyquist is usually the wrong one.** Declare the top
    /// where the character lands, not where the sample rate ends. EARTHQUAKE's argument, and it
    /// generalises: GRIND is a nonlinear loop running at four times the rate, so what lives between
    /// 20 and 24 kHz is whatever aliasing survives decimation - a band open to Nyquist measures the
    /// alias floor along with the growl, and the number then moves for reasons that have nothing to
    /// do with whether the effect is alive. They declare 20 kHz explicitly although it is also the
    /// default, so that the next reader sees a decision rather than an omission.
    double lowHz = 20.0;
    double highHz = 20000.0;
    /// The control the effect's strength rides on, and the values to sweep it through, in the same
    /// plain units the script's automation carries. Fewer than two values: no sweep, and no check.
    /// Each swept render is the script with THIS control's own automation points and every bypass
    /// toggle removed, so that what differs between two renders is the control and nothing else.
    ///
    /// **Ordered by increasing EFFECT, not by increasing plain value.** For most controls those are
    /// the same thing and the values ascend. For an inverse control they are opposite, and the
    /// plain values are written LARGEST FIRST: `earthquake.violence.protect` is the frequency below
    /// which the sound stays clean, so raising it makes the effect smaller, and so does a high-pass
    /// cutoff, a Damping, a Clean or a Dry. Declared the other way round, the fall check fires on a
    /// model that is working perfectly. The sweep must be monotonic in plain value in one direction
    /// or the other; one that changes direction is an author error and is refused.
    ///
    /// **Put the ENDS of the control's real range on the list, not just a spread across it.** A
    /// defect that lives in the last tenth of a knob is invisible to a sweep that stops short of it,
    /// and what such a sweep shows instead is a clean monotone rise - a pass, and a convincing one.
    /// EARTHQUAKE's is caught by 0/25/50/75/100 only because 100 is on the list; the same sweep
    /// ending at 90 would have said the engine was well (their point, 2026-09-20). Spread tells you
    /// the shape between the ends; only the ends tell you about the ends.
    std::uint32_t control = kNoControl;
    std::vector<float> sweepPlain;
    /// How many frames the swept renders are, when that is not the script's own `total`. Zero, the
    /// default, uses the script's. It moves the measuring window LATER rather than making it
    /// longer: the window is the last 4096 frames of the render at most, which is the cap that
    /// keeps the Goertzel affordable, so a 48000-frame liveness render is measured over its last
    /// 4096 frames - 915 ms to 1.000 s at 48 kHz - and the resolution stays 11.7 Hz either way.
    /// That is exactly what a slow onset needs and it is not a way to a sharper band edge.
    ///
    /// A model whose character arrives slowly needs a window that sits after it -
    /// EARTHQUAKE's growl starts about a quarter of a second after the note -
    /// and lengthening `total` for that would make every OTHER check render the same length, which
    /// none of them wants: block-partition independence, reset determinism and the state round trip
    /// pay 23x the work for a window they never look at. Their finding, 2026-09-20, and the reason
    /// it is worth a field rather than a note: the products needing the longest window are the ones
    /// whose DSP costs most per frame. The script's events and its other automation still play at
    /// their own frames; a longer liveness render simply carries on past them.
    Frames total = 0;
    /// How far the band level may FALL between neighbouring sweep points, in dB. This is the check
    /// with teeth, and the reason it goes first: it tests a SHAPE - more of the control may not
    /// mean less of the effect - which is much harder to tune into passing by accident than any
    /// single threshold. EARTHQUAKE's defect sweeps 62.7, 63.1, 39.7, 33.3, 22.4 dB; a fall of 1 dB
    /// is the default tolerance and their second step alone is 23 dB.
    double maxFallDb = 1.0;
    /// How far the level must RISE from the bottom of the sweep to the top, in dB. A sweep that
    /// changes nothing tests nothing, and it does so by PASSING, which is the failure mode this
    /// check exists to stop: EARTHQUAKE's GRIND growl arrives about a quarter of a second after the
    /// note, so a 2048-frame script - 43 ms - would have compared five renders of the same audio
    /// and passed on all of them (their finding, 2026-09-20). Set it to 0 only with a comment
    /// saying why this control's effect is invisible to a band level.
    double minRiseDb = 0.5;
    /// How far below the same script BYPASSED the band level may sit with the control at the TOP
    /// of its sweep, in dB - the effect fully engaged, which is where "this makes the sound quieter
    /// than not having it" is a defect rather than a setting. The low end of a sweep is often
    /// legitimately quiet (a gain at 0.25), which is why the floor is not asked of every point;
    /// what protects the middle is the fall tolerance above.
    ///
    /// NaN, the default, means the model has not declared one and the check does not run: a
    /// limiter, a gate and a reverb's wet-only output all legitimately sit below bypass, so a
    /// number here is a claim about this model and not a framework constant. A model with no input
    /// bus has nothing to be bypassed to, and the check reports itself as not applicable rather
    /// than passing on silence.
    double belowBypassDb = std::numeric_limits<double>::quiet_NaN();
    /// Why this model declares no sweep, when it declares none: a metering unit, a utility, a
    /// control whose effect no band level can see. A model that gives neither a sweep nor a reason
    /// is reported as UNGATED in the summary, which is the honest description of it - no check ran,
    /// so no check passed.
    ///
    /// This is NOT the field for a model that has the control, has measured it, and has found the
    /// claim does not hold today. That is `finding`, below: it keeps the declaration in the code,
    /// prints the numbers on every run, and cannot be left lying around.
    const char* reasonOff = nullptr;
    /// A defect this model has measured and recorded, which its own sweep currently fails on. The
    /// sweep still runs and still prints every level; its failures are set aside and named rather
    /// than reddening the gate, and `KEEL_TEST_FINDINGS=1` turns them back into real failures for
    /// anyone working on it. Name the finding so that the reason is reachable from the output - an
    /// experiment, an entry, a file.
    ///
    /// **A set-aside that cannot notice its own repair is the thing this whole check exists against,
    /// so this one fails when the sweep stops failing**: every check passing while a finding is
    /// declared is itself a failure, saying that the declared sweep no longer reproduces it. Note
    /// the wording, which is EARTHQUAKE's and load-bearing: what has been shown is that the DECLARED
    /// SWEEP does not reproduce the finding, which for a sharp-edged defect is much weaker than
    /// "fixed". Theirs moves 14 dB under a 0.45 % change in pitch.
    ///
    /// It exists because the first product to declare a sweep measured a 28 dB collapse at the top
    /// of its control - on the engine that had shipped the fix for exactly that - and its other
    /// three options were all worse: a permanently red gate that blocks every landing, a range
    /// chosen until the check agrees, or a new bound picked by eye from a quantity that moves 14 dB
    /// under a 0.45 % pitch change. This is the fourth: the numbers stay in the output, nothing is
    /// silently green, and nothing is blocked.
    ///
    /// **The "confirm it wider" clause earned itself on its first real use** (EARTHQUAKE,
    /// 2026-09-21). They fixed the defect and came to delete this finding; their first repair had
    /// moved the boundary from velocity 0.9 to 0.2 rather than removing it, and it passed the
    /// conformance sweep, passed the product grid they had already run, and passed a brand-new
    /// two-dimensional gate written for this exact defect - because that gate's sweep stopped at
    /// 0.3. Only confirming it under conditions WIDER than the finding names caught it. Note what
    /// that is a second instance of: a sweep that stops short of a control's real range shows a
    /// clean result and is believed (see `sweepPlain`). The root cause was one line - the loop
    /// closes through a saturator, so the loop gain was kFeedback * drive/tanh(drive), 1.05 at the
    /// bottom of the knob and 4.64 at the top, beside a comment asserting it stayed below one.
    ///
    /// That 28 dB is at the product's DEFAULT tuning: 27.9 dB below its own peak, the largest single
    /// step 15.0 dB. The figure first written here, 26.4 dB between 90 % and 100 %, was measured at
    /// A4 = 442 Hz, where the cliff sits one step later. Same defect, same direction, one reference
    /// apart - which is the 14 dB above, arriving in a doc comment. A level is not a number, it is a
    /// number and its conditions, and what caught the difference was this check rendering at the
    /// script's own settings and printing what it got (EARTHQUAKE, 2026-09-20).
    const char* finding = nullptr;
};

/// What check 9 may say about one model: every automatable control moving at once, rendered under the
/// standard block plans (see the top of this file). Asked for by EARTHQUAKE on 2026-09-20, the day check 7
/// landed - its sweep sets each value and renders, so a control that is right at every settled value and
/// wrong while it moves passes it - and again by the DSP roadmap of 2026-10-03 (its E2), which found three
/// such defects host automation reaches: COLLISION's timing change stepping the gain curve, EARTHQUAKE's
/// VIOLENCE mix stepping every 32 frames, and the theremin's Source switch clicking.
///
/// It checks what a moving control does to block-partition independence and to finite output. Whether a move
/// CLICKS is the click part's question (`Clicks`): two of the three defects above are steps on an absolute grid,
/// the same under every plan, and pass the rest of the check.
///
/// Check 9's CLICK PART (the DSP roadmap's E2, designed with the DSP library on 2026-10-06 and reviewed by it), on
/// the measurement kit's levelgate.hpp and switchclick.hpp. Off unless a model turns it on: it renders every control
/// six times for half a second. An effect's inputs carry declared partials in place of conformance noise, which has
/// none; an instrument holds one note. Each control moves ALONE, so that a line names it:
///   * a continuous control ramps across its whole range over 200 ms, holds 50 ms and ramps back (points every 37
///     frames), against five renders that hold it at 0, 25, 50, 75 and 100 % of its range. The level gate measures the
///     images at P = the spec's control interval and P = 37 and fails a band only at S >= -60 dB re the partial that
///     made it, M >= -20 dB re what the render holds there anyway (DL-009's gate) and -100 dBFS or more: Keel's
///     smoothers advance once per tick by design and always leave something at fs / P, about -82 dB in EARTHQUAKE.
///     When both periods fail, a second pass with a 50 ms window names the one the staircase is on, if it can;
///   * a discrete control (Bool, Enum, Discrete) cycles through its values - eight at most - until it has switched six
///     times or more, holding each 150 ms and 61 frames so that the switches land at scattered phases, and each switch
///     is measured by its far excess: C against the carrier, M against the render's own content, A against how much
///     changed, A's threshold calibrated per rate and partial set on clean switches (complete in 5 ms or more, per
///     sample). The control is judged by its worst switch: a single instant switch passes about one time in a hundred,
///     where the two states' waveforms meet. A crossfade stepped once per tick is not clean and is named `stepped`.
/// POLICY: a SMOOTHED continuous control must pass - a staircase where its lane ramps is the class of EARTHQUAKE's
/// VIOLENCE mix and COLLISION's timing change. An UNSMOOTHED one steps at every host point by design (the reference
/// gain model's gain does): measured and reported, never failed. A SWITCH is reported, and failed only where the
/// script lists it in `clickFree` - which needs a per-sample crossfade, not one stepped per tick. Everything is
/// report-only until the model sets `gate`. At the script's rate only.
struct Clicks {
    bool run = false;
    /// Whether a failure fails the test, as MovingControls::gate is for the rest of check 9.
    bool gate = false;
    /// What an effect's inputs carry: these partials on every channel, each at `inputDbfs` peak with a phase of its
    /// own from the script's seed. Prime-ish frequencies keep their images and products apart.
    std::vector<double> inputHz{220.0, 997.0, 3163.0};
    double inputDbfs = -18.0;
    /// A saturator's or dynamics processor's operating point, in dBFS: every control is measured at this input level
    /// as well, since an artefact can sit in a region the -18 dBFS input never reaches. NaN: once, at inputDbfs.
    double operatingDbfs = std::numeric_limits<double>::quiet_NaN();
    /// The partials the output holds when they are not the input's - an instrument, a pitch shifter - declared, never
    /// found from the render. Empty: an effect's are its input's, an instrument's harmonics 1 to 8 of `noteKey`.
    std::vector<double> outputHz;
    std::int16_t noteKey = 57; ///< the note an instrument holds through every render (A3, 220 Hz at A4 = 440 Hz)
    double modulationHz = 0.0; ///< how far the output's partials legitimately move (a vibrato's depth): widens guards
    /// Discrete controls whose switch must not click, by id: failed where they do. The theremin's Source first.
    std::vector<params::Id> clickFree;
    /// Controls the click part leaves out, and why: a control that moves the partials themselves (a pitch, a shift)
    /// cannot be measured against fixed ones.
    std::vector<params::Id> skip;
    const char* skipWhy = nullptr;
};

struct MovingControls {
    /// Whether a failure fails the test. The framework's own models set it. A product's model is
    /// REPORT-ONLY until it does: the summary prints what failed, and which control moving alone shows
    /// it, so that the check lands without reddening anybody's gate and nobody reads silence as a pass.
    bool gate = false;
    /// Why this model's controls are not moved, when they are not. Printed instead of a result.
    const char* reasonOff = nullptr;
    /// A defect this model has measured and recorded, which the moving render fails on today: set aside
    /// and named rather than failing a gated model, back to a failure under `KEEL_TEST_FINDINGS=1`, and
    /// a failure of its own once the moving render passes, as Liveness::finding is.
    const char* finding = nullptr;
    /// The click part (above): off unless the model turns it on.
    Clicks clicks;
};

struct Script {
    struct Point {
        Frames frame;
        std::uint32_t param;
        float value;
    };
    /// The model's name in the summary and in failure messages; the spec's name when null.
    const char* name = nullptr;
    std::vector<Point> automation;      ///< frames relative to the start of the run
    std::vector<Frames> bypassToggles;  ///< frames at which the bypass parameter flips
    /// Note events (or any event the model reads), `frame` relative to the start of the run. Each is
    /// delivered in the block that holds its frame, at its offset there, in the order listed.
    std::vector<keel::events::Event> events;
    /// Control-side edits of the model's own state beyond its parameters, applied to the source
    /// instance of the state round trip before it saves; null for a model that keeps none.
    void (*editState)(processor::Instance& instance) = nullptr;
    /// Control-side edits of state that belongs to the SESSION and not to a preset - a clock that
    /// keeps running, a preference, a switch the player set for this session - applied as `editState`
    /// is; null for a model that keeps none. Only the model knows which of its keys these are, which
    /// is why no generic check existed without this declaration (`checkPresetKeepsSessionState`).
    /// The edit may not depend on preset state: the check applies it both before and after a preset
    /// load and expects the same instance either way.
    void (*editSessionState)(processor::Instance& instance) = nullptr;
    double sampleRate = 48000.0;
    Frames maxFrames = 512;
    /// How long a check's renders are. Check 7's swept renders take `Liveness::total` instead
    /// whenever that is non-zero, so a model that needs a late measuring window lengthens the sweep
    /// alone and leaves checks 2 to 6 rendering at this length. EARTHQUAKE had to discover that
    /// rather than read it (2026-09-20).
    Frames total = 2048;
    base::SamplePosition start = 0;
    std::uint64_t seed = 0x5EEDu; ///< the seeded random block plans
    Liveness liveness;            ///< check 7; a model declares a sweep or says why it has none
    MovingControls movingControls; ///< check 9; report-only unless the model gates it

    /// A partial the inputs carry in place of conformance noise.
    struct Tone {
        double hz = 0.0;
        double amplitude = 0.0; ///< peak
        double phase = 0.0;     ///< radians at absolute position 0
    };
    /// What every input bus carries on every channel: conformance noise (`testSignal`) when empty, else the sum of
    /// these at the absolute position. Check 9's click part sets it; its meters need partials, and noise has none.
    std::vector<Tone> tonalInput;

    /// A note on or off for `key` on port 0 and channel 0, with the host's note id when one is given.
    void noteOn(Frames frame, std::int16_t key, float velocity, std::int32_t id = keel::events::NoteId::kAny) {
        events.push_back(keel::events::Event::makeNoteOn(frame, noteOf(key, id), velocity));
    }
    void noteOff(Frames frame, std::int16_t key, float velocity = 0.5f, std::int32_t id = keel::events::NoteId::kAny) {
        events.push_back(keel::events::Event::makeNoteOff(frame, noteOf(key, id), velocity));
    }
    [[nodiscard]] static keel::events::NoteId noteOf(std::int16_t key, std::int32_t id) noexcept {
        keel::events::NoteId note;
        note.id = id;
        note.port = 0;
        note.channel = 0;
        note.key = key;
        return note;
    }
};

/// Deterministic test signal.
inline float testSignal(std::uint32_t channel, base::SamplePosition frame) noexcept {
    std::uint64_t x = static_cast<std::uint64_t>(frame) * 0x9E3779B97F4A7C15ULL + channel * 0xBF58476D1CE4E5B9ULL;
    x ^= x >> 31;
    return static_cast<float>(static_cast<double>(x & 0xFFFFFFu) / 16777215.0) - 0.5f;
}

/// The script's tonal input at absolute position `frame` (Script::tonalInput).
inline float tonalSample(const Script& script, base::SamplePosition frame) noexcept {
    const double t = static_cast<double>(frame) / script.sampleRate;
    double sum = 0.0;
    for (const Script::Tone& tone : script.tonalInput) {
        sum += tone.amplitude * std::sin(2.0 * std::numbers::pi * tone.hz * t + tone.phase);
    }
    return static_cast<float>(sum);
}

/// Written into every output buffer before a zero-frame call, which must leave it in place.
inline constexpr float kZeroFrameSentinel = -1234.5f;

/// A host around a fresh instance, configured for the script; null when configure fails. The input
/// event stream holds a host block's events (events::kBlockEventCapacity) or every event of the script,
/// whichever is more, so no block can drop one. `inPlace` makes it a host that shares buffers
/// (processor::testing::Host::setInPlace).
template <class Factory>
[[nodiscard]] std::unique_ptr<processor::testing::Host> makeHost(const base::NonRealtime& nrt, Factory&& factory,
                                                                 const Script& script, bool inPlace = false) {
    const auto capacity = static_cast<std::uint32_t>(script.events.size() < keel::events::kBlockEventCapacity
                                                         ? keel::events::kBlockEventCapacity
                                                         : script.events.size());
    auto host = std::make_unique<processor::testing::Host>(nrt, factory(), capacity);
    host->setInPlace(inPlace);
    if (!host->configure(script.sampleRate, script.maxFrames).ok()) {
        return nullptr;
    }
    return host;
}

/// One render of a script: every output bus in spec order, channel after channel, `frames` samples
/// each, and what the calls did.
struct ProcessorRender {
    Frames frames = 0;
    std::vector<std::uint32_t> channels; ///< per output bus
    std::vector<float> audio;            ///< bus after bus, channel after channel
    std::uint32_t calls = 0;
    std::uint32_t zeroFrameCalls = 0;
    std::uint32_t zeroFramePoints = 0;   ///< automation points and bypass toggles a zero-frame call delivered
    std::uint32_t zeroFrameWrites = 0;   ///< zero-frame calls after which an output buffer sample had changed
    std::uint32_t errors = 0;            ///< calls that returned ProcessStatus::Error
    std::uint64_t droppedEvents = 0;     ///< script events the input stream refused
    bool valid = false;                  ///< rendered: a configured host and a plan with frames
};

/// Storage for a render of `script` through `host` (Control: allocates).
[[nodiscard]] inline ProcessorRender prepareRender(processor::testing::Host& host, const Script& script) {
    ProcessorRender render;
    render.frames = script.total;
    const std::uint32_t buses = host.instance().spec().busCount(processor::BusDirection::Output);
    std::size_t samples = 0;
    for (std::uint32_t bus = 0; bus < buses; ++bus) {
        const std::uint32_t channels = host.output(bus).numChannels();
        render.channels.push_back(channels);
        samples += std::size_t{channels} * script.total;
    }
    render.audio.assign(samples, 0.0f);
    return render;
}

/// Renders the script through a configured host into `render` (prepared for that host), cycling the
/// plan's call sizes clamped to the frames left. Every input bus carries testSignal (channels
/// numbered on from the previous bus's) at the absolute position. Automation, bypass toggles and
/// events are delivered with the block that holds their frame. A zero-frame call is a host's flush, as
/// a VST3 host's zero-sample process is: it carries the automation points and bypass toggles due at its
/// own frame, and the block after it, which starts there, carries the rest; it carries no event. Every
/// output buffer holds kZeroFrameSentinel across it. Until 2026-10-06 a zero-frame call carried
/// nothing, so no render ever delivered a point the way a flush does (backlog row 116). The instance
/// publishes its parameter snapshot after every call, the zero-frame ones included (ADR-0007, amended
/// 2026-10-03), so the probe below covers the publication too. Allocates nothing, so it may run under a
/// realtime probe.
inline void renderInto(processor::testing::Host& host, const Script& script, const BlockPlan& plan,
                       ProcessorRender& render) noexcept {
    render.calls = 0;
    render.zeroFrameCalls = 0;
    render.zeroFramePoints = 0;
    render.zeroFrameWrites = 0;
    render.errors = 0;
    render.droppedEvents = 0;
    bool advances = false;
    for (const base::Frames size : plan.sizes) {
        advances = advances || size > 0;
    }
    render.valid = advances;
    if (!advances) {
        return;
    }
    processor::Instance& instance = host.instance();
    const std::uint32_t inputBuses = instance.spec().busCount(processor::BusDirection::Input);
    const auto outputBuses = static_cast<std::uint32_t>(render.channels.size());
    const std::uint32_t bypass = instance.bypassParameter();
    bool bypassed = false;
    // The frame whose points a zero-frame call delivered, which the block starting there must not deliver
    // again; none yet.
    Frames flushedAt = std::numeric_limits<Frames>::max();
    // Pushes the points and toggles due in [first, first + count), at their offsets from `first`, and
    // answers how many.
    const auto deliver = [&](Frames first, Frames count) noexcept {
        std::uint32_t delivered = 0;
        for (const Script::Point& point : script.automation) {
            if (point.frame >= first && point.frame - first < count && point.frame != flushedAt) {
                host.pushAutomation(point.frame - first, point.param, point.value);
                ++delivered;
            }
        }
        for (const Frames toggle : script.bypassToggles) {
            if (toggle >= first && toggle - first < count && toggle != flushedAt) {
                bypassed = !bypassed;
                host.pushAutomation(toggle - first, bypass, bypassed ? 1.0f : 0.0f);
                ++delivered;
            }
        }
        return delivered;
    };
    Frames cursor = 0;
    std::size_t index = 0;
    while (cursor < script.total) {
        Frames frames = plan.sizes[index++ % plan.sizes.size()];
        frames = frames < script.total - cursor ? frames : script.total - cursor;
        frames = frames < script.maxFrames ? frames : script.maxFrames;
        const base::SamplePosition position = script.start + static_cast<base::SamplePosition>(cursor);
        std::uint32_t signalChannel = 0;
        for (std::uint32_t bus = 0; bus < inputBuses; ++bus) {
            audio::View<float> in = host.input(bus);
            for (std::uint32_t c = 0; c < in.numChannels(); ++c, ++signalChannel) {
                for (Frames f = 0; f < frames; ++f) {
                    const base::SamplePosition at = position + static_cast<base::SamplePosition>(f);
                    in.at(c, f) = script.tonalInput.empty() ? testSignal(signalChannel, at) : tonalSample(script, at);
                }
            }
        }
        ++render.calls;
        if (frames == 0) {
            ++render.zeroFrameCalls;
            render.zeroFramePoints += deliver(cursor, 1); // nothing when a zero-frame call here already did
            flushedAt = cursor;
            for (std::uint32_t bus = 0; bus < outputBuses; ++bus) {
                audio::View<float> out = host.output(bus);
                for (std::uint32_t c = 0; c < out.numChannels(); ++c) {
                    for (Frames f = 0; f < out.numFrames(); ++f) {
                        out.at(c, f) = kZeroFrameSentinel;
                    }
                }
            }
            render.errors += host.process(0, position) == processor::ProcessStatus::Error ? 1u : 0u;
            bool wrote = false;
            for (std::uint32_t bus = 0; bus < outputBuses; ++bus) {
                const audio::View<float> out = host.output(bus);
                for (std::uint32_t c = 0; c < out.numChannels(); ++c) {
                    for (Frames f = 0; f < out.numFrames(); ++f) {
                        wrote = wrote || !sameBits(out.at(c, f), kZeroFrameSentinel);
                    }
                }
            }
            render.zeroFrameWrites += wrote ? 1u : 0u;
            continue;
        }
        static_cast<void>(deliver(cursor, frames));
        // The stream's own counter, not push()'s answer: a release admitted into a full stream drops an
        // earlier event and still answers yes (ADR-0006), and this is the "no event dropped" guard.
        const std::uint64_t droppedBefore = host.eventsIn().dropped();
        for (const keel::events::Event& event : script.events) {
            if (event.frame >= cursor && event.frame - cursor < frames) {
                keel::events::Event delivered = event;
                delivered.frame = event.frame - cursor;
                static_cast<void>(host.eventsIn().push(delivered));
            }
        }
        render.droppedEvents += host.eventsIn().dropped() - droppedBefore;
        render.errors += host.process(frames, position) == processor::ProcessStatus::Error ? 1u : 0u;
        std::size_t offset = 0;
        for (std::uint32_t bus = 0; bus < outputBuses; ++bus) {
            const audio::View<float> out = host.output(bus);
            for (std::uint32_t c = 0; c < render.channels[bus]; ++c) {
                for (Frames f = 0; f < frames; ++f) {
                    render.audio[offset + std::size_t{c} * script.total + cursor + f] = out.at(c, f);
                }
            }
            offset += std::size_t{render.channels[bus]} * script.total;
        }
        cursor += frames;
    }
}

/// The script rendered under `plan` by a fresh instance (invalid when configure failed).
template <class Factory>
[[nodiscard]] ProcessorRender renderScript(const base::NonRealtime& nrt, Factory&& factory, const Script& script,
                                           const BlockPlan& plan) {
    const std::unique_ptr<processor::testing::Host> host = makeHost(nrt, factory, script);
    if (host == nullptr) {
        return {};
    }
    ProcessorRender render = prepareRender(*host, script);
    renderInto(*host, script, plan, render);
    return render;
}

[[nodiscard]] inline std::string processorSampleText(float value) {
    return std::format("{} (0x{:08x})", value, std::bit_cast<std::uint32_t>(value));
}

/// Empty when `other` equals `reference` bit for bit on every output bus, else the first difference.
[[nodiscard]] inline std::string compareProcessorRenders(const ProcessorRender& reference, const ProcessorRender& other) {
    if (!reference.valid || !other.valid) {
        return "a render did not run: the instance failed to configure";
    }
    if (reference.channels != other.channels || reference.frames != other.frames) {
        return std::format("the renders' shapes differ: {} and {} output buses, {} and {} frames", reference.channels.size(),
                           other.channels.size(), reference.frames, other.frames);
    }
    const std::size_t at = firstDifferentBits(reference.audio, other.audio);
    std::size_t offset = 0;
    for (std::size_t bus = 0; bus < reference.channels.size() && at < reference.audio.size(); ++bus) {
        const std::size_t samples = std::size_t{reference.channels[bus]} * reference.frames;
        if (at < offset + samples) {
            const std::size_t local = at - offset;
            return std::format("output bus {} channel {} frame {}: {} against {}", bus, local / reference.frames,
                               local % reference.frames, processorSampleText(other.audio[at]),
                               processorSampleText(reference.audio[at]));
        }
        offset += samples;
    }
    return {};
}

inline void reportProcessorDifference(keel::testing::Context& ctx, const std::string& name, const char* check,
                                      const BlockPlan& plan, const std::string& difference, const char* file, int line) {
    if (difference.empty()) {
        ctx.pass();
    } else {
        ctx.fail(std::format("{}: {}, block plan '{}' {}: {}", name, check, plan.name, describeSizes(plan.sizes), difference),
                 file, line);
    }
}

/// A render's calls: no dropped event, no Error, no zero-frame call that wrote output.
inline void checkProcessorCalls(keel::testing::Context& ctx, const std::string& name, const char* check,
                                const BlockPlan& plan, const ProcessorRender& render, const char* file, int line) {
    if (render.droppedEvents == 0 && render.errors == 0 && render.zeroFrameWrites == 0) {
        ctx.pass();
    } else {
        ctx.fail(std::format("{}: {}, block plan '{}' {}: {} events dropped, {} of {} calls returned Error, {} of {} "
                             "zero-frame calls wrote output",
                             name, check, plan.name, describeSizes(plan.sizes), render.droppedEvents, render.errors,
                             render.calls, render.zeroFrameWrites, render.zeroFrameCalls),
                 file, line);
    }
}

/// What the renders held, so the summary shows the checks were not vacuous.
struct ProcessorEvidence {
    std::size_t plans = 0;
    std::vector<std::size_t> busSamples;
    std::vector<std::size_t> busNonZero;  ///< finite, non-zero samples of the single-frame render
    Frames framesBeforeBypass = 0;        ///< frames before the script first engages bypass
    std::size_t samplesBeforeBypass = 0;
    std::size_t nonZeroBeforeBypass = 0;
    std::uint32_t zeroFrameCalls = 0;     ///< over every plan
    std::uint32_t flushedPoints = 0;      ///< automation points and bypass toggles zero-frame calls delivered, over every plan
    std::uint32_t parameters = 0;         ///< the model's own (the framework bypass excluded)
    std::uint32_t movedParameters = 0;    ///< away from their defaults in the state round trip
    std::uint32_t optionalInputs = 0;     ///< optional input buses the model declares (ADR-0049)
    Frames nonFiniteFrames = 0;           ///< frames of NaN and infinity fed to them
    std::vector<double> livenessDb;       ///< the band level at each swept value of the control
    double bypassDb = kSilentDb;          ///< the same script bypassed, when that was measured
    std::string liveness = "UNGATED: this model declares no liveness sweep and no reason for none";
    std::string inPlace = "not run";      ///< check 8: what was shared, or why nothing could be
    std::string moving = "not run";       ///< check 9: what moved, and what it showed
    std::vector<std::string> clickLines;  ///< check 9's click part: a line per control
};

/// 1. The spec's layouts negotiate and configure.
template <class Factory>
void checkLayoutNegotiation(keel::testing::Context& ctx, const base::NonRealtime& nrt, Factory&& factory,
                            const Script& script, const std::string& name) {
    std::unique_ptr<processor::Instance> instance = factory();
    const processor::Spec& spec = instance->spec();
    KEEL_REQUIRE(processor::isValid(spec));
    std::vector<audio::ChannelLayout> proposal(spec.buses.size());
    std::vector<audio::ChannelLayout> counter(spec.buses.size());
    for (std::size_t i = 0; i < spec.buses.size(); ++i) {
        proposal[i] = spec.buses[i].defaultLayout();
    }
    KEEL_CHECK(processor::negotiate(spec, proposal, counter) == processor::Negotiation::Accepted);
    for (std::size_t i = 0; i < spec.buses.size(); ++i) {
        proposal[i] = audio::ChannelLayout::discrete(63);
    }
    const processor::Negotiation countered = processor::negotiate(spec, proposal, counter);
    KEEL_CHECK(countered != processor::Negotiation::Rejected);
    for (std::size_t i = 0; i < spec.buses.size(); ++i) {
        KEEL_CHECK(spec.buses[i].supports(counter[i]));
    }
    // Every layout the first bus supports configures.
    if (!spec.buses.empty()) {
        for (const audio::ChannelLayout& layout : spec.buses[0].supportedLayouts) {
            processor::testing::Host host(nrt, factory());
            const base::Status configured = host.configure(script.sampleRate, script.maxFrames, layout);
            if (configured.ok()) {
                ctx.pass();
            } else {
                KEEL_FAIL(std::format("{}: layouts: configure with a {}-channel layout of bus 0 failed: {}", name,
                                      layout.channelCount(), configured.error().message));
            }
        }
    }
}

/// 2. The script, a reset and the script again under the guard, allocating nothing.
template <class Factory>
void checkRealtimeSafety(keel::testing::Context& ctx, const base::NonRealtime& nrt, Factory&& factory,
                         const Script& script, const std::string& name) {
    const std::vector<BlockPlan> plans = standardBlockPlans(script.maxFrames, script.seed);
    const std::unique_ptr<processor::testing::Host> host = makeHost(nrt, factory, script);
    KEEL_REQUIRE(host != nullptr);
    ProcessorRender render = prepareRender(*host, script);
    std::uint64_t allocations = 0;
    const auto probe = [&]() noexcept {
        const std::uint64_t allocationsBefore = base::guard::allocationCount();
        renderInto(*host, script, plans[8], render); // seeded random sizes with zero-frame calls
        host->instance().reset();
        renderInto(*host, script, plans[1], render); // maximum blocks
        allocations = base::guard::allocationCount() - allocationsBefore;
    };
    KEEL_CHECK_REALTIME_SAFE(name.c_str(), probe);
    if (allocations == 0) {
        ctx.pass(); // always 0 outside Guarded builds
    } else {
        KEEL_FAIL(std::format("{}: realtime safety: {} allocations while processing and resetting", name, allocations));
    }
}

/// The automation points and bypass toggles the script plays: those before `total`.
[[nodiscard]] inline std::uint32_t pointsPlayed(const Script& script) noexcept {
    std::uint32_t played = 0;
    for (const Script::Point& point : script.automation) {
        played += point.frame < script.total ? 1u : 0u;
    }
    for (const Frames toggle : script.bypassToggles) {
        played += toggle < script.total ? 1u : 0u;
    }
    return played;
}

/// A host's flushes: a zero-frame call at every frame the script automates or toggles bypass at, so that
/// renderInto delivers every point through one, with blocks of at most maxFrames between them. No sizes
/// when the script plays no point.
[[nodiscard]] inline BlockPlan flushPlan(const Script& script) {
    std::vector<Frames> frames;
    for (const Script::Point& point : script.automation) {
        if (point.frame < script.total) {
            frames.push_back(point.frame);
        }
    }
    for (const Frames toggle : script.bypassToggles) {
        if (toggle < script.total) {
            frames.push_back(toggle);
        }
    }
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    BlockPlan plan{"a zero-frame call carrying every automated frame's points", {}};
    if (frames.empty()) {
        return plan;
    }
    const Frames top = script.maxFrames == 0 ? 1u : script.maxFrames;
    Frames cursor = 0;
    const auto blocksTo = [&](Frames to) {
        while (cursor < to) {
            const Frames size = to - cursor < top ? to - cursor : top;
            plan.sizes.push_back(size);
            cursor += size;
        }
    };
    for (const Frames frame : frames) {
        blocksTo(frame);
        plan.sizes.push_back(0);
    }
    blocksTo(script.total);
    return plan;
}

/// 3. Every standard block plan renders every output bus as single frames do, and so does a host that
/// flushes every automated frame's points with a zero-frame call before the block that starts there.
template <class Factory>
void checkPartitionIndependence(keel::testing::Context& ctx, const base::NonRealtime& nrt, Factory&& factory,
                                const Script& script, const std::string& name, ProcessorEvidence& evidence) {
    const std::vector<BlockPlan> plans = standardBlockPlans(script.maxFrames, script.seed);
    const ProcessorRender reference = renderScript(nrt, factory, script, plans[0]);
    KEEL_REQUIRE(reference.valid);
    checkProcessorCalls(ctx, name, "calls", plans[0], reference, __FILE__, __LINE__);
    evidence.plans = plans.size();
    evidence.framesBeforeBypass = script.total;
    for (const Frames toggle : script.bypassToggles) {
        evidence.framesBeforeBypass = toggle < evidence.framesBeforeBypass ? toggle : evidence.framesBeforeBypass;
    }
    std::size_t offset = 0;
    for (const std::uint32_t channels : reference.channels) {
        std::size_t nonZero = 0;
        for (std::uint32_t c = 0; c < channels; ++c) {
            for (Frames f = 0; f < reference.frames; ++f) {
                const float sample = reference.audio[offset + std::size_t{c} * reference.frames + f];
                const bool sounding = std::isfinite(sample) && sample != 0.0f;
                nonZero += sounding ? 1u : 0u;
                evidence.nonZeroBeforeBypass += (sounding && f < evidence.framesBeforeBypass) ? 1u : 0u;
            }
        }
        evidence.busSamples.push_back(std::size_t{channels} * reference.frames);
        evidence.busNonZero.push_back(nonZero);
        evidence.samplesBeforeBypass += std::size_t{channels} * evidence.framesBeforeBypass;
        offset += std::size_t{channels} * reference.frames;
    }
    if (evidence.nonZeroBeforeBypass > 0) {
        ctx.pass();
    } else {
        KEEL_FAIL(std::format("{}: the single-frame reference render is silent before the script first engages bypass "
                              "(frames [0, {}) of every output bus): every comparison would be vacuous",
                              name, evidence.framesBeforeBypass));
    }
    for (std::size_t p = 1; p < plans.size(); ++p) {
        const ProcessorRender other = renderScript(nrt, factory, script, plans[p]);
        evidence.zeroFrameCalls += other.zeroFrameCalls;
        evidence.flushedPoints += other.zeroFramePoints;
        checkProcessorCalls(ctx, name, "calls", plans[p], other, __FILE__, __LINE__);
        reportProcessorDifference(ctx, name, "block-partition independence", plans[p],
                                  compareProcessorRenders(reference, other), __FILE__, __LINE__);
    }
    // The flush (backlog row 116). A VST3 host delivers parameter changes in a zero-sample process, and
    // params::Pipeline::render with no frames is flush(): the points land at once and the block after it
    // starts from them, so the render must be the one a block carrying them gives. The standard plans'
    // zero-frame calls fall on an automated frame only by chance; this plan puts one on every such frame.
    const BlockPlan flushes = flushPlan(script);
    if (flushes.sizes.empty()) {
        return;
    }
    const ProcessorRender other = renderScript(nrt, factory, script, flushes);
    ++evidence.plans;
    evidence.zeroFrameCalls += other.zeroFrameCalls;
    evidence.flushedPoints += other.zeroFramePoints;
    checkProcessorCalls(ctx, name, "calls", flushes, other, __FILE__, __LINE__);
    if (other.zeroFramePoints == pointsPlayed(script)) {
        ctx.pass();
    } else {
        KEEL_FAIL(std::format("{}: block-partition independence, block plan '{}': {} of the script's {} automation points "
                              "and bypass toggles went through a zero-frame call",
                              name, flushes.name, other.zeroFramePoints, pointsPlayed(script)));
    }
    reportProcessorDifference(ctx, name, "block-partition independence", flushes, compareProcessorRenders(reference, other),
                              __FILE__, __LINE__);
}

/// 4. An instance dirtied with the script's events and other signal, then reset, renders what a fresh
/// one renders.
template <class Factory>
void checkResetDeterminism(keel::testing::Context& ctx, const base::NonRealtime& nrt, Factory&& factory,
                           const Script& script, const std::string& name) {
    const std::vector<BlockPlan> plans = standardBlockPlans(script.maxFrames, script.seed);
    const BlockPlan& plan = plans[7];
    const ProcessorRender reference = renderScript(nrt, factory, script, plan);
    const std::unique_ptr<processor::testing::Host> host = makeHost(nrt, factory, script);
    KEEL_REQUIRE(reference.valid && host != nullptr);
    Script dirty = script;
    dirty.automation.clear();
    dirty.bypassToggles.clear();
    dirty.start = script.start + 104729;
    dirty.total = script.total / 2 + 13; // ends with the script's later notes still held
    ProcessorRender scratch = prepareRender(*host, dirty);
    renderInto(*host, dirty, plans[3], scratch);
    host->instance().reset();
    ProcessorRender again = prepareRender(*host, script);
    renderInto(*host, script, plan, again);
    reportProcessorDifference(ctx, name, "reset determinism", plan, compareProcessorRenders(reference, again), __FILE__,
                              __LINE__);
}

/// 5. The script's values and state edits, saved and loaded into a fresh instance, give its parameters
/// and its output, in both contexts a host saves:
///  * a PROJECT brings back everything, session parameters and the bypass included;
///  * a PRESET brings back everything a preset carries, and leaves alone what it does not - the
///    parameters marked params::NotInPresets, and the bypass - which must keep the value the fresh
///    instance had. Those are then set equal on both instances, so the two renders compare only what
///    the preset carried.
/// Until 2026-09-28 this ran in the Preset context alone and demanded every parameter back, so a model
/// whose script moves a session parameter failed on it: Virtual Theremin, whose hands must move to make
/// any sound (their KEEL_AUDIT.md §5.1). It also never tested a project, the state a host saves with a
/// song.
template <class Factory>
void checkStateRoundTrip(keel::testing::Context& ctx, const base::NonRealtime& nrt, Factory&& factory,
                         const Script& script, const std::string& name, ProcessorEvidence& evidence) {
    const std::vector<BlockPlan> plans = standardBlockPlans(script.maxFrames, script.seed);
    bool counted = false;
    for (const processor::StateContext context : {processor::StateContext::Project, processor::StateContext::Preset}) {
        const bool preset = context == processor::StateContext::Preset;
        const std::string what = preset ? "state round trip (preset)" : "state round trip (project)";
        const std::unique_ptr<processor::testing::Host> source = makeHost(nrt, factory, script);
        const std::unique_ptr<processor::testing::Host> target = makeHost(nrt, factory, script);
        KEEL_REQUIRE(source != nullptr && target != nullptr);
        processor::Instance& saved = source->instance();
        processor::Instance& loaded = target->instance();
        for (const Script::Point& point : script.automation) {
            saved.values().set(point.param, point.value); // the last point of a parameter wins
        }
        if (script.editState != nullptr) {
            script.editState(saved);
        }
        const params::Table& table = saved.parameters();
        if (!counted) {
            counted = true;
            for (std::uint32_t i = 0; i < table.size(); ++i) {
                if (i != saved.bypassParameter()) {
                    ++evidence.parameters;
                    evidence.movedParameters += sameBits(saved.values().get(i), table.at(i).defaultPlain) ? 0u : 1u;
                }
            }
            if (evidence.parameters == 0 || evidence.movedParameters > 0) {
                ctx.pass();
            } else {
                KEEL_FAIL(std::format("{}: state round trip: none of {} parameters is away from its default after the "
                                      "script's automation, so the round trip proves nothing",
                                      name, evidence.parameters));
            }
        }
        std::vector<float> before(table.size());
        for (std::uint32_t i = 0; i < table.size(); ++i) {
            before[i] = loaded.values().get(i);
        }
        state::Tree tree;
        saved.save(tree, context);
        const base::Status status = loaded.load(tree, context);
        if (!status.ok()) {
            KEEL_FAIL(std::format("{}: {}: load failed: {}", name, what, status.error().message));
            return;
        }
        for (std::uint32_t i = 0; i < table.size(); ++i) {
            const bool session = preset && (table.at(i).flags & (params::NotInPresets | params::BypassParameter)) != 0;
            const float expected = session ? before[i] : saved.values().get(i);
            if (sameBits(loaded.values().get(i), expected)) {
                ctx.pass();
            } else if (session) {
                KEEL_FAIL(std::format("{}: {}: session parameter {} ('{}') was changed by the preset: {} before the load, "
                                      "{} after it",
                                      name, what, i, table.at(i).name, processorSampleText(before[i]),
                                      processorSampleText(loaded.values().get(i))));
            } else {
                KEEL_FAIL(std::format("{}: {}: parameter {} ('{}') loads as {}, saved as {}", name, what, i,
                                      table.at(i).name, processorSampleText(loaded.values().get(i)),
                                      processorSampleText(saved.values().get(i))));
            }
            if (session) {
                loaded.values().set(i, saved.values().get(i)); // the renders compare what the preset carried
            }
        }
        // Both render the script's events and signal; automation and bypass would overwrite what was loaded.
        Script plain = script;
        plain.automation.clear();
        plain.bypassToggles.clear();
        ProcessorRender fromSaved = prepareRender(*source, plain);
        ProcessorRender fromLoaded = prepareRender(*target, plain);
        renderInto(*source, plain, plans[1], fromSaved);
        renderInto(*target, plain, plans[1], fromLoaded);
        reportProcessorDifference(ctx, name, what.c_str(), plans[1], compareProcessorRenders(fromSaved, fromLoaded),
                                  __FILE__, __LINE__);
    }
}

/// Passes when two state trees are equal; otherwise fails naming the first line of their JSON that
/// differs, which names the key.
inline void reportTreeDifference(keel::testing::Context& ctx, const std::string& name, const char* what,
                                 const state::Tree& expected, const state::Tree& actual) {
    if (expected == actual) {
        ctx.pass();
        return;
    }
    const std::string a = state::json::encode(expected, true);
    const std::string b = state::json::encode(actual, true);
    std::size_t line = 1;
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < a.size() || j < b.size()) {
        const std::size_t aEnd = std::min(a.find('\n', i), a.size());
        const std::size_t bEnd = std::min(b.find('\n', j), b.size());
        const std::string_view lineA = std::string_view(a).substr(std::min(i, a.size()), aEnd - std::min(i, a.size()));
        const std::string_view lineB = std::string_view(b).substr(std::min(j, b.size()), bEnd - std::min(j, b.size()));
        if (lineA != lineB) {
            KEEL_FAIL(std::format("{}: session state: {}: the trees differ first at line {}: `{}` against `{}`", name,
                                  what, line, lineA, lineB));
            return;
        }
        i = aEnd + 1;
        j = bEnd + 1;
        ++line;
    }
    KEEL_FAIL(std::format("{}: session state: {}: the trees differ, though their JSON does not", name, what));
}

/// 5, continued: session state (Script::editSessionState). A preset must not carry it, and loading
/// one must leave it alone. Only the model knows which of its keys belong to the session, so it
/// declares them by editing them, and from there both checks are generic. Bad Memory, 2026-09-21
/// (their D-032): their model wrote a memory's clock, a keep-memory switch and a help preference
/// before it looked at the context, and read all three back in every context, so loading any factory
/// preset reset a live memory's clock to zero. Quietly, because a factory preset's model block held
/// none of those keys and `tree.get(key, fallback)` cannot tell an absent key from one holding the
/// fallback. `Instance::load` guards its own editor state, which made the area look handled; a model
/// that takes the context and ignores it leaks straight through. Models that declare nothing skip it.
template <class Factory>
void checkPresetKeepsSessionState(keel::testing::Context& ctx, const base::NonRealtime& nrt, Factory&& factory,
                                  const Script& script, const std::string& name) {
    if (script.editSessionState == nullptr) {
        return;
    }
    // An instance with the script's values and state edits, and its session edited if asked.
    auto prepared = [&](bool session) {
        std::unique_ptr<processor::testing::Host> host = makeHost(nrt, factory, script);
        if (host != nullptr) {
            processor::Instance& instance = host->instance();
            for (const Script::Point& point : script.automation) {
                instance.values().set(point.param, point.value); // the last point of a parameter wins
            }
            if (script.editState != nullptr) {
                script.editState(instance);
            }
            if (session) {
                script.editSessionState(instance);
            }
        }
        return host;
    };
    // A preset carries no session state: two instances that differ only in it save the same preset.
    const std::unique_ptr<processor::testing::Host> without = prepared(false);
    const std::unique_ptr<processor::testing::Host> with = prepared(true);
    KEEL_REQUIRE(without != nullptr && with != nullptr);
    state::Tree preset;
    state::Tree presetWithSession;
    without->instance().save(preset, processor::StateContext::Preset);
    with->instance().save(presetWithSession, processor::StateContext::Preset);
    reportTreeDifference(ctx, name, "a preset carries session state (saved without the session edit, then with it)",
                         preset, presetWithSession);
    // A preset load leaves session state alone: the session edited and then the preset loaded is the
    // same instance as the preset loaded and then the session edited. The preset is the one saved
    // without the session, as a factory preset is.
    const std::unique_ptr<processor::testing::Host> editedFirst = makeHost(nrt, factory, script);
    const std::unique_ptr<processor::testing::Host> loadedFirst = makeHost(nrt, factory, script);
    KEEL_REQUIRE(editedFirst != nullptr && loadedFirst != nullptr);
    script.editSessionState(editedFirst->instance());
    const base::Status editedLoad = editedFirst->instance().load(preset, processor::StateContext::Preset);
    const base::Status firstLoad = loadedFirst->instance().load(preset, processor::StateContext::Preset);
    if (!editedLoad.ok() || !firstLoad.ok()) {
        KEEL_FAIL(std::format("{}: session state: the preset did not load: {}", name,
                              !editedLoad.ok() ? editedLoad.error().message : firstLoad.error().message));
        return;
    }
    script.editSessionState(loadedFirst->instance());
    state::Tree projectEditedFirst;
    state::Tree projectLoadedFirst;
    editedFirst->instance().save(projectEditedFirst, processor::StateContext::Project);
    loadedFirst->instance().save(projectLoadedFirst, processor::StateContext::Project);
    reportTreeDifference(ctx, name,
                         "a preset load changed session state (the project with the session edited before the load, "
                         "then after it)",
                         projectLoadedFirst, projectEditedFirst);
    // And the output, for session state a project does not save: the script's events and signal.
    const std::vector<BlockPlan> plans = standardBlockPlans(script.maxFrames, script.seed);
    Script plain = script;
    plain.automation.clear();
    plain.bypassToggles.clear();
    ProcessorRender fromEditedFirst = prepareRender(*editedFirst, plain);
    ProcessorRender fromLoadedFirst = prepareRender(*loadedFirst, plain);
    renderInto(*editedFirst, plain, plans[1], fromEditedFirst);
    renderInto(*loadedFirst, plain, plans[1], fromLoadedFirst);
    reportProcessorDifference(ctx, name, "session state through a preset load", plans[1],
                              compareProcessorRenders(fromLoadedFirst, fromEditedFirst), __FILE__, __LINE__);
}

/// 6. Optional inputs (ADR-0049): with every optional input deactivated the model still renders, and
/// renders the same under two block plans; and non-finite samples on an optional input leave no state
/// a reset does not clear. Models without an optional input skip this check.
template <class Factory>
void checkOptionalInputs(keel::testing::Context& ctx, const base::NonRealtime& nrt, Factory&& factory,
                         const Script& script, const std::string& name, ProcessorEvidence& evidence) {
    const processor::Spec& spec = factory()->spec();
    std::vector<std::size_t> optional;      // spec indices
    std::vector<std::uint32_t> ordinals;    // their place among the input buses
    std::uint32_t ordinal = 0;
    for (std::size_t i = 0; i < spec.buses.size(); ++i) {
        if (spec.buses[i].direction != processor::BusDirection::Input) {
            continue;
        }
        if (spec.buses[i].optional) {
            optional.push_back(i);
            ordinals.push_back(ordinal);
        }
        ++ordinal;
    }
    evidence.optionalInputs = static_cast<std::uint32_t>(optional.size());
    if (optional.empty()) {
        return;
    }
    const std::vector<BlockPlan> plans = standardBlockPlans(script.maxFrames, script.seed);
    const auto capacity = static_cast<std::uint32_t>(script.events.size() < 256 ? 256 : script.events.size());
    const auto deactivated = [&](const BlockPlan& plan) {
        auto host = std::make_unique<processor::testing::Host>(nrt, factory(), capacity);
        for (const std::size_t bus : optional) {
            host->setBusActive(bus, false);
        }
        ProcessorRender render;
        if (!host->configure(script.sampleRate, script.maxFrames).ok()) {
            return render;
        }
        render = prepareRender(*host, script);
        renderInto(*host, script, plan, render); // the host keeps feeding the bus it deactivated
        return render;
    };
    const ProcessorRender silentReference = deactivated(plans[0]);
    if (!silentReference.valid) {
        KEEL_FAIL(std::format("{}: optional inputs: the instance did not configure with its optional inputs "
                              "deactivated",
                              name));
        return;
    }
    checkProcessorCalls(ctx, name, "calls with an optional input deactivated", plans[0], silentReference, __FILE__,
                        __LINE__);
    reportProcessorDifference(ctx, name, "block-partition independence with an optional input deactivated", plans[7],
                              compareProcessorRenders(silentReference, deactivated(plans[7])), __FILE__, __LINE__);

    // Non-finite samples on an optional input, then a reset: what a fresh instance renders (rule 7).
    const ProcessorRender reference = renderScript(nrt, factory, script, plans[7]);
    const std::unique_ptr<processor::testing::Host> host = makeHost(nrt, factory, script);
    KEEL_REQUIRE(reference.valid && host != nullptr);
    const Frames poisoned = script.maxFrames < script.total ? script.maxFrames : script.total;
    for (int round = 0; round < 2; ++round) {
        for (std::uint32_t bus = 0; bus < host->inputBusCount(); ++bus) {
            audio::View<float> in = host->input(bus);
            for (std::uint32_t c = 0; c < in.numChannels(); ++c) {
                for (Frames f = 0; f < poisoned; ++f) {
                    in.at(c, f) = testSignal(c, f);
                }
            }
        }
        for (const std::uint32_t bus : ordinals) {
            audio::View<float> in = host->input(bus);
            for (std::uint32_t c = 0; c < in.numChannels(); ++c) {
                for (Frames f = 0; f < poisoned; ++f) {
                    in.at(c, f) = f % 2 == 0 ? std::numeric_limits<float>::quiet_NaN()
                                             : std::numeric_limits<float>::infinity();
                }
            }
        }
        static_cast<void>(host->process(poisoned, static_cast<base::SamplePosition>(round) * poisoned));
    }
    evidence.nonFiniteFrames = poisoned * 2;
    host->instance().reset();
    ProcessorRender again = prepareRender(*host, script);
    renderInto(*host, script, plans[7], again);
    reportProcessorDifference(ctx, name, "recovery from non-finite samples on an optional input", plans[7],
                              compareProcessorRenders(reference, again), __FILE__, __LINE__);
}

/// The level of one output bus of `render` inside the band, its channels summed in power.
[[nodiscard]] inline double busBandLevelDb(const ProcessorRender& render, std::size_t bus, double sampleRate,
                                           const Liveness& liveness) {
    if (!render.valid || bus >= render.channels.size()) {
        return kSilentDb;
    }
    std::size_t offset = 0;
    for (std::size_t b = 0; b < bus; ++b) {
        offset += std::size_t{render.channels[b]} * render.frames;
    }
    double power = 0.0;
    for (std::uint32_t c = 0; c < render.channels[bus]; ++c) {
        const std::span<const float> channel(render.audio.data() + offset + std::size_t{c} * render.frames, render.frames);
        const double db = bandLevelDb(channel, sampleRate, liveness.lowHz, liveness.highHz);
        power += db <= kSilentDb ? 0.0 : std::pow(10.0, db / 10.0);
    }
    return power > 0.0 ? 10.0 * std::log10(power) : kSilentDb;
}

/// Every swept value with the level it produced: "0.25 -> -20.5 dB, 0.5 -> -14.5 dB, ...". Printed
/// in every liveness failure, because a verdict is something to believe and a row of numbers is
/// something to look at - and because which numbers are equal to which is what tells the causes of
/// a flat sweep apart (EARTHQUAKE, 2026-09-20).
[[nodiscard]] inline std::string sweepText(const Liveness& declared, const std::vector<double>& levels) {
    std::string text;
    for (std::size_t i = 0; i < levels.size() && i < declared.sweepPlain.size(); ++i) {
        text += std::format("{}{} -> {:.1f} dB", i == 0 ? "" : ", ", declared.sweepPlain[i], levels[i]);
    }
    return text;
}

/// Whether the environment asks for findings to be real failures (docs/TESTING.md).
[[nodiscard]] inline bool findingsAreFailures() {
    const char* value = std::getenv("KEEL_TEST_FINDINGS");
    return value != nullptr && value[0] == '1';
}

/// 7. Liveness: the model still does the thing it is for, as a relation between renders.
///
/// The sweep: the declared control set at frame 0 to each of its declared values in turn, each
/// rendered whole, and the band level taken from the tail of the render so that a smoothed
/// parameter has arrived. Two things are asked of the result. That it does not FALL as the control
/// rises, by more than the model's declared tolerance - a shape, and the one that catches an effect
/// which subtracts more the harder it is driven. And, when the model declares a number for it, that
/// no swept point sits further below the same script bypassed than that number allows.
///
/// Block plan: maximum blocks. Check 3 has already established that every plan renders the same
/// samples, so this one may take the fastest.
template <class Factory>
void checkLiveness(keel::testing::Context& ctx, const base::NonRealtime& nrt, Factory&& factory, const Script& script,
                   const std::string& name, ProcessorEvidence& evidence) {
    const Liveness& declared = script.liveness;
    if (declared.control == kNoControl || declared.sweepPlain.size() < 2) {
        // No check runs, so none is recorded as passing. What the summary says depends only on
        // whether the model gave a reason.
        evidence.liveness = declared.reasonOff != nullptr
                                ? std::format("no sweep, declared: {}", declared.reasonOff)
                                : std::string("UNGATED: this model declares no liveness sweep and no reason for none");
        return;
    }
    const std::vector<BlockPlan> plans = standardBlockPlans(script.maxFrames, script.seed);
    const BlockPlan& plan = plans[1];
    const std::unique_ptr<processor::Instance> probe = factory();
    if (declared.control >= probe->parameters().size()) {
        KEEL_FAIL(std::format("{}: liveness: the declared control {} is not a parameter of this model ({} of them)",
                              name, declared.control, probe->parameters().size()));
        return;
    }
    // The control by its name, not its ordinal: at the moment somebody reads one of these failures
    // they have an index and a parameter table in another file, and that lookup stands between the
    // fault and the diagnosis (EARTHQUAKE, reading the messages as the author they are for).
    const params::Spec& spec = probe->parameters().at(declared.control);
    const std::string unit = std::string(spec.unit).empty() ? std::string() : std::format(" {}", spec.unit);
    const auto controlText = [&](float value) { return std::format("{}{}", value, unit); };
    // A sweep that turns round means nothing in either reading, so it is refused before it is run.
    const bool up = declared.sweepPlain.back() > declared.sweepPlain.front();
    for (std::size_t i = 1; i < declared.sweepPlain.size(); ++i) {
        if (up ? !(declared.sweepPlain[i] > declared.sweepPlain[i - 1]) : !(declared.sweepPlain[i] < declared.sweepPlain[i - 1])) {
            KEEL_FAIL(std::format("{}: liveness: the sweep of '{}' changes direction in plain value at {} -> {}: order "
                                  "it by increasing EFFECT, which for an inverse control (a protect frequency, a "
                                  "high-pass cutoff, a Damping, a Clean, a Dry) means largest plain value first",
                                  name, spec.name, controlText(declared.sweepPlain[i - 1]), controlText(declared.sweepPlain[i])));
            return;
        }
    }
    // The same script for every render, with this control's own automation and every bypass toggle
    // taken out, so that what differs between two of them is the control and nothing else.
    Script base = script;
    base.total = declared.total > 0 ? declared.total : script.total;
    base.bypassToggles.clear();
    base.automation.clear();
    for (const Script::Point& point : script.automation) {
        if (point.param != declared.control) {
            base.automation.push_back(point);
        }
    }
    // Every comparison's verdict is collected rather than reported as it happens, because what is
    // done with a failure depends on whether the model has declared a finding: a red gate, a
    // set-aside that prints, or - when a finding is declared and nothing fails - a failure of its
    // own, because a set-aside that cannot notice its own repair is what this check exists against.
    std::vector<std::string> failures;
    std::size_t comparisons = 0;
    const auto verdict = [&](bool ok, std::string message) {
        ++comparisons;
        if (!ok) {
            failures.push_back(std::move(message));
        }
    };
    evidence.livenessDb.clear();
    double previous = kSilentDb;
    for (std::size_t i = 0; i < declared.sweepPlain.size(); ++i) {
        Script swept = base;
        swept.automation.push_back(Script::Point{0, declared.control, declared.sweepPlain[i]});
        const ProcessorRender render = renderScript(nrt, factory, swept, plan);
        KEEL_REQUIRE(render.valid);
        const double level = busBandLevelDb(render, 0, script.sampleRate, declared);
        evidence.livenessDb.push_back(level);
        if (i > 0) {
            verdict(level >= previous - declared.maxFallDb,
                    std::format("{}: liveness: the level in {:.0f}-{:.0f} Hz FELL {:.1f} dB as '{}' went from {} to "
                                "{} ({:.1f} dB to {:.1f} dB), past the {:.1f} dB this model allows: more of the "
                                "effect is producing less of it.",
                                name, declared.lowHz, declared.highHz, previous - level, spec.name,
                                controlText(declared.sweepPlain[i - 1]), controlText(declared.sweepPlain[i]), previous,
                                level, declared.maxFallDb));
        }
        previous = level;
    }
    // A sweep that changes nothing tests nothing, and it does so by passing. Five levels are
    // printed rather than one delta because they tell the three causes apart: all nearly equal is a
    // window that closed before the character arrived, all equal AND equal to bypass is a band that
    // holds the part this control does not move, all exactly equal is a control that does nothing.
    const double rise = evidence.livenessDb.back() - evidence.livenessDb.front();
    const std::size_t window = bandWindowFrames(base.total);
    const double windowStartMs = 1000.0 * static_cast<double>(base.total - window) / script.sampleRate;
    const double windowEndMs = 1000.0 * static_cast<double>(base.total) / script.sampleRate;
    // The window goes in the verdict rather than in cause (2): it is what says whether to believe
    // the levels at all, and a reader wants it before them, not after. Its POSITION as well as its
    // length, because cause (2) is about position and "(85 ms)" reads like one (EARTHQUAKE, who
    // spent a minute deciding whether their window had failed to move).
    verdict(rise >= declared.minRiseDb,
            std::format("{}: liveness: '{}' went from {} to {} and the level in {:.0f}-{:.0f} Hz, measured over the "
                        "last {} frames ({:.0f} to {:.0f} ms), changed by only {:.1f} dB - under the {:.1f} dB this "
                        "model declares. Three things cause this. (1) The band may hold the part this "
                        "control does not move: a level-compensated stage - a saturator whose ceiling is fixed by "
                        "construction - reshapes the waveform without changing the level where the fundamental sits, "
                        "so declare the band where the added content lands. (2) The window may close before this "
                        "control's character arrives, and a growl that starts a quarter of a second after the note is "
                        "not in the last 43 ms - give `liveness.total` a length of its own. (3) Or this is not the "
                        "control the effect's strength rides on.",
                        name, spec.name, controlText(declared.sweepPlain.front()),
                        controlText(declared.sweepPlain.back()), declared.lowHz, declared.highHz, window, windowStartMs,
                        windowEndMs, rise, declared.minRiseDb));
    std::string summary = std::format("swept '{}' over {} values in {:.0f}-{:.0f} Hz across the last {} frames "
                                      "({:.0f} to {:.0f} ms): {}",
                                      spec.name, declared.sweepPlain.size(), declared.lowHz, declared.highHz, window,
                                      windowStartMs, windowEndMs, sweepText(declared, evidence.livenessDb));
    if (std::isnan(declared.belowBypassDb)) {
        summary += ", no floor against bypass declared";
    } else if (probe->spec().busCount(processor::BusDirection::Input) == 0) {
        // Bypassing an instrument leaves silence, and "louder than silence" is the check this
        // template already had and that could not fail. Say so rather than pass on it.
        summary += ", floor against bypass NOT APPLICABLE (no input bus to be bypassed to)";
    } else {
        Script bypassed = base;
        bypassed.automation.push_back(Script::Point{0, declared.control, declared.sweepPlain.back()});
        bypassed.bypassToggles.push_back(Frames{0});
        const ProcessorRender dry = renderScript(nrt, factory, bypassed, plan);
        KEEL_REQUIRE(dry.valid);
        evidence.bypassDb = busBandLevelDb(dry, 0, script.sampleRate, declared);
        if (evidence.bypassDb <= kSilentDb) {
            summary += ", floor against bypass NOT APPLICABLE (the bypassed render is silent in the band)";
        } else {
            const double engaged = evidence.livenessDb.back();
            verdict(engaged >= evidence.bypassDb - declared.belowBypassDb,
                    std::format("{}: liveness: with '{}' at {} - the top of its sweep - the level in {:.0f}-{:.0f} Hz "
                                "is {:.1f} dB, which is {:.1f} dB BELOW the same script bypassed ({:.1f} dB) and past "
                                "the {:.1f} dB this model allows: the effect fully engaged is quieter than not having "
                                "it.",
                                name, spec.name, controlText(declared.sweepPlain.back()), declared.lowHz,
                                declared.highHz, engaged, evidence.bypassDb - engaged, evidence.bypassDb,
                                declared.belowBypassDb));
            summary += std::format(", bypassed {:.1f} dB, floor {:.1f} dB", evidence.bypassDb, declared.belowBypassDb);
        }
    }

    // What the verdicts mean depends on whether this model has declared a finding.
    // The sweep's levels are appended here rather than inside each message, because a message built
    // inside the loop can only name the levels measured so far - which is how the first version of
    // this printed "the whole sweep" and showed two of five.
    const std::string levels = std::format(" The sweep: {}", sweepText(declared, evidence.livenessDb));
    const auto failAll = [&]() {
        for (const std::string& failure : failures) {
            ctx.fail(failure + levels, __FILE__, __LINE__);
        }
    };
    const auto passRest = [&]() {
        for (std::size_t i = failures.size(); i < comparisons; ++i) {
            ctx.pass();
        }
    };
    if (declared.finding == nullptr) {
        failAll();
        passRest();
        evidence.liveness = summary;
        return;
    }
    if (failures.empty()) {
        // A set-aside that cannot notice its own repair is what this whole check exists against.
        // The wording is EARTHQUAKE's and it is load-bearing: what has been shown is that this
        // SWEEP does not reproduce the finding, and for a defect whose edge moves 14 dB under a
        // 0.45 % change in pitch that is a much weaker statement than "fixed".
        KEEL_FAIL(std::format("{}: liveness: the declared sweep NO LONGER REPRODUCES the finding '{}' - every check "
                              "passes. That is not the same as the defect being fixed: a sharp-edged one moves rather "
                              "than going away, so confirm it against the conditions the finding names before you "
                              "believe it, and then delete the finding so the gate is real again. The sweep: {}",
                              name, declared.finding, sweepText(declared, evidence.livenessDb)));
        evidence.liveness = summary + std::format(", finding '{}' NO LONGER REPRODUCED by this sweep", declared.finding);
        return;
    }
    if (findingsAreFailures()) {
        failAll();
        passRest();
        evidence.liveness = summary + std::format(", finding '{}', failing because KEEL_TEST_FINDINGS=1", declared.finding);
        return;
    }
    // Nothing is recorded as passing and nothing reddens: the model has looked, and says so.
    evidence.liveness =
        summary + std::format(", {} of {} checks FAIL, set aside on finding '{}' (KEEL_TEST_FINDINGS=1 to fail on it); "
                              "first: {}",
                              failures.size(), comparisons, declared.finding, failures.front());
    static_cast<void>(levels); // the summary already carries every level
}

/// 8. A host that shares buffers renders what separate buffers render (see the top of this file).
/// Until 2026-10-05 nothing here rendered in place, and in place the framework bypass replayed the
/// model's own output: COLLISION measured bypass changing nothing, and Beef Up Down Low the effect
/// kept and one latency late (2026-10-04). Every check above passed for both.
template <class Factory>
void checkInPlace(keel::testing::Context& ctx, const base::NonRealtime& nrt, Factory&& factory, const Script& script,
                  const std::string& name, ProcessorEvidence& evidence) {
    const std::vector<BlockPlan> plans = standardBlockPlans(script.maxFrames, script.seed);
    const BlockPlan& plan = plans[8]; // seeded random sizes with zero-frame calls
    const std::unique_ptr<processor::testing::Host> shared = makeHost(nrt, factory, script, true);
    KEEL_REQUIRE(shared != nullptr);
    if (shared->sharedOutputs() == 0) {
        evidence.inPlace = "NOT APPLICABLE (no output bus as wide as an input it could share)";
        return;
    }
    const ProcessorRender reference = renderScript(nrt, factory, script, plan);
    KEEL_REQUIRE(reference.valid);
    ProcessorRender render = prepareRender(*shared, script);
    std::uint64_t allocations = 0;
    const auto probe = [&]() noexcept {
        const std::uint64_t allocationsBefore = base::guard::allocationCount();
        renderInto(*shared, script, plan, render);
        allocations = base::guard::allocationCount() - allocationsBefore;
    };
    KEEL_CHECK_REALTIME_SAFE(name.c_str(), probe);
    if (allocations == 0) {
        ctx.pass(); // always 0 outside Guarded builds
    } else {
        KEEL_FAIL(std::format("{}: in place: {} allocations while processing", name, allocations));
    }
    checkProcessorCalls(ctx, name, "in place", plan, render, __FILE__, __LINE__);
    reportProcessorDifference(ctx, name, "in place against separate buffers", plan,
                              compareProcessorRenders(reference, render), __FILE__, __LINE__);
    const bool takes = shared->instance().spec().has(processor::CapabilityInPlace);
    evidence.inPlace = std::format("{} of {} output bus(es) sharing an input's buffer, {}", shared->sharedOutputs(),
                                   shared->outputBusCount(),
                                   takes ? "the model working on them itself (CapabilityInPlace)"
                                         : "the instance keeping the model's inputs separate");
}

/// Check 9's trajectory for parameter `index`, normalized, at `frame` of a render `total` frames long: a
/// ramp across the whole range in the first third, a hold at the top, then two cycles in the second half
/// with a phase of the parameter's own, which also steps it at half way to a value of its own.
[[nodiscard]] inline float movingNormalized(std::uint32_t index, Frames frame, Frames total) noexcept {
    const double t = static_cast<double>(frame);
    const double third = static_cast<double>(total) / 3.0;
    const double half = static_cast<double>(total) / 2.0;
    if (t < third) {
        return static_cast<float>(t / third);
    }
    if (t < half) {
        return 1.0f;
    }
    const double phase = 4.0 * std::numbers::pi * (t - half) / half + 0.7 * static_cast<double>(index);
    return static_cast<float>(0.5 + 0.5 * std::sin(phase));
}

/// Every parameter check 9 moves.
inline constexpr std::uint32_t kAllMovingControls = 0xFFFFFFFFu;

/// The script check 9 renders: the script's events, its own automation and bypass toggles taken out, and
/// the automatable parameters - the bypass and the capacity-like (`RequiresReprepare`) aside - moving along
/// movingNormalized(), mapped to plain values through each one's own mapping, every `stride` frames.
/// `only` keeps one parameter's points, or all of them. `moved` and `stride` say what was made.
[[nodiscard]] inline Script movingScript(const Script& script, const params::Table& table, std::uint32_t only,
                                         std::uint32_t& moved, Frames& stride) {
    Script moving = script;
    moving.automation.clear();
    moving.bypassToggles.clear();
    std::vector<std::uint32_t> controls;
    for (std::uint32_t i = 0; i < table.size(); ++i) {
        const params::Spec& spec = table.at(i);
        const bool automatable = (spec.flags & params::Automatable) != 0u;
        const bool aside = (spec.flags & (params::BypassParameter | params::RequiresReprepare)) != 0u;
        if (automatable && !aside && (only == kAllMovingControls || only == i)) {
            controls.push_back(i);
        }
    }
    moved = static_cast<std::uint32_t>(controls.size());
    // At least every 37 frames, so points land inside the plans' blocks; wider when there are many controls,
    // so that a maximum block carries at most 900 points. The instance's inbox takes 1024 a block and drops
    // the rest, and a drop would differ between plans for a reason that is not the model's.
    const std::uint64_t controlsInAll = std::uint64_t{moved == 0 ? 1u : moved};
    const std::uint64_t widest = (controlsInAll * script.maxFrames + 899u) / 900u;
    stride = static_cast<Frames>(widest > 37u ? (widest | 1u) : 37u);
    // Ordered by frame, each parameter's points staying in order: renderInto delivers a block's points in
    // the order listed, and the inbox chains each parameter's in the order they arrive.
    for (Frames f = 0; f < script.total; f += stride) {
        for (const std::uint32_t i : controls) {
            moving.automation.push_back(Script::Point{f, i, table.at(i).mapping.toPlain(movingNormalized(i, f, script.total))});
        }
    }
    return moving;
}

// ---- Check 9's click part (the DSP roadmap's E2; see `Clicks`) ---------------------------------------------------

/// Where check 9's click ramp holds its control, normalized, at `frame`: 0 for `lead` frames, up to 1 over `ramp`,
/// 1 for `hold`, back to 0 over `ramp`, then 0.
[[nodiscard]] inline double clickRamp(Frames frame, Frames lead, Frames ramp, Frames hold) noexcept {
    const double f = static_cast<double>(frame);
    const double a = static_cast<double>(lead);
    const double r = static_cast<double>(ramp);
    const double h = static_cast<double>(hold);
    if (f < a) {
        return 0.0;
    }
    if (f < a + r) {
        return (f - a) / r;
    }
    if (f < a + r + h) {
        return 1.0;
    }
    if (f < a + r + h + r) {
        return 1.0 - (f - a - r - h) / r;
    }
    return 0.0;
}

/// One render of the click part: `script` with parameter `param` set to `initialPlain` before the instance
/// configures - so that the pipeline starts there rather than gliding from the default - in maximum blocks. Invalid
/// when configure fails. `latency` receives the configured instance's.
template <class Factory>
[[nodiscard]] ProcessorRender renderClickScript(const base::NonRealtime& nrt, Factory&& factory, const Script& script,
                                                std::uint32_t param, float initialPlain, Frames& latency) {
    const auto capacity = static_cast<std::uint32_t>(script.events.size() < 256 ? 256 : script.events.size());
    auto host = std::make_unique<processor::testing::Host>(nrt, factory(), capacity);
    host->instance().values().set(param, initialPlain);
    if (!host->configure(script.sampleRate, script.maxFrames).ok()) {
        return {};
    }
    latency = host->instance().latency();
    ProcessorRender render = prepareRender(*host, script);
    const BlockPlan maximum{"maximum blocks", {script.maxFrames}};
    renderInto(*host, script, maximum, render);
    return render;
}

/// A's threshold for the click part (switchclick.hpp's calibratedSwitchThresholdDb), calibrated once per process for
/// each rate, tick and partial set: 384 synthetic switches, seconds in a Guarded build, which every model and test
/// asking for the same set would otherwise pay again. The test harness runs one test at a time, hence no lock.
[[nodiscard]] inline double clickThresholdDb(const std::vector<double>& partialHz,
                                             const keel::testing::measure::SwitchOptions& options) {
    struct Entry {
        double rate = 0.0;
        double period = 0.0;
        std::vector<double> hz;
        double threshold = 0.0;
    };
    static std::vector<Entry> cache;
    for (const Entry& entry : cache) {
        if (entry.rate == options.sampleRate && entry.period == options.periodFrames && entry.hz == partialHz) {
            return entry.threshold;
        }
    }
    const double threshold = keel::testing::measure::calibratedSwitchThresholdDb(partialHz, options);
    cache.push_back({options.sampleRate, options.periodFrames, partialHz, threshold});
    return threshold;
}

/// The mean of a render's first output bus's channels: what the click part's meters read (DL-009 reads (L + R) / 2).
[[nodiscard]] inline std::vector<float> clickMid(const ProcessorRender& render) {
    std::vector<float> mid(render.valid && !render.channels.empty() ? render.frames : 0, 0.0f);
    if (mid.empty() || render.channels[0] == 0) {
        return {};
    }
    const std::uint32_t channels = render.channels[0];
    for (std::size_t f = 0; f < mid.size(); ++f) {
        double sum = 0.0;
        for (std::uint32_t c = 0; c < channels; ++c) {
            sum += static_cast<double>(render.audio[std::size_t{c} * render.frames + f]);
        }
        mid[f] = static_cast<float>(sum / static_cast<double>(channels));
    }
    return mid;
}

/// Check 9's click part (`Clicks`): each control moving alone. Returns the summary for check 9's line and adds a line
/// per control to `lines`; a failure is recorded only where the policy counts it and the model gates the part.
template <class Factory>
[[nodiscard]] std::string checkMovingClicks(keel::testing::Context& ctx, const base::NonRealtime& nrt, Factory&& factory,
                                            const Script& script, const std::string& name, std::vector<std::string>& lines) {
    namespace measure = keel::testing::measure;
    const Clicks& declared = script.movingControls.clicks;
    if (!declared.run) {
        return "; clicks: not run (MovingControls::clicks.run is off)";
    }
    const std::unique_ptr<processor::Instance> probe = factory();
    const processor::Spec& spec = probe->spec();
    const params::Table& table = probe->parameters();
    const double fs = script.sampleRate;
    const bool effect = spec.busCount(processor::BusDirection::Input) > 0;
    const Frames tick = spec.controlInterval > 0 ? spec.controlInterval : Frames{1};
    const auto frames = [fs](double seconds) { return static_cast<Frames>(std::lround(seconds * fs)); };
    const Frames lead = frames(0.100);
    const Frames ramp = frames(0.200);
    const Frames hold = frames(0.050);
    const Frames tail = frames(0.050);
    // Each switched value held 150 ms and 61 frames: 150 ms alone is a whole number of cycles of 220 Hz, and every
    // switch would land at the same phase of that partial.
    const Frames dwell = frames(0.150) + 61;
    // An instant switch landing where the two states' waveforms meet makes only a kink, as gentle on low partials as a
    // 5 ms one-pole, and passes about one time in a hundred (measured over 512 seeds; the DSP library's analysis,
    // 2026-10-06). Judged by the worst of six or more at scattered phases, an instantly switching control passes about
    // once in 10^12.
    constexpr Frames kLeastSwitches = 6;
    constexpr Frames kStride = 37; // host points along a ramp, as check 9's moving script places them
    constexpr std::uint32_t kMostControls = 64;
    constexpr int kMostValues = 8;

    std::vector<double> outputHz = declared.outputHz;
    if (outputHz.empty()) {
        if (effect) {
            outputHz = declared.inputHz;
        } else {
            const double f0 = 440.0 * std::pow(2.0, (static_cast<double>(declared.noteKey) - 69.0) / 12.0);
            for (int h = 1; h <= 8; ++h) {
                outputHz.push_back(f0 * static_cast<double>(h));
            }
        }
    }
    std::vector<measure::DeclaredPartial> partials;
    for (const double hz : outputHz) {
        partials.push_back({0, std::numeric_limits<std::size_t>::max(), hz, {}, {1}});
    }
    std::vector<double> levels{effect ? declared.inputDbfs : 0.0};
    if (effect && std::isfinite(declared.operatingDbfs)) {
        levels.push_back(declared.operatingDbfs);
    }

    Script base = script;
    base.automation.clear();
    base.bypassToggles.clear();
    base.events.clear();
    if (!effect) {
        base.noteOn(0, declared.noteKey, 0.8f);
    }
    Frames latency = 0;
    {
        const std::unique_ptr<processor::testing::Host> host = makeHost(nrt, factory, base);
        if (host == nullptr) {
            KEEL_FAIL(std::format("{}: moving controls, clicks: the instance failed to configure", name));
            return "; clicks: the instance failed to configure";
        }
        latency = host->instance().latency();
    }
    measure::SwitchOptions switchOptions;
    switchOptions.sampleRate = fs;
    switchOptions.periodFrames = static_cast<double>(tick);
    const std::int64_t phase = (static_cast<std::int64_t>(latency) - script.start) % static_cast<std::int64_t>(tick);
    switchOptions.tickPhase = static_cast<std::size_t>(phase < 0 ? phase + static_cast<std::int64_t>(tick) : phase);
    const double thresholdA = clickThresholdDb(outputHz, switchOptions);
    measure::LevelGateOptions gateOptions;
    gateOptions.sampleRate = fs;
    gateOptions.hopSeconds = 0.0025;
    gateOptions.modulationHz = declared.modulationHz;
    std::vector<double> periods{static_cast<double>(tick)};
    if (tick != kStride) {
        periods.push_back(static_cast<double>(kStride));
    }

    std::uint32_t ramped = 0;
    std::uint32_t switched = 0;
    std::uint32_t counted = 0;  // failures the policy counts
    std::uint32_t reported = 0; // failures it reports only
    for (std::size_t l = 0; l < levels.size(); ++l) {
        const double level = levels[l];
        if (effect) {
            base.tonalInput.clear();
            const double amplitude = std::pow(10.0, level / 20.0);
            for (std::size_t p = 0; p < declared.inputHz.size(); ++p) {
                const std::uint64_t h = keel::testing::planHash(script.seed * 0x2545F4914F6CDD1DULL + p + 1);
                base.tonalInput.push_back({declared.inputHz[p], amplitude, 2.0 * std::numbers::pi * static_cast<double>(h >> 11) * 0x1p-53});
            }
        }
        const std::string at = effect ? std::format(" at {:.0f} dBFS", level) : std::string();
        std::uint32_t tried = 0;    // at this level
        std::uint32_t leftOver = 0; // past the cap, said so rather than dropped silently
        for (std::uint32_t i = 0; i < table.size(); ++i) {
            const params::Spec& control = table.at(i);
            const bool automatable = (control.flags & params::Automatable) != 0u;
            const bool aside = (control.flags & (params::BypassParameter | params::RequiresReprepare)) != 0u;
            if (!automatable || aside) {
                continue;
            }
            if (std::find(declared.skip.begin(), declared.skip.end(), control.id) != declared.skip.end()) {
                if (l == 0) {
                    lines.push_back(std::format("      click '{}': left out{}", control.name,
                                                declared.skipWhy != nullptr ? std::format(" ({})", declared.skipWhy) : ""));
                }
                continue;
            }
            if (tried == kMostControls) {
                ++leftOver;
                continue;
            }
            ++tried;
            const params::Mapping& mapping = control.mapping;
            if (!mapping.isStepped()) {
                // A ramp out and back, against the control held at five points of its range.
                ++ramped;
                Script moving = base;
                moving.total = lead + ramp + hold + ramp + tail;
                for (Frames f = 0; f < moving.total; f += kStride) {
                    moving.automation.push_back(
                        Script::Point{f, i, mapping.toPlain(static_cast<float>(clickRamp(f, lead, ramp, hold)))});
                }
                Frames renderLatency = latency;
                const std::vector<float> mid =
                    clickMid(renderClickScript(nrt, factory, moving, i, mapping.toPlain(0.0f), renderLatency));
                std::vector<std::vector<float>> held;
                Script still = base;
                still.total = moving.total;
                for (int j = 0; j <= 4; ++j) {
                    Frames ignored = 0;
                    held.push_back(clickMid(renderClickScript(nrt, factory, still, i,
                                                              mapping.toPlain(0.25f * static_cast<float>(j)), ignored)));
                }
                std::vector<std::span<const float>> floors(held.begin(), held.end());
                std::vector<double> floorAt(mid.size(), 0.0);
                for (std::size_t f = renderLatency; f < floorAt.size(); ++f) {
                    floorAt[f] = 4.0 * clickRamp(static_cast<Frames>(f - renderLatency), lead, ramp, hold);
                }
                const measure::Region region{lead + renderLatency,
                                             std::min<std::size_t>(mid.size(), lead + renderLatency + ramp + hold + ramp)};
                const std::vector<measure::LevelGateReport> reports =
                    measure::levelGate(mid, floors, floorAt, region, partials, periods, gateOptions);
                // Every period is printed: one period's images can lie within the window's main lobe of another's
                // bands, and then both read the staircase (levelgate.hpp, "which period").
                const measure::LevelGateReport* worst = nullptr;
                bool fails = false;
                std::size_t failingPeriods = 0;
                std::string perPeriod;
                for (const measure::LevelGateReport& report : reports) {
                    fails = fails || report.fails;
                    failingPeriods += report.fails ? 1u : 0u;
                    if (report.applicable && (worst == nullptr || report.worst.sDb > worst->worst.sDb)) {
                        worst = &report;
                    }
                    if (report.applicable) {
                        perPeriod += std::format("{}P = {:.0f}: S {:.1f} dB, {} of {} bands failing, {} on moving material",
                                                 perPeriod.empty() ? "" : "; ", report.periodFrames, report.worst.sDb,
                                                 report.failingBands, report.bands, report.movingBands);
                    }
                }
                // More than one period failing: the review's second pass names the one it is on, with a 50 ms window
                // (a main lobe of 80 Hz) and only the bands no other period shares. Named when its exclusive failing
                // bands are more than twice every other period's.
                if (failingPeriods > 1) {
                    measure::LevelGateOptions naming = gateOptions;
                    naming.windowSeconds = 0.050;
                    naming.hopSeconds = 0.010;
                    naming.zeroPad = 4;
                    naming.exclusiveBands = true;
                    const std::vector<measure::LevelGateReport> exclusive =
                        measure::levelGate(mid, floors, floorAt, region, partials, periods, naming);
                    std::size_t best = 0;
                    for (std::size_t p = 1; p < exclusive.size(); ++p) {
                        best = exclusive[p].failingBands > exclusive[best].failingBands ? p : best;
                    }
                    bool named = exclusive[best].failingBands > 0;
                    for (std::size_t p = 0; p < exclusive.size(); ++p) {
                        named = named && (p == best || exclusive[best].failingBands > 2 * exclusive[p].failingBands);
                    }
                    std::string counts;
                    for (const measure::LevelGateReport& report : exclusive) {
                        counts += std::format("{}{} at P = {:.0f}", counts.empty() ? "" : ", ", report.failingBands,
                                              report.periodFrames);
                    }
                    perPeriod += named ? std::format("; ON P = {:.0f} (exclusive failing bands at 50 ms: {})",
                                                     exclusive[best].periodFrames, counts)
                                       : std::format("; period not told apart (exclusive failing bands at 50 ms: {})", counts);
                }
                const bool smoothed = control.smoothing.kind != params::Smoothing::None;
                const bool counts = smoothed;
                counted += fails && counts ? 1u : 0u;
                reported += fails && !counts ? 1u : 0u;
                std::string verdict = !fails ? "passes" : (counts ? "FAILS" : "over the gate, reported (unsmoothed)");
                if (worst == nullptr) {
                    lines.push_back(std::format("      click '{}'{} ramped: no partial measurable", control.name, at));
                    continue;
                }
                // The band shown: the worst failing one when any fails, else the largest S.
                const measure::LevelGateReport* shown = worst;
                for (const measure::LevelGateReport& report : reports) {
                    if (report.fails && (!shown->fails || report.worstFailing.sDb > shown->worstFailing.sDb)) {
                        shown = &report;
                    }
                }
                const measure::LevelGateBand& band = shown->fails ? shown->worstFailing : shown->worst;
                lines.push_back(std::format(
                    "      click '{}'{} ramped ({}): {} S {:.1f} dB (M {:.1f} dB, {:.1f} dBFS{}), image {} {} of {:.0f} Hz "
                    "at {:.0f}-{:.0f} Hz, {:.0f} ms in ({}): {}",
                    control.name, at, smoothed ? "smoothed" : "unsmoothed", shown->fails ? "failing" : "worst", band.sDb,
                    band.mDb, band.dbfs, band.movingMaterial ? ", on moving material" : "", band.image,
                    band.upper ? "above" : "below", outputHz[band.partial], band.loHz, band.hiHz,
                    1000.0 * static_cast<double>(band.windowBegin) / fs, perPeriod, verdict));
                if (fails && counts && declared.gate) {
                    ctx.fail(std::format("{}: moving controls, clicks: '{}'{} {}", name, control.name, at, lines.back()),
                             __FILE__, __LINE__);
                } else if (declared.gate) {
                    ctx.pass();
                }
                continue;
            }
            // A switch through its values, each held `dwell`.
            ++switched;
            const int steps = mapping.stepCount();
            std::vector<int> values;
            for (int k = 0; k < std::min(steps, kMostValues); ++k) {
                values.push_back(steps <= kMostValues ? k
                                                      : static_cast<int>(std::lround(static_cast<double>(k) * (steps - 1) /
                                                                                     static_cast<double>(kMostValues - 1))));
            }
            const auto count = static_cast<Frames>(values.size());
            const Frames switches = count * ((kLeastSwitches + count - 1) / count); // whole cycles through the values
            Script sw = base;
            sw.total = lead + switches * dwell + dwell;
            for (Frames k = 0; k < switches; ++k) {
                sw.automation.push_back(Script::Point{lead + k * dwell, i, mapping.plainOfStep(values[(k + 1) % count])});
            }
            Frames renderLatency = latency;
            const std::vector<float> mid =
                clickMid(renderClickScript(nrt, factory, sw, i, mapping.plainOfStep(values[0]), renderLatency));
            const bool clickFree =
                std::find(declared.clickFree.begin(), declared.clickFree.end(), control.id) != declared.clickFree.end();
            measure::SwitchReport worst;
            std::string worstWhich;
            bool fails = false;
            bool stepped = false; // a crossfade stepped per tick, loud enough to matter: never click-free
            for (Frames k = 0; k < switches; ++k) {
                const measure::SwitchReport report =
                    measure::switchClick(mid, lead + k * dwell + renderLatency, outputHz, thresholdA, switchOptions);
                fails = fails || report.fails;
                stepped = stepped || (report.stepped && report.cDb >= switchOptions.failCDb);
                if (report.applicable && (!worst.applicable || report.aDb > worst.aDb || (report.stepped && !worst.stepped))) {
                    worst = report;
                    worstWhich = std::format("of {} switches, step {} to {}", switches, values[k % count], values[(k + 1) % count]);
                }
            }
            fails = fails || stepped;
            counted += fails && clickFree ? 1u : 0u;
            reported += fails && !clickFree ? 1u : 0u;
            if (!worst.applicable) {
                lines.push_back(std::format("      click '{}'{} switched: not measurable", control.name, at));
                continue;
            }
            const std::string verdict = !fails ? "passes" : (clickFree ? "FAILS (declared click-free)" : "clicks, reported (not declared click-free)");
            lines.push_back(std::format("      click '{}'{} switched, worst {}: C {:.1f} dB, M {:.1f} dB, A {:.1f} dB "
                                        "against {:.1f}, the change {:.1f} dB{}: {}",
                                        control.name, at, worstWhich, worst.cDb, worst.mDb, worst.aDb, thresholdA,
                                        worst.changeDb, worst.stepped ? std::format(", STEPPED at P = {}", tick) : "",
                                        verdict));
            if (fails && clickFree && declared.gate) {
                ctx.fail(std::format("{}: moving controls, clicks: '{}'{} {}", name, control.name, at, lines.back()),
                         __FILE__, __LINE__);
            } else if (declared.gate) {
                ctx.pass();
            }
        }
        if (leftOver > 0) {
            lines.push_back(std::format("      clicks{}: the first {} controls measured; {} more NOT measured (list the ones "
                                        "that matter first, or skip the rest)",
                                        at, kMostControls, leftOver));
        }
    }
    std::string inputs;
    for (std::size_t p = 0; p < outputHz.size(); ++p) {
        inputs += std::format("{}{:.0f}", p == 0 ? "" : ", ", outputHz[p]);
    }
    return std::format("; clicks at {} Hz on partials {} Hz: {} ramped, {} switched, {} failing{}{}", fs, inputs, ramped,
                       switched, counted, reported > 0 ? std::format(" and {} over the gate but reported only", reported) : "",
                       declared.gate ? "" : " (report-only: the model does not gate the click part)");
}

/// Check 9's first part: every automatable control moving at once renders the same under every standard block plan,
/// and finitely.
template <class Factory>
void checkMovingIdentity(keel::testing::Context& ctx, const base::NonRealtime& nrt, Factory&& factory,
                         const Script& script, const std::string& name, ProcessorEvidence& evidence) {
    const MovingControls& declared = script.movingControls;
    if (declared.reasonOff != nullptr) {
        evidence.moving = std::format("not run: {}", declared.reasonOff);
        return;
    }
    const std::unique_ptr<processor::Instance> probe = factory();
    const params::Table& table = probe->parameters();
    std::uint32_t moved = 0;
    Frames stride = 0;
    const Script moving = movingScript(script, table, kAllMovingControls, moved, stride);
    if (moved == 0) {
        evidence.moving = "NOT APPLICABLE (no automatable control)";
        return;
    }
    const std::vector<BlockPlan> plans = standardBlockPlans(script.maxFrames, script.seed);
    const ProcessorRender reference = renderScript(nrt, factory, moving, plans[0]);
    if (!reference.valid) { // not KEEL_REQUIRE, which would record a pass for a report-only model
        KEEL_FAIL(std::format("{}: moving controls: the single-frame render did not run: the instance failed to configure",
                              name));
        return;
    }
    std::vector<std::string> failures;
    std::size_t nonFinite = 0;
    for (const float sample : reference.audio) {
        nonFinite += std::isfinite(sample) ? 0u : 1u;
    }
    if (nonFinite > 0) {
        failures.push_back(std::format("{} of {} samples not finite in the single-frame render", nonFinite, reference.audio.size()));
    }
    std::size_t identical = 1;
    std::size_t firstDiffering = plans.size();
    double culpritRate = script.sampleRate; // the rate the culprit search renders at: the first that failed
    for (std::size_t p = 1; p < plans.size(); ++p) {
        const ProcessorRender other = renderScript(nrt, factory, moving, plans[p]);
        const std::string difference = compareProcessorRenders(reference, other);
        if (difference.empty()) {
            ++identical;
            continue;
        }
        firstDiffering = firstDiffering < plans.size() ? firstDiffering : p;
        failures.push_back(std::format("block plan '{}' {}: {}", plans[p].name, describeSizes(plans[p].sizes), difference));
    }
    // The same moving script at twice the rate (the DSP roadmap's E2 asks for two): a control evaluated per block can
    // hide at one rate behind a grid that happens to fit it. A model that does not configure there is reported, never
    // failed - a product may support only some rates.
    Script twiceTheRate = moving;
    twiceTheRate.sampleRate = script.sampleRate * 2.0;
    std::string secondRate;
    const ProcessorRender secondReference = renderScript(nrt, factory, twiceTheRate, plans[0]);
    if (!secondReference.valid) {
        secondRate = std::format("; not configurable at {} Hz", twiceTheRate.sampleRate);
    } else {
        std::size_t secondNonFinite = 0;
        for (const float sample : secondReference.audio) {
            secondNonFinite += std::isfinite(sample) ? 0u : 1u;
        }
        if (secondNonFinite > 0) {
            nonFinite += secondNonFinite;
            failures.push_back(std::format("at {} Hz, {} of {} samples not finite in the single-frame render",
                                           twiceTheRate.sampleRate, secondNonFinite, secondReference.audio.size()));
        }
        std::size_t secondIdentical = 1;
        for (std::size_t p = 1; p < plans.size(); ++p) {
            const ProcessorRender other = renderScript(nrt, factory, twiceTheRate, plans[p]);
            const std::string difference = compareProcessorRenders(secondReference, other);
            if (difference.empty()) {
                ++secondIdentical;
                continue;
            }
            if (firstDiffering == plans.size()) {
                firstDiffering = p;
                culpritRate = twiceTheRate.sampleRate;
            }
            failures.push_back(std::format("at {} Hz, block plan '{}' {}: {}", twiceTheRate.sampleRate, plans[p].name,
                                           describeSizes(plans[p].sizes), difference));
        }
        secondRate = std::format(" and {} of {} at {} Hz", secondIdentical, plans.size(), twiceTheRate.sampleRate);
    }
    const std::string summary =
        std::format("{} control(s) moved, a point every {} frames, {} of {} plans identical at {} Hz{}{}", moved, stride,
                    identical, plans.size(), script.sampleRate, secondRate, nonFinite > 0 ? ", NOT FINITE" : "");

    if (failures.empty()) {
        if (declared.finding != nullptr) {
            KEEL_FAIL(std::format("{}: moving controls: the moving render NO LONGER REPRODUCES the finding '{}' - every plan "
                                  "is identical and every sample finite. Confirm it is fixed under the conditions the "
                                  "finding names, then delete the finding so the check is real again.",
                                  name, declared.finding));
            evidence.moving = summary + std::format(", finding '{}' NO LONGER REPRODUCED", declared.finding);
            return;
        }
        ctx.pass();
        evidence.moving = summary + (declared.gate ? "" : " (report-only: the model does not gate check 9)");
        return;
    }

    // Which control, moving alone, shows it: named so that the line says where to look. Bounded, since a
    // model with hundreds of controls would otherwise render hundreds of scripts twice.
    std::string culprit = ", no single control shows it alone";
    if (firstDiffering < plans.size()) {
        constexpr std::uint32_t kMostTried = 64;
        std::uint32_t tried = 0;
        for (std::uint32_t i = 0; i < table.size() && tried < kMostTried; ++i) {
            std::uint32_t one = 0;
            Frames oneStride = 0;
            Script alone = movingScript(script, table, i, one, oneStride);
            if (one == 0) {
                continue;
            }
            alone.sampleRate = culpritRate;
            ++tried;
            const ProcessorRender single = renderScript(nrt, factory, alone, plans[0]);
            const ProcessorRender planned = renderScript(nrt, factory, alone, plans[firstDiffering]);
            if (!compareProcessorRenders(single, planned).empty()) {
                culprit = std::format(", '{}' moving alone shows it", table.at(i).name);
                break;
            }
        }
        if (culprit.starts_with(", no single") && tried == kMostTried) {
            culprit = std::format(", none of the first {} controls shows it alone", kMostTried);
        }
    } else {
        culprit.clear();
    }

    const bool counts = declared.finding != nullptr ? findingsAreFailures() : declared.gate;
    if (counts) {
        for (const std::string& failure : failures) {
            ctx.fail(std::format("{}: moving controls: {}{}", name, failure, culprit), __FILE__, __LINE__);
        }
        evidence.moving = summary + ", FAILS" + culprit;
        return;
    }
    // Nothing is recorded as passing and nothing reddens: the line says what failed and why it did not count.
    evidence.moving = summary + std::format(", FAILS{} ({}); first: {}", culprit,
                                            declared.finding != nullptr
                                                ? std::format("set aside on finding '{}', KEEL_TEST_FINDINGS=1 to fail on it", declared.finding)
                                                : std::string("REPORT-ONLY until the model gates check 9"),
                                            failures.front());
}

/// 9. Moving controls (see the top of this file, `MovingControls` and `Clicks`): every automatable control moving at
/// once renders the same under every standard block plan, and finitely; then, when the model turns it on, the click
/// part moves each control alone.
template <class Factory>
void checkMovingControls(keel::testing::Context& ctx, const base::NonRealtime& nrt, Factory&& factory,
                         const Script& script, const std::string& name, ProcessorEvidence& evidence) {
    checkMovingIdentity(ctx, nrt, factory, script, name, evidence);
    if (script.movingControls.reasonOff == nullptr) {
        evidence.moving += checkMovingClicks(ctx, nrt, factory, script, name, evidence.clickLines);
    }
}

/// Runs every check (see the top of this file) and prints one line of what ran and what the
/// reference render held.
template <class Factory>
void runProcessorConformance(keel::testing::Context& ctx, const base::NonRealtime& nrt, Factory&& factory,
                             const Script& script) {
    const std::string name = script.name != nullptr ? std::string(script.name) : std::string(factory()->spec().name);
    ProcessorEvidence evidence;
    checkLayoutNegotiation(ctx, nrt, factory, script, name);
    checkRealtimeSafety(ctx, nrt, factory, script, name);
    checkPartitionIndependence(ctx, nrt, factory, script, name, evidence);
    checkResetDeterminism(ctx, nrt, factory, script, name);
    checkStateRoundTrip(ctx, nrt, factory, script, name, evidence);
    checkPresetKeepsSessionState(ctx, nrt, factory, script, name);
    checkOptionalInputs(ctx, nrt, factory, script, name, evidence);
    checkLiveness(ctx, nrt, factory, script, name, evidence);
    checkInPlace(ctx, nrt, factory, script, name, evidence);
    checkMovingControls(ctx, nrt, factory, script, name, evidence);
    std::string held;
    for (std::size_t bus = 0; bus < evidence.busSamples.size(); ++bus) {
        held += std::format("{}bus {}: {} of {} samples non-zero", bus == 0 ? "" : "; ", bus, evidence.busNonZero[bus],
                            evidence.busSamples[bus]);
    }
    held += std::format("; {} of {} before the first bypass", evidence.nonZeroBeforeBypass, evidence.samplesBeforeBypass);
    const std::string optional =
        evidence.optionalInputs == 0
            ? std::string(", no optional input")
            : std::format(", {} optional input(s) deactivated and fed {} frames of NaN and infinity",
                          evidence.optionalInputs, evidence.nonFiniteFrames);
    const char* session = script.editSessionState != nullptr
                              ? ", session state kept out of presets and through a preset load"
                              : ", no session state declared";
    std::printf("    %s: layouts, realtime, %zu block plans over %u frames (%s), %zu events, %zu automation points, "
                "%zu bypass toggles, %u zero-frame calls (%u points and toggles delivered by them), reset, state round "
                "trip (%u of %u parameters moved)%s%s; liveness: %s; in place: %s; moving controls: %s\n",
                name.c_str(), evidence.plans, script.total, held.c_str(), script.events.size(), script.automation.size(),
                script.bypassToggles.size(), evidence.zeroFrameCalls, evidence.flushedPoints, evidence.movedParameters,
                evidence.parameters, session, optional.c_str(), evidence.liveness.c_str(), evidence.inPlace.c_str(),
                evidence.moving.c_str());
    for (const std::string& line : evidence.clickLines) {
        std::printf("%s\n", line.c_str());
    }
}

} // namespace keel::conformance
