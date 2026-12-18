#pragma once

#include <keel/audio/layout.hpp>
#include <keel/base/types.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/configure.hpp>
#include <keel/state/serializable.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <vector>

// The static description of a processor: what adapters publish to hosts and what the framework
// needs to build an Instance (docs/ARCHITECTURE.md §4 `processor`, §11). Everything here is plain
// data with static storage: string literals, arrays of layouts, a parameter table the product owns.

namespace keel::processor {

using Frames = base::Frames;

enum class BusDirection : std::uint8_t { Input, Output };

enum class BusKind : std::uint8_t {
    Main,      ///< the principal signal path
    Aux,       ///< additional inputs or outputs (returns, multi-outs)
    Sidechain, ///< a control input
};

/// One audio bus. `supportedLayouts` must be non-empty with static storage; the first entry is
/// the default. A bus paired with another (`pairedWith`) must carry the same layout as that bus:
/// the usual in/out symmetry of an effect.
struct BusSpec {
    static constexpr std::uint32_t kNoPair = 0xFFFFFFFFu;

    const char* name = "";
    BusDirection direction = BusDirection::Output;
    BusKind kind = BusKind::Main;
    std::span<const audio::ChannelLayout> supportedLayouts{};
    bool optional = false;                ///< the host may deactivate it
    std::uint32_t pairedWith = kNoPair;   ///< index of the bus whose layout this one follows

    [[nodiscard]] constexpr audio::ChannelLayout defaultLayout() const noexcept {
        return supportedLayouts.empty() ? audio::ChannelLayout{} : supportedLayouts.front();
    }
    [[nodiscard]] constexpr bool supports(const audio::ChannelLayout& layout) const noexcept {
        for (const audio::ChannelLayout& candidate : supportedLayouts) {
            if (candidate == layout) {
                return true;
            }
        }
        return false;
    }
};

/// Event vocabularies a note port speaks (bit flags). Every port understands Keel events; the
/// others say which raw payloads the product wants to see as well.
enum NoteDialect : std::uint8_t {
    DialectEvents = 1u << 0, ///< keel::events note and expression events
    DialectMidi1 = 1u << 1,  ///< raw MIDI 1.0 messages
    DialectUmp = 1u << 2,    ///< raw Universal MIDI Packets
    DialectMpe = 1u << 3,    ///< MPE-decoded per-note expression
};

/// The widest bend range a port may declare: MIDI's pitch-bend sensitivity reaches 127 semitones and some cents.
inline constexpr float kMaxBendRangeSemitones = 128.0f;

/// How a channel's pitch bend and channel pressure reach an input port (ADR-0055).
enum class ChannelVoice : std::uint8_t {
    /// Each format as it always delivered them. CLAP: the raw MIDI 1.0 message. VST3: the raw message to a port
    /// that speaks DialectMidi1, and per-note tuning and pressure for the notes sounding on that channel. The
    /// standalone app: a channel-wide tuning or pressure expression. A product that follows both copies bends twice.
    FormatDefault,
    /// The raw MIDI 1.0 message only, in every format; nothing is synthesized or decoded from it. Genuine per-note
    /// expression still arrives as expression. The port must speak DialectMidi1.
    RawOnly,
};

struct NotePortSpec {
    const char* name = "";
    BusDirection direction = BusDirection::Input;
    std::uint8_t dialects = DialectEvents;
    std::uint8_t preferredDialect = DialectEvents;
    ChannelVoice channelVoice = ChannelVoice::FormatDefault; ///< an input port's channel bend and pressure
    /// The range of a tuning made from a channel bend: VST3's per-note copy and the standalone app's decoded one.
    float bendRangeSemitones = 2.0f;
};

/// What a processor is, for host browsers (bit flags).
enum Category : std::uint32_t {
    CategoryInstrument = 1u << 0,
    CategoryAudioEffect = 1u << 1,
    CategoryNoteEffect = 1u << 2,
    CategoryAnalyzer = 1u << 3,
    CategorySynthesizer = 1u << 4,
    CategorySampler = 1u << 5,
    CategoryDrum = 1u << 6,
    CategoryFilter = 1u << 7,
    CategoryDistortion = 1u << 8,
    CategoryDelay = 1u << 9,
    CategoryReverb = 1u << 10,
    CategoryDynamics = 1u << 11,
    CategoryEqualizer = 1u << 12,
    CategoryModulation = 1u << 13,
    CategoryUtility = 1u << 14,
    CategoryMixing = 1u << 15,
    CategoryMastering = 1u << 16,
    CategorySpatial = 1u << 17,
    CategoryGranular = 1u << 18,
    CategorySpectral = 1u << 19,
};

/// What a processor can do beyond processing audio (bit flags); adapters advertise these.
enum Capability : std::uint32_t {
    CapabilityEditor = 1u << 0,          ///< has a UI (M6)
    CapabilityLatency = 1u << 1,         ///< reports a non-zero latency
    CapabilityTail = 1u << 2,            ///< reports a tail
    CapabilityOffline = 1u << 3,         ///< supports offline (faster than realtime) rendering
    CapabilityPerNoteModulation = 1u << 4,
    CapabilityInPlace = 1u << 5,         ///< input and output views may alias
    CapabilityStateContexts = 1u << 6,   ///< distinguishes preset / duplicate / project state
    CapabilityNoteEnd = 1u << 7,         ///< emits NoteEnd events when voices finish
};

struct Version {
    std::uint16_t major = 0;
    std::uint16_t minor = 0;
    std::uint32_t patch = 0;

    [[nodiscard]] constexpr bool operator==(const Version&) const noexcept = default;
};

/// A permanent bank of eight hardware controls. IDs are product-assigned, stable across page
/// reordering/renaming, and must never be recycled for a different page. Empty parameter IDs
/// leave holes; other IDs must resolve in the instance's parameter table. A parameter may occur
/// on multiple pages or slots. All referenced text must have static storage and be UTF-8.
/// Names are non-empty, sections may be empty; both are limited to 255 bytes excluding NUL.
/// These are device pages, independent of presets, immutable for the lifetime of the product.
struct ControllerPage {
    static constexpr std::uint32_t kInvalidId = 0xFFFFFFFFu;
    static constexpr std::size_t kSlots = 8;
    static constexpr std::size_t kMaxLabelBytes = 255;

    std::uint32_t id = kInvalidId;
    const char* name = "";
    const char* section = "";
    std::array<params::Id, kSlots> parameters{};
};

/// The DSP versions a build of the product can play (docs/adr/0054-engine-versions.md). A fix that
/// changes the sound ships as a new version: a fresh instance plays `current`, and every state plays
/// on the version it was saved with, back to `oldest`. A product that has never changed its sound
/// that way leaves both at 1, and then nothing is stored and nothing changes.
/// A parameter whose default changed with an engine version (Chaos Engine's ask of 2026-11-13). The table
/// holds the newest default; a state that plays on a version before `from` and does not carry the parameter -
/// saved before the parameter existed, or by a product that leaves defaults out - takes `plain` instead, the
/// default it was made under. Without it such a state took the newest default and changed its sound.
struct EngineDefault {
    params::Id id{};
    std::uint32_t from = 0; ///< the first engine version whose default is the table's
    float plain = 0.0f;     ///< the default of the versions before it
};

struct EngineVersions {
    std::uint32_t current = 1; ///< what a fresh instance plays
    std::uint32_t oldest = 1;  ///< the oldest version the build still plays; it moves only on the owner's word
    /// The first version whose linearly smoothed parameters ramp by the exact law (dsp::RampLaw::Exact,
    /// params::Pipeline::setExactRamps); 0: none does. The summed law drifts by rounding amounts and can
    /// pass its target and step back; the exact one is a change of sound at the bit level, so a product
    /// takes it with an engine version and a sound saved on an older one keeps the old law. 1 is right
    /// for a product with nothing saved yet.
    std::uint32_t exactRampsFrom = 0;
    /// Defaults the parameters had before an engine version changed them (EngineDefault). Empty: every
    /// version's defaults are the table's.
    std::span<const EngineDefault> defaults{};

    /// Whether `version` ramps by the exact law.
    [[nodiscard]] constexpr bool rampsExactly(std::uint32_t version) const noexcept {
        return exactRampsFrom != 0 && version >= exactRampsFrom;
    }

    [[nodiscard]] constexpr bool plays(std::uint32_t version) const noexcept { return version >= oldest && version <= current; }
};

struct Spec {
    const char* id = "";          ///< stable reverse-DNS identifier ("com.example.keelverb")
    const char* name = "";
    const char* vendor = "";
    const char* url = "";
    const char* description = "";
    Version version{};
    std::uint32_t categories = 0;
    std::uint32_t capabilities = 0;
    std::span<const BusSpec> buses{};
    std::span<const NotePortSpec> notePorts{};
    /// The product's parameters. The framework adds the bypass parameter
    /// (params::frameworkBypassSpec) when the table has none flagged BypassParameter.
    const params::Table* parameters = nullptr;
    /// Identity and layout version of the product's state tree (state::saveModule/loadModule).
    state::Schema stateSchema{};
    Frames controlInterval = 32;  ///< control-rate grid (docs/REALTIME_SAFETY.md RS-12b)
    /// Optional static device pages. Empty means adapters omit controller-page support.
    std::span<const ControllerPage> controllerPages{};
    /// The engine versions this build plays (ADR-0054). A product that plays more than one gives its
    /// model the three-argument load (EngineVersionedModel), so a load switches version with its state.
    EngineVersions engine{};

    [[nodiscard]] constexpr std::uint32_t busCount(BusDirection direction) const noexcept {
        std::uint32_t count = 0;
        for (const BusSpec& bus : buses) {
            count += bus.direction == direction ? 1u : 0u;
        }
        return count;
    }
    [[nodiscard]] constexpr bool has(Capability capability) const noexcept {
        return (capabilities & static_cast<std::uint32_t>(capability)) != 0u;
    }
};

/// True when the spec is well formed: non-empty id and name, every bus with at least one
/// supported layout and a valid pairing, a parameter table, a state schema id, controller
/// pages with unique valid IDs, bounded labels and at least one resolvable parameter each, engine
/// versions from 1 with `oldest` no newer than `current`, and,
/// for an instrument (CategoryInstrument), at least one input note port: a host puts an instrument
/// on a note track, and Ableton Live 12 refuses to create one that has no event input
/// (docs/hosts/README.md, 2026-09-18).
[[nodiscard]] bool isValid(const Spec& spec) noexcept;

enum class Negotiation : std::uint8_t {
    Accepted,  ///< the proposal is supported as is
    Countered, ///< `counter` holds the nearest supported configuration
    Rejected,  ///< the proposal has the wrong number of buses
};

/// Layout negotiation (docs/ARCHITECTURE.md §4): `proposal` and `counter` hold one layout per bus
/// in Spec order. A bus keeps a proposed layout it supports; otherwise the counter-proposal is the
/// supported layout with the same channel count, or the default. Paired buses follow their partner.
[[nodiscard]] Negotiation negotiate(const Spec& spec, std::span<const audio::ChannelLayout> proposal,
                                    std::span<audio::ChannelLayout> counter) noexcept;

/// Every bus of `spec` in its default layout and active, in Spec order: what a host that negotiates
/// nothing would configure. For tests and tools that configure an Instance themselves, which is where
/// a Configure with the wrong bus count gets written - Instance::configure refuses it, and a caller
/// that discards the Status never learns its model was not configured (Spectral Scrambler found its
/// own editor tests doing that, 2026-09-24). Allocates; Control role.
[[nodiscard]] std::vector<BusConfig> defaultBusConfigs(const Spec& spec);

} // namespace keel::processor
