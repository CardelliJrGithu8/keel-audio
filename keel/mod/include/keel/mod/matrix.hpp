#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/types.hpp>
#include <keel/params/table.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

// The modulation matrix (docs/ARCHITECTURE.md §4 `mod`, docs/MODULATION.md): sources and
// connections are described on the Control thread in a Matrix and compiled into an immutable
// Plan the Runtime evaluates at control ticks. A source is global (one value for the product) or
// per voice (one value per sounding voice); a connection adds a source, scaled by a depth and
// shaped by a polarity and a curve, to a parameter's modulation. Global connections write into the
// parameter pipeline's ModulationInput; per-voice connections are summed per voice for the voice
// engine to apply. Threads: Control for Matrix, compile, save and load; the Plan is read by the
// realtime thread after publication.

namespace keel::state {
class Tree;
} // namespace keel::state

namespace keel::mod {

enum class SourceKind : std::uint8_t {
    Lfo,        ///< periodic shape at a rate in hertz or in beats; bipolar
    Envelope,   ///< ADSR gated by notes; unipolar
    Random,     ///< sample-and-hold noise at a rate (global) or one value per note (per voice); unipolar
    Macro,      ///< a Control-side value, 0..1 (eight macros); unipolar
    Controller, ///< a MIDI controller (0..127), after-touch (128) or pitch bend (129, centred); unipolar
    NoteValue,  ///< a property of the voice's note (velocity, key, pressure, expression); per voice
    Mseg,       ///< multi-segment envelope over breakpoints, with loop and sustain; unipolar (M26)
    Follower,   ///< envelope follower over audio the product feeds per block; global, unipolar (M26)
    Math,       ///< an operation over two earlier sources; the operands' polarity (M26)
};

enum class Scope : std::uint8_t { Global, PerVoice };
enum class LfoShape : std::uint8_t { Sine, Triangle, Saw, Square, SampleHold };
enum class NoteValue : std::uint8_t { Velocity, ReleaseVelocity, Key, Pressure, Volume, Pan, Tuning, Vibrato, Expression, Brightness };
enum class Polarity : std::uint8_t {
    Unipolar, ///< the source contributes 0..1 (a bipolar source is folded to (v + 1) / 2)
    Bipolar,  ///< the source contributes -1..1 (a unipolar source is stretched to 2v - 1)
};
enum class Curve : std::uint8_t { Linear, Squared, Cubed };

/// Controller numbers beyond the 128 MIDI controllers.
inline constexpr std::uint32_t kControllerAfterTouch = 128;
inline constexpr std::uint32_t kControllerPitchBend = 129;
inline constexpr std::uint32_t kControllerCount = 130;
inline constexpr std::uint32_t kMacroCount = 8;

enum class FollowerMode : std::uint8_t { Peak, Rms };
enum class MathOp : std::uint8_t { Add, Subtract, Multiply, Min, Max, Difference, Average, Invert };

/// One breakpoint of an Mseg: its time from the envelope's start, its level and the curve of the
/// segment that ends on it (0 linear; positive: a fast start; negative: a slow start).
struct MsegPoint {
    float time = 0.0f;  ///< seconds; points are in non-decreasing time order, the first at 0
    float level = 0.0f; ///< 0..1
    float bend = 0.0f;  ///< -1..1
};
inline constexpr std::uint32_t kMaxMsegPoints = 32;

struct SourceSpec {
    SourceKind kind = SourceKind::Lfo;
    Scope scope = Scope::Global;
    std::string name;
    // Lfo
    LfoShape shape = LfoShape::Sine;
    float rateHz = 1.0f;
    float phase = 0.0f;      ///< turns
    /// The rate is `beats` per cycle at the tempo Runtime::setTempo last set. Either way the phase of
    /// a global LFO, or of a per-voice one without `retrigger`, runs on Block::position, the host's
    /// steady sample time (or the adapter's own count), not the song position: it is not aligned to
    /// bars or beats, and a tempo change jumps a synced phase (docs/MODULATION.md §2). A per-voice
    /// LFO with `retrigger` counts control ticks since its note's start instead. Transport anchoring
    /// from ppqPosition is not built.
    bool tempoSync = false;
    float beats = 1.0f;
    bool retrigger = true;   ///< per-voice LFO restarts at note on (else follows the global phase)
    // Envelope (seconds, sustain 0..1)
    float attack = 0.01f;
    float decay = 0.1f;
    float sustain = 1.0f;
    float release = 0.2f;
    // Random: rateHz for a global source; per voice one value per note. `seed` distinguishes sources.
    std::uint32_t seed = 0;
    // Macro
    std::uint32_t macro = 0;
    // Controller
    std::uint32_t controller = 1;
    // NoteValue
    NoteValue noteValue = NoteValue::Velocity;
    // Mseg: 2..kMaxMsegPoints points in time order. While the gate is on the envelope holds at the
    // sustain point, or cycles between the loop points; on release it continues from the point it
    // held or looped at (else from where it is) to the last point, starting from its current level
    // when releaseFromLevel is set, and ends there.
    std::vector<MsegPoint> points;
    std::int32_t sustainPoint = -1; ///< index, or -1 for none
    std::int32_t loopStart = -1;    ///< indices; a loop needs loopEnd > loopStart, else none
    std::int32_t loopEnd = -1;
    bool releaseFromLevel = true;
    // Follower: peak or RMS detection with attack and release times; the level maps to 0..1 in
    // decibels above `followFloorDb` (0 dBFS is 1), or linearly when the floor is 0.
    FollowerMode followerMode = FollowerMode::Peak;
    float followAttackMs = 5.0f;
    float followReleaseMs = 50.0f;
    float followFloorDb = -60.0f;
    // Math: the operation over two sources with lower indices (Invert reads operandA alone). The
    // result is bipolar when an operand is; compile() records it.
    MathOp op = MathOp::Multiply;
    std::uint32_t operandA = 0;
    std::uint32_t operandB = 0;
    bool bipolarResult = false;

    [[nodiscard]] static SourceSpec lfo(std::string name, LfoShape shape, float rateHz, Scope scope = Scope::Global) {
        SourceSpec s;
        s.kind = SourceKind::Lfo;
        s.name = std::move(name);
        s.shape = shape;
        s.rateHz = rateHz;
        s.scope = scope;
        return s;
    }
    [[nodiscard]] static SourceSpec envelope(std::string name, float attack, float decay, float sustain, float release, Scope scope = Scope::PerVoice) {
        SourceSpec s;
        s.kind = SourceKind::Envelope;
        s.name = std::move(name);
        s.attack = attack;
        s.decay = decay;
        s.sustain = sustain;
        s.release = release;
        s.scope = scope;
        return s;
    }
    [[nodiscard]] static SourceSpec random(std::string name, float rateHz, std::uint32_t seed, Scope scope = Scope::Global) {
        SourceSpec s;
        s.kind = SourceKind::Random;
        s.name = std::move(name);
        s.rateHz = rateHz;
        s.seed = seed;
        s.scope = scope;
        return s;
    }
    [[nodiscard]] static SourceSpec macroSource(std::string name, std::uint32_t index) {
        SourceSpec s;
        s.kind = SourceKind::Macro;
        s.name = std::move(name);
        s.macro = index;
        return s;
    }
    [[nodiscard]] static SourceSpec controllerSource(std::string name, std::uint32_t number) {
        SourceSpec s;
        s.kind = SourceKind::Controller;
        s.name = std::move(name);
        s.controller = number;
        return s;
    }
    [[nodiscard]] static SourceSpec note(std::string name, NoteValue value) {
        SourceSpec s;
        s.kind = SourceKind::NoteValue;
        s.name = std::move(name);
        s.noteValue = value;
        s.scope = Scope::PerVoice;
        return s;
    }
    [[nodiscard]] static SourceSpec mseg(std::string name, std::vector<MsegPoint> points, Scope scope = Scope::PerVoice) {
        SourceSpec s;
        s.kind = SourceKind::Mseg;
        s.name = std::move(name);
        s.points = std::move(points);
        s.scope = scope;
        return s;
    }
    [[nodiscard]] static SourceSpec follower(std::string name, FollowerMode mode, float attackMs, float releaseMs,
                                             float floorDb = -60.0f) {
        SourceSpec s;
        s.kind = SourceKind::Follower;
        s.name = std::move(name);
        s.followerMode = mode;
        s.followAttackMs = attackMs;
        s.followReleaseMs = releaseMs;
        s.followFloorDb = floorDb;
        return s;
    }
    [[nodiscard]] static SourceSpec math(std::string name, MathOp op, std::uint32_t a, std::uint32_t b, Scope scope = Scope::Global) {
        SourceSpec s;
        s.kind = SourceKind::Math;
        s.name = std::move(name);
        s.op = op;
        s.operandA = a;
        s.operandB = op == MathOp::Invert ? a : b;
        s.scope = scope;
        return s;
    }
};

struct Connection {
    std::uint32_t source = 0;      ///< index into the matrix's sources
    std::uint32_t destination = 0; ///< parameter index in the product's table
    float depth = 0.5f;            ///< -1..1, in the destination's normalized range (plain for ModulatePlain parameters)
    Polarity polarity = Polarity::Unipolar;
    Curve curve = Curve::Linear;
    float smoothingMs = 0.0f;      ///< one-pole smoothing of the global contribution (per-voice contributions are not smoothed)
    bool enabled = true;
};

struct PlanConfig {
    double sampleRate = 48000.0;
    base::Frames controlInterval = 32;
};

/// The compiled, immutable form the Runtime evaluates.
class Plan {
public:
    struct Term {
        std::uint32_t source = 0;
        float depth = 0.0f;
        Polarity polarity = Polarity::Unipolar;
        Curve curve = Curve::Linear;
        float smoothCoefficient = 0.0f; ///< 0: no smoothing
    };
    struct Destination {
        std::uint32_t param = 0;
        std::uint32_t firstTerm = 0;
        std::uint32_t termCount = 0;
    };

    [[nodiscard]] std::span<const SourceSpec> sources() const noexcept { return sources_; }
    /// Destinations fed by global sources, then those fed by per-voice sources.
    [[nodiscard]] std::span<const Destination> globalDestinations() const noexcept { return global_; }
    [[nodiscard]] std::span<const Destination> voiceDestinations() const noexcept { return voice_; }
    [[nodiscard]] std::span<const Term> terms() const noexcept { return terms_; }
    /// The per-voice destination ordinal of a parameter, or kNone.
    [[nodiscard]] std::uint32_t voiceDestinationOf(std::uint32_t param) const noexcept {
        return param < voiceDestinationOf_.size() ? voiceDestinationOf_[param] : kNone;
    }
    [[nodiscard]] const PlanConfig& config() const noexcept { return config_; }
    [[nodiscard]] std::uint32_t paramCount() const noexcept { return static_cast<std::uint32_t>(voiceDestinationOf_.size()); }
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }
    /// The identity of source `index` in the matrix that compiled the plan (Matrix::sourceIds), or
    /// kNone past the end: the runtime carries a source's per-source state by it, not by index.
    [[nodiscard]] std::uint32_t sourceId(std::uint32_t index) const noexcept {
        return index < sourceIds_.size() ? sourceIds_[index] : kNone;
    }

    static constexpr std::uint32_t kNone = 0xFFFFFFFFu;

private:
    friend class Matrix;
    std::vector<SourceSpec> sources_;
    std::vector<std::uint32_t> sourceIds_;
    std::vector<Destination> global_;
    std::vector<Destination> voice_;
    std::vector<Term> terms_;
    std::vector<std::uint32_t> voiceDestinationOf_;
    PlanConfig config_{};
    std::uint64_t revision_ = 0;
};

class Matrix {
public:
    static constexpr std::uint32_t kMaxSources = 64;
    static constexpr std::uint32_t kMaxConnections = 256;

    [[nodiscard]] base::Result<std::uint32_t> addSource(SourceSpec source);
    /// Removes a source and every connection from it; later sources shift down.
    [[nodiscard]] bool removeSource(std::uint32_t index);
    [[nodiscard]] std::span<const SourceSpec> sources() const noexcept { return sources_; }
    [[nodiscard]] SourceSpec* source(std::uint32_t index) noexcept { return index < sources_.size() ? &sources_[index] : nullptr; }

    [[nodiscard]] base::Result<std::uint32_t> addConnection(Connection connection);
    [[nodiscard]] bool removeConnection(std::uint32_t index);
    [[nodiscard]] std::span<const Connection> connections() const noexcept { return connections_; }
    [[nodiscard]] Connection* connection(std::uint32_t index) noexcept { return index < connections_.size() ? &connections_[index] : nullptr; }
    void clear();

    /// Validates against `table` (destinations must be Modulatable parameters) and builds the plan.
    [[nodiscard]] base::Result<std::unique_ptr<Plan>> compile(const base::NonRealtime& nrt, const params::Table& table,
                                                              const PlanConfig& config) const;

    /// Persistence under the product's state tree (sources and connections by index).
    /// Writes the matrix. With a `table`, each connection's destination is also written as the
    /// parameter's id text, which is the identity of record (keel/params/id.hpp): a parameter may
    /// be renamed, regrouped or moved in the layout without breaking a preset, and the ordinal
    /// alone cannot survive a product inserting one. The ordinal is written as well, so a file
    /// stays readable by a build that predates this.
    void save(state::Tree& tree, const params::Table* table = nullptr) const;
    /// Reads it back. With a `table`, a destination that carries an id text is resolved through it
    /// and the ordinal is ignored; without one, or for a file that predates the id, the ordinal is
    /// used as before.
    ///
    /// **The source list becomes the file's, then `defaults` from where the file's ends.** Without
    /// `defaults` a load REPLACES the list, which costs more than it looks: a product that adds a
    /// source in a later milestone loses it from every patch already written - the patch opens with
    /// the old list, the new source is absent from the panel, and the player has no way to ask for
    /// it. EARTHQUAKE met this on their first milestone to add a source after one had shipped, found
    /// it by asking what a preset does rather than from a failing build (2026-09-20), and appends by
    /// hand what a loaded matrix lacks. So a product passes its own default sources, the list it
    /// builds a new matrix from: a patch written before a source existed gets that source back at
    /// its default. Sources are append-only by index - a saved connection's index is what names its
    /// source - so appending is safe while removing or reordering is not.
    ///
    /// The missing sources come from `defaults` and not from what the matrix held before the load,
    /// which was the first design (2026-09-20, never built): "keep what the file does not carry"
    /// makes one patch load differently into a fresh instance and into one that had a later patch,
    /// whose extra sources would stay as that patch left them. What a load gives depends only on the
    /// file and the defaults. A default that fails validation fails the load (InvalidArgument), and
    /// the matrix is left as it was. Pass defaults only where the player cannot remove a source: a
    /// patch with one removed is shorter too, renumbered, and would get the product's last sources
    /// back beside its own. No framework surface removes one (2026-09-27); EARTHQUAKE's own list is
    /// fixed, and its hand-written loop has the same rule.
    ///
    /// **Either way, a matrix may hold sources this build does not know about.** A patch written by
    /// a later build carries them, and keeping them is right - an older build should lose a routing
    /// rather than have the file rewritten under it - so `sources().size()` can exceed a product's
    /// own count, and a product that indexes its source enum against the matrix walks off the end.
    /// Iterate the matrix's sources; do not assume they are yours (EARTHQUAKE, 2026-09-20, who
    /// found it by asking what happens in the other direction).
    [[nodiscard]] base::Status load(const state::Tree& tree, const params::Table* table = nullptr,
                                    std::span<const SourceSpec> defaults = {});

    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }

    /// Each source's identity, parallel to sources(). An index names a source only until
    /// removeSource renumbers the ones after it; the identity stays with the source, so a runtime
    /// that adopts the next plan keeps a source's LFO phase anchor with the source rather than
    /// handing it to whichever source moved into its index. addSource gives a new identity; load
    /// keeps the identity at every index it fills (a saved connection names its source by index,
    /// so a reload of the same matrix - an undo, a redo, a preset reload - keeps them all) and
    /// gives new ones past the old end; clear() drops them, so a source added after it is new.
    /// Identities are counted per Matrix object, as revisions are, so two objects' identities say
    /// nothing about each other: a fresh object numbers its sources 0, 1, 2 by index.
    [[nodiscard]] std::span<const std::uint32_t> sourceIds() const noexcept { return sourceIds_; }

private:
    std::vector<SourceSpec> sources_;
    std::vector<std::uint32_t> sourceIds_; ///< parallel to sources_
    std::uint32_t nextSourceId_ = 0;
    std::vector<Connection> connections_;
    std::uint64_t revision_ = 0;
};

/// The contribution of a source value under a connection's polarity, curve and depth. `bipolar`
/// says whether `value` is in -1..1 (else 0..1).
[[nodiscard]] float shape(float value, bool bipolar, Polarity polarity, Curve curve, float depth) noexcept;

/// Whether sources of `kind` produce bipolar values.
[[nodiscard]] constexpr bool isBipolar(SourceKind kind, NoteValue noteValue = NoteValue::Velocity) noexcept {
    switch (kind) {
    case SourceKind::Lfo: return true;
    case SourceKind::NoteValue: return noteValue == NoteValue::Tuning;
    case SourceKind::Math: return true; // the operands decide: see sourceBipolar()
    default: return false;
    }
}

/// The curve of one Mseg segment: the position 0..1 along it shaped by the end point's bend
/// (0 linear; positive: a fast start, `pow(u, 1 / (1 + 3 bend))`; negative: a slow start,
/// `pow(u, 1 - 3 bend)`). The runtime and the editor draw the same curve; inline, so the
/// runtime's segment evaluation costs what it did before the editor.
[[nodiscard]] inline float msegShape(float u, float bend) noexcept {
    u = std::clamp(u, 0.0f, 1.0f);
    if (bend > 0.0f) {
        return std::pow(u, 1.0f / (1.0f + 3.0f * bend));
    }
    if (bend < 0.0f) {
        return std::pow(u, 1.0f - 3.0f * bend);
    }
    return u;
}
/// The level of an Mseg's own points at `time` (seconds from the start): the first level before
/// the first point, the last after the last; the editor's preview of what the runtime plays
/// while the gate is on and nothing holds or loops.
[[nodiscard]] float msegLevel(const SourceSpec& spec, double time) noexcept;

/// Whether a source's values are bipolar; a Math source's polarity is what compile() recorded.
[[nodiscard]] inline bool sourceBipolar(const SourceSpec& spec) noexcept {
    return spec.kind == SourceKind::Math ? spec.bipolarResult : isBipolar(spec.kind, spec.noteValue);
}

} // namespace keel::mod
