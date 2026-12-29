#pragma once

// Immutable description of one parameter, plus the text conversion hosts and UIs need
// (docs/architecture/07-interfaces-param-state.md, Part A "Descriptors and layouts").
//
// A Spec is written once, by the product, and lives inside a `Table` for the lifetime of
// the plug-in instance. It is plain data: no ownership, no allocation, trivially copyable. Every
// `const char*` it holds must point at storage that outlives the Table - string literals in
// practice - because nothing here copies characters.
//
// `format` and `parse` live here rather than on `Mapping` because they need the descriptor's
// `unit` and `enumLabels`. They are message-thread functions (a host asking for a display
// string, a user typing a value) but they allocate nothing and touch no locale, so they are
// safe anywhere; `format` writes through the caller's buffer and `parse` writes one float.
// Locale independence is deliberate: `snprintf`/`strtof` would emit and refuse a comma decimal
// separator on a French or German machine and break every value round trip through a host.

#include <keel/params/id.hpp>
#include <keel/params/mapping.hpp>

#include <cstddef>
#include <cstdint>

namespace keel::params {

/// How a parameter's normalized value is smoothed on the audio thread. Smoothing runs in the
/// NORMALIZED domain (document 07), so a logarithmic parameter glides perceptually.
enum class Smoothing : std::uint8_t {
    None,         ///< Snap to the target at the tick.
    Linear,       ///< Constant-slope ramp reaching the target in `seconds`.
    Exponential,  ///< One-pole glide; `seconds` is the framework's 99 % convention (D-026).
    Slew,         ///< Rate limited: moves at most the full normalized range per `seconds`.
};

/// Smoothing shape and time for one parameter.
struct SmoothingPolicy {
    Smoothing kind = Smoothing::Exponential;
    float seconds = 0.02f;
};

/// Parameter policy bits, combined into `Spec::flags`. Unscoped, with a fixed underlying
/// type, so `Automatable | Modulatable` yields a std::uint32_t.
enum Flags : std::uint32_t {
    Automatable = 1u << 0,        ///< Exposed to host automation.
    Hidden = 1u << 1,             ///< Not shown by generic UIs.
    Modulatable = 1u << 2,        ///< Accepts offsets from modulation.
    RequiresReprepare = 1u << 3,  ///< Capacity-like; the product handles it specially.
    BypassParameter = 1u << 4,    ///< The host's bypass control.
    HostModulatable = 1u << 5,    ///< Accepts host (CLAP) modulation: plain deltas after mapping.
    PerNote = 1u << 6,            ///< Hosts may address it per note id, key, channel or port.
    ModulatePlain = 1u << 7,      ///< Internal modulation sums in the plain domain, not normalized.
    /// Session state, not part of a sound: a performance switch the player is holding, a hold or a
    /// capture. A PRESET neither saves it nor changes it - not read when a preset carries it, not
    /// reset when a preset lacks it - while a project and a duplicate keep it like any other value
    /// (processor::Instance does this for StateContext::Preset). Asked for by A Moment In Time on
    /// 2026-09-23: stepping through 100 factory presets while its EXPAND held a capture switched
    /// EXPAND off on every load, so no two presets could be heard on the same capture. The
    /// framework's bypass is treated the same way without the flag.
    NotInPresets = 1u << 8,
};

/// Everything the framework knows about one parameter. Aggregate; build it with designated
/// initializers and hand it to `Table::Builder::add`.
///
///     layout.add({.id = Id::of("granular.density"),
///                 .name = "Density", .shortName = "Dens", .unit = "Hz",
///                 .mapping = Mapping::logarithmic(0.1f, 500.0f),
///                 .defaultPlain = 20.0f,
///                 .flags = Automatable | Modulatable});
///
/// Thread roles: read from every thread once the Table is built; written only while building.
/// Allocation: never; it owns nothing.
struct Spec {
    /// Stable identity. Must be non-empty and unique within a Table (see id.h).
    Id id{};

    /// Full display name, e.g. "Grain Density". Never null.
    const char* name = "";

    /// Abbreviated name for narrow host strips, e.g. "Dens". May be empty; hosts then use
    /// `name`.
    const char* shortName = "";

    /// Display unit appended by `format`: "Hz", "dB", "ms", "%", "" ... Never null; empty means
    /// no unit. Not used for Bool and Enum, which format as labels.
    const char* unit = "";

    /// The normalized <-> plain conversion. Must satisfy `Mapping::isValid()`.
    Mapping mapping{};

    /// Reset value, in plain units. Must be finite and inside the mapping's plain range; it is
    /// clamped (and, for stepped kinds, snapped) by `defaultPlainSnapped`.
    float defaultPlain = 0.0f;

    /// Audio-side smoothing of the normalized value.
    SmoothingPolicy smoothing{};

    /// Bitwise OR of `Flags`. The default is `Automatable` alone: visible and automatable, not
    /// modulatable, which is the safe reading of an unset field.
    std::uint32_t flags = Automatable;

    /// Enum only: `mapping.steps` entries, none of them null, outliving the Table. Null for
    /// every other kind - except Bool, which uses two entries as the off/on labels when they are
    /// supplied and "Off"/"On" when they are not.
    const char* const* enumLabels = nullptr;

    /// Index into `Table::groupNames()`. Stamped by `Table::Builder::add` from the builder's
    /// current group; whatever the caller puts here is overwritten.
    std::uint16_t group = 0;

    /// Framework/product version in which this parameter first appeared, for state-load
    /// diagnostics ("this preset predates the parameter, so it takes its default").
    std::uint16_t addedInVersion = 1;

    /// The physical unit of the plain value, or `None` for an ordinary parameter (KR-03 of the
    /// Electrical Abstractions work, 2026-12-10). Anything else makes the mapping's plain range a
    /// DEVICE RANGE: `format` writes the value with an SI prefix and the unit's symbol ("4.70 kOhm",
    /// "47.0 nF", "250 uA"), `parse` and a preset load refuse a value outside the range instead of
    /// clamping it, and the parameter export and preset schema carry the unit. The mapping must be
    /// Linear or Log with min < max, and `unit` must be empty: the symbol comes from here, so a host
    /// that appends `unit` to the display string does not show it twice. Build the mapping with
    /// `physicalMapping`:
    ///
    ///     const PhysicalRange bias = PhysicalRange::of(1e-6, 500e-6, PhysicalUnit::Ampere); // log
    ///     layout.add({.id = Id::of("q1.bias"), .name = "Bias current",
    ///                 .mapping = physicalMapping(bias), .defaultPlain = 50e-6f,
    ///                 .physicalUnit = bias.unit});
    ///
    /// The Control role's `ValueStore::set` still clamps (it is the product's own call); host
    /// automation is normalized and cannot leave the range.
    PhysicalUnit physicalUnit = PhysicalUnit::None;
};

/// True when the descriptor declares a physical unit, and so a device range.
[[nodiscard]] constexpr bool isPhysical(const Spec& descriptor) noexcept
{
    return descriptor.physicalUnit != PhysicalUnit::None;
}

/// The descriptor's device range as declared: the mapping's ascending endpoints, its unit, and
/// whether the knob is logarithmic. Meaningful when `isPhysical`.
[[nodiscard]] constexpr PhysicalRange physicalRangeOf(const Spec& descriptor) noexcept
{
    return PhysicalRange{static_cast<double>(descriptor.mapping.lowPlain()),
                         static_cast<double>(descriptor.mapping.highPlain()), descriptor.physicalUnit,
                         descriptor.mapping.kind == MappingKind::Log};
}

/// True when `plain` lies inside the descriptor's device range (always true for an ordinary
/// parameter, whose range clamps). False for a value that is not finite.
[[nodiscard]] constexpr bool insideDeviceRange(const Spec& descriptor, double plain) noexcept
{
    if (!isPhysical(descriptor)) {
        return true;
    }
    return plain >= static_cast<double>(descriptor.mapping.lowPlain()) &&
           plain <= static_cast<double>(descriptor.mapping.highPlain());
}

/// The framework-owned bypass parameter every processor table carries (docs/ARCHITECTURE.md §4):
/// `processor` adds it when a product's table declares no BypassParameter of its own.
inline constexpr Id kBypassId = Id::of("keel.bypass");

[[nodiscard]] constexpr Spec frameworkBypassSpec() noexcept
{
    Spec spec{};
    spec.id = kBypassId;
    spec.name = "Bypass";
    spec.shortName = "Byp";
    spec.unit = "";
    spec.mapping = Mapping::boolean();
    spec.defaultPlain = 0.0f;
    spec.smoothing = SmoothingPolicy{Smoothing::None, 0.0f};
    spec.flags = Automatable | Hidden | BypassParameter;
    return spec;
}

// ---- Small helpers ------------------------------------------------------------------------

/// True when `flag` is set. Any thread, allocation free.
[[nodiscard]] constexpr bool hasFlag(const Spec& descriptor, Flags flag) noexcept
{
    return (descriptor.flags & static_cast<std::uint32_t>(flag)) != 0u;
}

/// The legal plain value the default denotes: clamped into the plain range, and snapped to the
/// nearest legal step for a stepped kind. A continuous default survives unchanged apart from the
/// clamp - deliberately NOT a round trip through `toNormalized`, which would perturb it by an ulp
/// of the range (a 0 dB default in a -60 .. 12 dB range would come back as -1.4e-6 dB).
[[nodiscard]] inline float defaultPlainSnapped(const Spec& descriptor) noexcept
{
    const Mapping& mapping = descriptor.mapping;
    return mapping.isStepped() ? mapping.plainOfStep(mapping.stepOfPlain(descriptor.defaultPlain))
                               : mapping.clampPlain(descriptor.defaultPlain);
}

/// The default value as a normalized value in [0, 1], snapped for stepped kinds. This is what
/// `ValueStore::resetToDefaults` stores as a target.
[[nodiscard]] inline float defaultNormalized(const Spec& descriptor) noexcept
{
    return descriptor.mapping.toNormalized(descriptor.defaultPlain);
}

/// True when the descriptor is well formed: a non-empty id no longer than `kMaxIdTextLength`,
/// non-null name/shortName/unit, a valid mapping, a finite default inside the plain range, a
/// finite non-negative smoothing time, and - for an Enum - `mapping.steps` non-null labels.
/// `Table::Builder` refuses a descriptor that fails this. Message thread (it walks the labels).
[[nodiscard]] bool isValid(const Spec& descriptor) noexcept;

// ---- Text conversion ----------------------------------------------------------------------

/// Longest string `format` can produce, excluding the terminator. A buffer of
/// `kMaxFormattedLength + 1` characters is never truncated for a well-formed descriptor whose
/// unit and labels are of sane length; longer labels or units are truncated, never overflowed.
inline constexpr std::size_t kMaxFormattedLength = 63;

/// Writes a display string for `plain` into `out`, NUL terminated, and returns the length the
/// full string would have had (so `result >= cap` means it was truncated). Writes nothing at all
/// when `out` is null or `cap` is 0. Never allocates, never touches the locale, never fails.
///
/// What it writes:
/// - Enum: `enumLabels[i]` for the nearest step `i`; the index as an integer when the labels are
///   missing or the entry is null. No unit is appended.
/// - Bool: `enumLabels[0]`/`enumLabels[1]` when supplied, otherwise "Off"/"On". No unit.
/// - Every other kind: the value clamped into the plain range, written in fixed notation with
///   the fraction-digit rule below, then a space and `unit` when the unit is non-empty.
/// - A physical parameter (`physicalUnit` other than None, Kelvin or Dimensionless): three
///   significant digits with the SI prefix f, p, n, u, m, k, M or G that puts one to three digits
///   before the point, a space, the prefix and the unit's symbol: "4.70 kOhm", "47.0 nF",
///   "250 uA", "1.00 kHz", "0.00 V". Micro is written "u", ASCII, so every host shows it. Kelvin
///   and Dimensionless use the fixed-notation rule, with " K" after kelvins.
///
/// Digits. Let `increment` be the step spacing `|max - min| / (steps - 1)` for a stepped kind and
/// one thousandth of the range for a continuous one. The number of fraction digits is the
/// smallest `d` in [0, 6] with `10^-d <= increment`, plus one guard digit for a stepped kind
/// whose values are not all integers (so a five-step 0 .. 1 control shows "0.25", not "0.3").
/// Examples: 0 .. 1 linear -> "0.500"; 20 .. 20000 Hz -> "1000 Hz"; -60 .. 12 dB -> "-6.00 dB";
/// a 0 .. 127 discrete -> "64".
///
/// Rounding is HALF AWAY FROM ZERO at the last written digit (0.125 with two digits -> "0.13",
/// -0.125 -> "-0.13"), not the round-half-to-even of printf. A value that rounds to zero never
/// carries a minus sign. Magnitudes above 1e15 are clamped for display.
std::size_t format(const Spec& descriptor, float plain, char* out, std::size_t cap) noexcept;

/// Reads a plain value from `text` and writes it to `plainOut`, returning whether anything was
/// understood. `plainOut` is untouched on failure. Never allocates, never touches the locale.
///
/// What it accepts:
/// - Enum and Bool: one of `enumLabels`, compared case-insensitively and ignoring leading and
///   trailing whitespace; for Bool additionally "on"/"off", "true"/"false", "yes"/"no",
///   "enabled"/"disabled"; and, as a fallback, a number read as the step index for Enum
///   (clamped) or as zero/non-zero for Bool.
/// - Every other kind: an optionally signed decimal number with an optional fraction and an
///   optional `e` exponent ("440", "-6.5", ".5", "1e3"). Leading whitespace and any trailing
///   text (a unit, "%", stray characters) are ignored.
///
/// The result is clamped into the plain range and, for a stepped kind, snapped to the nearest
/// legal value, so `parse` can never produce a value `format` would not print back.
///
/// A physical parameter is stricter. After the number come optional spaces, an optional SI
/// prefix (f p n u m k M G, micro also as "µ" or "μ"; case matters, m is milli and M mega) and
/// an optional unit symbol: "4.7k", "4.7 kOhm", "47n", "47 nF", "1e-6", "250 µA", "1 kHz".
/// A symbol for another unit, or any other trailing text, is refused, and so is a value outside
/// the device range: `parse` returns false and leaves `plainOut` alone rather than clamping.
[[nodiscard]] bool parse(const Spec& descriptor, const char* text, float& plainOut) noexcept;

}  // namespace keel::params
