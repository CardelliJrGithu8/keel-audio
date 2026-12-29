#include <keel/params/table.hpp>

#include <keel/testing/realtime_check.hpp>
#include <keel/base/rt_guard.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <cstring>
#include <deque>
#include <limits>
#include <optional>
#include <string>
#include <vector>

// Contract under test: layout.h (build, lookup, groups, the duplicate and 32-bit collision
// guards) and the text conversion declared in descriptor.h. Both halves live here because
// `format`/`parse` and `Table::Builder` share the module's single translation unit.

namespace params = keel::params;
using keel::testing::RealtimeProbe;

namespace {

struct SilentViolations {
    SilentViolations()
    {
        keel::testing::RealtimeProbe::reset();
    }
    ~SilentViolations()
    {
        keel::testing::RealtimeProbe::reset();
    }
};

using AddResult = params::Table::Builder::AddResult;

constexpr const char* kShapeLabels[] = {"Sine", "Triangle", "Saw", "Square"};
constexpr const char* kBypassLabels[] = {"Bypassed", "Active"};

[[nodiscard]] params::Spec gainDescriptor()
{
    return params::Spec{params::Id::of("master.gain"),
                             "Master Gain",
                             "Gain",
                             "dB",
                             params::Mapping::linear(-60.0f, 12.0f),
                             0.0f,
                             {},
                             params::Automatable | params::Modulatable,
                             nullptr,
                             0,
                             1};
}

[[nodiscard]] params::Spec cutoffDescriptor()
{
    return params::Spec{params::Id::of("filter.cutoff"),
                             "Cutoff",
                             "Cut",
                             "Hz",
                             params::Mapping::logarithmic(20.0f, 20000.0f),
                             1000.0f,
                             {},
                             params::Automatable | params::Modulatable,
                             nullptr,
                             0,
                             1};
}

[[nodiscard]] params::Spec shapeDescriptor()
{
    return params::Spec{params::Id::of("lfo.shape"),
                             "LFO Shape",
                             "Shape",
                             "",
                             params::Mapping::enumerated(4),
                             0.0f,
                             {params::Smoothing::None, 0.0f},
                             params::Automatable,
                             kShapeLabels,
                             0,
                             1};
}

[[nodiscard]] params::Spec bypassDescriptor()
{
    return params::Spec{params::Id::of("master.bypass"),
                             "Bypass",
                             "Byp",
                             "",
                             params::Mapping::boolean(),
                             0.0f,
                             {params::Smoothing::None, 0.0f},
                             params::Automatable | params::BypassParameter,
                             kBypassLabels,
                             0,
                             1};
}

[[nodiscard]] params::Spec noteDescriptor()
{
    return params::Spec{params::Id::of("voice.note"),
                             "Note",
                             "Note",
                             "",
                             params::Mapping::discrete(0.0f, 127.0f, 128),
                             64.0f,
                             {params::Smoothing::None, 0.0f},
                             params::Automatable,
                             nullptr,
                             0,
                             1};
}

[[nodiscard]] params::Spec quarterDescriptor()
{
    return params::Spec{params::Id::of("fx.quarters"),
                             "Quarters",
                             "Qtr",
                             "",
                             params::Mapping::discrete(0.0f, 1.0f, 5),
                             0.5f,
                             {},
                             params::Automatable,
                             nullptr,
                             0,
                             1};
}

/// The layout used by most of the tests below: two groups, five parameters, every kind.
[[nodiscard]] params::Table makeLayout()
{
    params::Table::Builder builder;
    builder.group("Master").add(gainDescriptor()).add(bypassDescriptor());
    builder.group("Voice").add(cutoffDescriptor()).add(shapeDescriptor()).add(noteDescriptor());
    return builder.build();
}

/// Formats into a fixed buffer and returns what landed there.
[[nodiscard]] std::string formatted(const params::Spec& descriptor, float plain)
{
    char buffer[params::kMaxFormattedLength + 1] = {};
    const std::size_t needed = params::format(descriptor, plain, buffer, sizeof buffer);
    REQUIRE(needed <= params::kMaxFormattedLength);
    REQUIRE(std::strlen(buffer) == needed);
    return std::string(buffer);
}

}  // namespace

static_assert(params::kMaxParams == 1024);
static_assert(params::hasFlag(params::Spec{params::Id{}, "", "", "", {}, 0.0f, {},
                                               params::Automatable | params::Hidden, nullptr, 0, 1},
                             params::Hidden));
static_assert(!params::hasFlag(params::Spec{params::Id{}, "", "", "", {}, 0.0f, {},
                                                params::Automatable, nullptr, 0, 1},
                              params::Hidden));

// ------------------------------------------------------------------------------------------
// Building and reading.
// ------------------------------------------------------------------------------------------

TEST_CASE("Table preserves insertion order and stamps the current group")
{
    const params::Table layout = makeLayout();
    REQUIRE(layout.size() == 5);
    REQUIRE_FALSE(layout.empty());
    REQUIRE(layout.descriptors().size() == 5);

    REQUIRE(layout.at(0).id == params::Id::of("master.gain"));
    REQUIRE(layout.at(1).id == params::Id::of("master.bypass"));
    REQUIRE(layout.at(2).id == params::Id::of("filter.cutoff"));
    REQUIRE(layout.at(3).id == params::Id::of("lfo.shape"));
    REQUIRE(layout.at(4).id == params::Id::of("voice.note"));

    REQUIRE(layout.at(0).group == 0);
    REQUIRE(layout.at(1).group == 0);
    REQUIRE(layout.at(2).group == 1);
    REQUIRE(layout.at(3).group == 1);
    REQUIRE(layout.at(4).group == 1);

    REQUIRE(layout.groupNames().size() == 2);
    REQUIRE(std::string(layout.groupNames()[0]) == "Master");
    REQUIRE(std::string(layout.groupNames()[1]) == "Voice");
    REQUIRE(std::string(layout.groupName(0)) == "Master");
    REQUIRE(std::string(layout.groupName(1)) == "Voice");
    REQUIRE(std::string(layout.groupName(7)) == "");  // out of range is empty, never a crash

    // Every descriptor's group indexes groupNames().
    for (std::uint32_t i = 0; i < layout.size(); ++i) {
        REQUIRE(layout.at(i).group < layout.groupNames().size());
    }
    // The other fields survive the copy into the layout untouched.
    REQUIRE(std::string(layout.at(0).name) == "Master Gain");
    REQUIRE(std::string(layout.at(0).unit) == "dB");
    REQUIRE(layout.at(0).mapping.kind == params::MappingKind::Linear);
    REQUIRE(layout.at(2).mapping.kind == params::MappingKind::Log);
    REQUIRE(layout.at(3).enumLabels == kShapeLabels);
}

TEST_CASE("Table looks parameters up by id and by id text")
{
    const params::Table layout = makeLayout();
    for (std::uint32_t i = 0; i < layout.size(); ++i) {
        const params::Id id = layout.at(i).id;
        const std::optional<std::uint32_t> byId = layout.indexOf(id);
        REQUIRE(byId.has_value());
        REQUIRE(*byId == i);

        const std::optional<std::uint32_t> byText = layout.indexOf(std::string_view(id.text));
        REQUIRE(byText.has_value());
        REQUIRE(*byText == i);
    }
    REQUIRE_FALSE(layout.indexOf(params::Id::of("nope.missing")).has_value());
    REQUIRE_FALSE(layout.indexOf(std::string_view("nope.missing")).has_value());
    REQUIRE_FALSE(layout.indexOf(std::string_view("")).has_value());

    // A queried id whose hash collides with an entry but whose text differs must not resolve:
    // the builder can only reject collisions between its own entries, so lookup checks the text.
    params::Id impostor = params::Id::of("totally.different");
    impostor.hash = layout.at(0).id.hash;
    REQUIRE_FALSE(layout.indexOf(impostor).has_value());
}

TEST_CASE("Table lookup scales to a thousand parameters")
{
    // Also the practical check on the O(log n) claim: a linear scan of a sorted table would
    // still pass, but a broken binary search would not resolve every id.
    std::deque<std::string> storage;  // stable addresses: descriptors keep the pointer
    params::Table::Builder builder;
    constexpr int kCount = 1000;
    for (int i = 0; i < kCount; ++i) {
        storage.push_back("bulk.param." + std::to_string(i));
        params::Spec descriptor = gainDescriptor();
        descriptor.id = params::Id::fromText(storage.back().c_str());
        REQUIRE(builder.tryAdd(descriptor) == AddResult::Added);
    }
    const params::Table layout = builder.build();
    REQUIRE(layout.size() == static_cast<std::uint32_t>(kCount));

    for (int i = 0; i < kCount; ++i) {
        const std::string text = "bulk.param." + std::to_string(i);
        const std::optional<std::uint32_t> index = layout.indexOf(std::string_view(text));
        INFO("looking up " << text);
        REQUIRE(index.has_value());
        REQUIRE(*index == static_cast<std::uint32_t>(i));
    }
    REQUIRE_FALSE(layout.indexOf(std::string_view("bulk.param.1000")).has_value());
}

TEST_CASE("Table is empty until something is added")
{
    const params::Table empty;
    REQUIRE(empty.size() == 0);
    REQUIRE(empty.empty());
    REQUIRE(empty.descriptors().empty());
    REQUIRE(empty.groupNames().empty());
    REQUIRE_FALSE(empty.indexOf(params::Id::of("anything")).has_value());
    REQUIRE_FALSE(empty.indexOf(std::string_view("anything")).has_value());

    const params::Table builtEmpty = params::Table::Builder().build();
    REQUIRE(builtEmpty.size() == 0);
    REQUIRE(builtEmpty.groupNames().empty());
}

TEST_CASE("Table copies and moves without losing its lookup table")
{
    const params::Table original = makeLayout();
    const params::Table copied = original;                     // NOLINT(performance-unnecessary-copy)
    params::Table moveSource = makeLayout();
    const params::Table moved = std::move(moveSource);

    for (const params::Table* layout : {&copied, &moved}) {
        REQUIRE(layout->size() == 5);
        REQUIRE(layout->indexOf(params::Id::of("voice.note")).value() == 4);
        REQUIRE(layout->groupNames().size() == 2);
    }
}

// ------------------------------------------------------------------------------------------
// The guards. tryAdd reports instead of asserting, so the rejections are testable.
// ------------------------------------------------------------------------------------------

TEST_CASE("Table rejects a duplicate id and a colliding id hash separately")
{
    params::Table::Builder builder;
    REQUIRE(builder.tryAdd(gainDescriptor()) == AddResult::Added);
    REQUIRE(builder.size() == 1);
    REQUIRE(builder.contains(params::Id::of("master.gain")));
    REQUIRE_FALSE(builder.contains(params::Id::of("filter.cutoff")));

    // Same id text, added twice.
    REQUIRE(builder.tryAdd(gainDescriptor()) == AddResult::DuplicateId);
    // Same id text reached through a different pointer is still the same parameter.
    const std::string sameText = "master.gain";
    params::Spec rebuilt = cutoffDescriptor();
    rebuilt.id = params::Id::fromText(sameText.c_str());
    REQUIRE(builder.tryAdd(rebuilt) == AddResult::DuplicateId);

    // The real hazard: a DIFFERENT text whose 32 bits collide. Fabricated here because a
    // natural collision is what the guard exists to survive, not something to wait for.
    params::Spec collider = cutoffDescriptor();
    collider.id.hash = params::Id::of("master.gain").hash;
    REQUIRE(std::strcmp(collider.id.text, "master.gain") != 0);
    REQUIRE(collider.id.hash == gainDescriptor().id.hash);
    REQUIRE(builder.tryAdd(collider) == AddResult::HashCollision);

    REQUIRE(builder.size() == 1);  // nothing was added by any of the refusals
    const params::Table layout = builder.build();
    REQUIRE(layout.size() == 1);
}

TEST_CASE("Table rejects a malformed descriptor")
{
    params::Table::Builder builder;

    params::Spec emptyId = gainDescriptor();
    emptyId.id = params::Id{};
    REQUIRE(builder.tryAdd(emptyId) == AddResult::InvalidDescriptor);

    const std::string overlong(params::kMaxIdTextLength + 1, 'z');
    params::Spec longId = gainDescriptor();
    longId.id = params::Id::fromText(overlong.c_str());
    REQUIRE(builder.tryAdd(longId) == AddResult::InvalidDescriptor);

    params::Spec nullName = gainDescriptor();
    nullName.name = nullptr;
    REQUIRE(builder.tryAdd(nullName) == AddResult::InvalidDescriptor);

    params::Spec nullUnit = gainDescriptor();
    nullUnit.unit = nullptr;
    REQUIRE(builder.tryAdd(nullUnit) == AddResult::InvalidDescriptor);

    params::Spec badMapping = gainDescriptor();
    badMapping.mapping = params::Mapping::logarithmic(0.0f, 100.0f);  // min must be > 0
    REQUIRE(builder.tryAdd(badMapping) == AddResult::InvalidDescriptor);

    params::Spec defaultOutOfRange = gainDescriptor();
    defaultOutOfRange.defaultPlain = 100.0f;  // range is -60 .. 12
    REQUIRE(builder.tryAdd(defaultOutOfRange) == AddResult::InvalidDescriptor);

    params::Spec defaultNotFinite = gainDescriptor();
    defaultNotFinite.defaultPlain = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(builder.tryAdd(defaultNotFinite) == AddResult::InvalidDescriptor);

    params::Spec negativeSmoothing = gainDescriptor();
    negativeSmoothing.smoothing.seconds = -1.0f;
    REQUIRE(builder.tryAdd(negativeSmoothing) == AddResult::InvalidDescriptor);

    params::Spec enumWithoutLabels = shapeDescriptor();
    enumWithoutLabels.enumLabels = nullptr;
    REQUIRE(builder.tryAdd(enumWithoutLabels) == AddResult::InvalidDescriptor);

    const char* const holed[] = {"Sine", nullptr, "Saw", "Square"};
    params::Spec enumWithNullLabel = shapeDescriptor();
    enumWithNullLabel.enumLabels = holed;
    REQUIRE(builder.tryAdd(enumWithNullLabel) == AddResult::InvalidDescriptor);

    REQUIRE(builder.size() == 0);
    // ... and the well-formed original still goes in.
    REQUIRE(builder.tryAdd(gainDescriptor()) == AddResult::Added);
    REQUIRE(params::isValid(gainDescriptor()));
    REQUIRE(params::isValid(shapeDescriptor()));
    REQUIRE(params::isValid(bypassDescriptor()));
}

TEST_CASE("Table refuses to grow past kMaxParams")
{
    std::deque<std::string> storage;
    params::Table::Builder builder;
    for (std::uint32_t i = 0; i < params::kMaxParams; ++i) {
        storage.push_back("cap.param." + std::to_string(i));
        params::Spec descriptor = gainDescriptor();
        descriptor.id = params::Id::fromText(storage.back().c_str());
        INFO("adding " << storage.back());
        REQUIRE(builder.tryAdd(descriptor) == AddResult::Added);
    }
    REQUIRE(builder.size() == params::kMaxParams);

    storage.push_back("cap.param.overflow");
    params::Spec extra = gainDescriptor();
    extra.id = params::Id::fromText(storage.back().c_str());
    REQUIRE(builder.tryAdd(extra) == AddResult::Full);
    REQUIRE(builder.size() == params::kMaxParams);
    REQUIRE(builder.build().size() == params::kMaxParams);
}

TEST_CASE("Table groups are created on demand and reused by name")
{
    params::Table::Builder builder;
    REQUIRE(builder.groupCount() == 0);

    // Adding before any group() call creates the unnamed group 0.
    REQUIRE(builder.tryAdd(gainDescriptor()) == AddResult::Added);
    REQUIRE(builder.groupCount() == 1);

    builder.group("Filter");
    REQUIRE(builder.groupCount() == 2);
    REQUIRE(builder.tryAdd(cutoffDescriptor()) == AddResult::Added);

    builder.group("Filter");  // the same name returns to the same group
    REQUIRE(builder.groupCount() == 2);
    REQUIRE(builder.tryAdd(noteDescriptor()) == AddResult::Added);

    builder.group(nullptr);  // null means the unnamed group, which already exists as 0
    REQUIRE(builder.groupCount() == 2);
    REQUIRE(builder.tryAdd(bypassDescriptor()) == AddResult::Added);

    const params::Table layout = builder.build();
    REQUIRE(layout.groupNames().size() == 2);
    REQUIRE(std::string(layout.groupNames()[0]) == "");
    REQUIRE(std::string(layout.groupNames()[1]) == "Filter");
    REQUIRE(layout.at(0).group == 0);  // master.gain, before any group()
    REQUIRE(layout.at(1).group == 1);  // filter.cutoff
    REQUIRE(layout.at(2).group == 1);  // voice.note, back in Filter
    REQUIRE(layout.at(3).group == 0);  // master.bypass, in the unnamed group

    // The caller's own `group` field is overwritten by the builder's current group.
    params::Table::Builder other;
    params::Spec preset = gainDescriptor();
    preset.group = 41;
    other.group("Only").add(preset);
    REQUIRE(other.build().at(0).group == 0);
}

TEST_CASE("Table Builder stays usable after build")
{
    params::Table::Builder builder;
    builder.group("First").add(gainDescriptor());
    const params::Table small = builder.build();
    REQUIRE(small.size() == 1);

    builder.group("Second").add(cutoffDescriptor());
    const params::Table larger = builder.build();
    REQUIRE(larger.size() == 2);
    REQUIRE(small.size() == 1);  // the earlier layout is immutable and untouched
    REQUIRE(larger.groupNames().size() == 2);
}

// ------------------------------------------------------------------------------------------
// Spec helpers.
// ------------------------------------------------------------------------------------------

TEST_CASE("Spec default helpers clamp and snap")
{
    REQUIRE(params::defaultNormalized(gainDescriptor()) == 60.0f / 72.0f);
    // A continuous default is returned exactly, not perturbed by a normalized round trip.
    REQUIRE(params::defaultPlainSnapped(gainDescriptor()) == 0.0f);
    REQUIRE(params::defaultPlainSnapped(cutoffDescriptor()) == 1000.0f);

    // A stepped default snaps to a legal value.
    params::Spec offGrid = quarterDescriptor();
    offGrid.defaultPlain = 0.3f;
    REQUIRE(params::defaultPlainSnapped(offGrid) == 0.25f);
    REQUIRE(params::defaultNormalized(offGrid) == 0.25f);

    // An out-of-range default clamps rather than escaping the range.
    params::Spec tooHigh = gainDescriptor();
    tooHigh.defaultPlain = 1000.0f;
    REQUIRE(params::defaultNormalized(tooHigh) == 1.0f);
    REQUIRE(params::defaultPlainSnapped(tooHigh) == 12.0f);

    REQUIRE(params::hasFlag(gainDescriptor(), params::Modulatable));
    REQUIRE(params::hasFlag(gainDescriptor(), params::Automatable));
    REQUIRE_FALSE(params::hasFlag(gainDescriptor(), params::Hidden));
    REQUIRE(params::hasFlag(bypassDescriptor(), params::BypassParameter));
}

// ------------------------------------------------------------------------------------------
// Text conversion.
// ------------------------------------------------------------------------------------------

TEST_CASE("Spec text formats values with the documented digits and unit")
{
    const params::Spec unitless{params::Id::of("t.lin"), "L",  "L", "", params::Mapping::linear(0.0f, 1.0f),
                                     0.5f,                   {},   params::Automatable, nullptr, 0, 1};
    REQUIRE(formatted(unitless, 0.5f) == "0.500");
    REQUIRE(formatted(unitless, 0.1234f) == "0.123");
    REQUIRE(formatted(unitless, 0.0f) == "0.000");
    REQUIRE(formatted(unitless, 1.0f) == "1.000");
    REQUIRE(formatted(unitless, 5.0f) == "1.000");   // clamped into the range first
    REQUIRE(formatted(unitless, -5.0f) == "0.000");

    REQUIRE(formatted(cutoffDescriptor(), 1000.0f) == "1000 Hz");
    REQUIRE(formatted(cutoffDescriptor(), 20.0f) == "20 Hz");
    REQUIRE(formatted(cutoffDescriptor(), 20000.0f) == "20000 Hz");

    REQUIRE(formatted(gainDescriptor(), -6.0f) == "-6.00 dB");
    REQUIRE(formatted(gainDescriptor(), 0.0f) == "0.00 dB");
    REQUIRE(formatted(gainDescriptor(), 12.0f) == "12.00 dB");

    // Rounding is half away from zero, and a value that rounds to zero drops the sign.
    REQUIRE(formatted(gainDescriptor(), 0.125f) == "0.13 dB");
    REQUIRE(formatted(gainDescriptor(), -0.125f) == "-0.13 dB");
    REQUIRE(formatted(gainDescriptor(), -0.001f) == "0.00 dB");

    // Stepped kinds: integral values get no fraction digits, others get an exact one.
    REQUIRE(formatted(noteDescriptor(), 64.0f) == "64");
    REQUIRE(formatted(noteDescriptor(), 0.0f) == "0");
    REQUIRE(formatted(noteDescriptor(), 127.0f) == "127");
    REQUIRE(formatted(quarterDescriptor(), 0.25f) == "0.25");
    REQUIRE(formatted(quarterDescriptor(), 0.75f) == "0.75");

    // Enum and Bool format as labels and never carry a unit.
    REQUIRE(formatted(shapeDescriptor(), 0.0f) == "Sine");
    REQUIRE(formatted(shapeDescriptor(), 2.0f) == "Saw");
    REQUIRE(formatted(shapeDescriptor(), 3.0f) == "Square");
    REQUIRE(formatted(shapeDescriptor(), 99.0f) == "Square");  // clamped
    REQUIRE(formatted(bypassDescriptor(), 0.0f) == "Bypassed");
    REQUIRE(formatted(bypassDescriptor(), 1.0f) == "Active");

    // Without labels a Bool falls back to Off/On and an Enum to its index.
    params::Spec plainBool = bypassDescriptor();
    plainBool.enumLabels = nullptr;
    REQUIRE(formatted(plainBool, 0.0f) == "Off");
    REQUIRE(formatted(plainBool, 1.0f) == "On");
    params::Spec plainEnum = shapeDescriptor();
    plainEnum.enumLabels = nullptr;
    REQUIRE(formatted(plainEnum, 2.0f) == "2");

    // A non-finite value clamps to the bottom of the range rather than printing "nan".
    REQUIRE(formatted(gainDescriptor(), std::numeric_limits<float>::quiet_NaN()) == "-60.00 dB");
    REQUIRE(formatted(gainDescriptor(), std::numeric_limits<float>::infinity()) == "12.00 dB");
}

TEST_CASE("Spec text truncates instead of overflowing")
{
    char buffer[4] = {'x', 'x', 'x', 'x'};
    const std::size_t needed = params::format(cutoffDescriptor(), 1000.0f, buffer, sizeof buffer);
    REQUIRE(needed == 7);  // "1000 Hz"
    REQUIRE(std::string(buffer) == "100");
    REQUIRE(buffer[3] == '\0');

    // A zero capacity and a null buffer write nothing but still report the length.
    char untouched[2] = {'y', 'y'};
    REQUIRE(params::format(cutoffDescriptor(), 1000.0f, untouched, 0) == 7);
    REQUIRE(untouched[0] == 'y');
    REQUIRE(params::format(cutoffDescriptor(), 1000.0f, nullptr, 64) == 7);

    // One byte of capacity is just the terminator.
    char single[1] = {'z'};
    REQUIRE(params::format(cutoffDescriptor(), 1000.0f, single, 1) == 7);
    REQUIRE(single[0] == '\0');
}

TEST_CASE("Spec text parses numbers, labels and rubbish")
{
    float value = -1.0f;

    REQUIRE(params::parse(cutoffDescriptor(), "440", value));
    REQUIRE(value == 440.0f);
    REQUIRE(params::parse(cutoffDescriptor(), "  440 Hz  ", value));
    REQUIRE(value == 440.0f);
    REQUIRE(params::parse(cutoffDescriptor(), "1e3", value));
    REQUIRE(value == 1000.0f);
    REQUIRE(params::parse(cutoffDescriptor(), "+2.5e2", value));
    REQUIRE(value == 250.0f);
    REQUIRE(params::parse(gainDescriptor(), "-6.5 dB", value));
    REQUIRE(value == -6.5f);
    REQUIRE(params::parse(gainDescriptor(), ".5", value));
    REQUIRE(value == 0.5f);
    REQUIRE(params::parse(gainDescriptor(), "3.", value));
    REQUIRE(value == 3.0f);

    // Out-of-range input clamps; an absurd exponent cannot become an infinity.
    REQUIRE(params::parse(gainDescriptor(), "1e40", value));
    REQUIRE(value == 12.0f);
    REQUIRE(params::parse(gainDescriptor(), "-1e40", value));
    REQUIRE(value == -60.0f);
    REQUIRE(params::parse(gainDescriptor(), "-1e-400", value));
    REQUIRE(std::isfinite(value));

    // Stepped kinds snap to a legal value.
    REQUIRE(params::parse(quarterDescriptor(), "0.3", value));
    REQUIRE(value == 0.25f);
    REQUIRE(params::parse(noteDescriptor(), "63.7", value));
    REQUIRE(value == 64.0f);

    // Labels, case-insensitively and with surrounding whitespace.
    REQUIRE(params::parse(shapeDescriptor(), "Saw", value));
    REQUIRE(value == 2.0f);
    REQUIRE(params::parse(shapeDescriptor(), "  saw ", value));
    REQUIRE(value == 2.0f);
    REQUIRE(params::parse(shapeDescriptor(), "SQUARE", value));
    REQUIRE(value == 3.0f);
    REQUIRE(params::parse(shapeDescriptor(), "1", value));  // index fallback
    REQUIRE(value == 1.0f);
    REQUIRE(params::parse(shapeDescriptor(), "99", value));  // clamped to the last index
    REQUIRE(value == 3.0f);

    REQUIRE(params::parse(bypassDescriptor(), "Active", value));
    REQUIRE(value == 1.0f);
    REQUIRE(params::parse(bypassDescriptor(), "bypassed", value));
    REQUIRE(value == 0.0f);
    params::Spec plainBool = bypassDescriptor();
    plainBool.enumLabels = nullptr;
    REQUIRE(params::parse(plainBool, "on", value));
    REQUIRE(value == 1.0f);
    REQUIRE(params::parse(plainBool, "OFF", value));
    REQUIRE(value == 0.0f);
    REQUIRE(params::parse(plainBool, "true", value));
    REQUIRE(value == 1.0f);
    REQUIRE(params::parse(plainBool, "no", value));
    REQUIRE(value == 0.0f);
    REQUIRE(params::parse(plainBool, "1", value));
    REQUIRE(value == 1.0f);

    // Failure leaves the output alone.
    value = 123.0f;
    REQUIRE_FALSE(params::parse(cutoffDescriptor(), "abc", value));
    REQUIRE_FALSE(params::parse(cutoffDescriptor(), "", value));
    REQUIRE_FALSE(params::parse(cutoffDescriptor(), "   ", value));
    REQUIRE_FALSE(params::parse(cutoffDescriptor(), "Hz", value));
    REQUIRE_FALSE(params::parse(cutoffDescriptor(), nullptr, value));
    REQUIRE_FALSE(params::parse(shapeDescriptor(), "Trapezoid", value));
    REQUIRE(value == 123.0f);
}

TEST_CASE("Spec text round trips format through parse")
{
    const params::Spec cases[] = {gainDescriptor(),  cutoffDescriptor(), shapeDescriptor(),
                                       bypassDescriptor(), noteDescriptor(),  quarterDescriptor()};
    for (const params::Spec& descriptor : cases) {
        const double span = std::fabs(static_cast<double>(descriptor.mapping.maxPlain()) -
                                      static_cast<double>(descriptor.mapping.minPlain()));
        for (int i = 0; i <= 500; ++i) {
            const float normalized = static_cast<float>(static_cast<double>(i) / 500.0);
            const float plain = descriptor.mapping.toPlain(normalized);
            const std::string text = formatted(descriptor, plain);

            float parsed = 0.0f;
            INFO("descriptor " << descriptor.name << " formatted " << plain << " as \"" << text << "\"");
            REQUIRE(params::parse(descriptor, text.c_str(), parsed));
            if (descriptor.mapping.isStepped()) {
                // Stepped values print and read back exactly.
                REQUIRE(parsed == plain);
            } else {
                // A continuous value is only printed to the documented number of digits, so the
                // round trip is bounded by that resolution, not by float.
                REQUIRE(std::fabs(static_cast<double>(parsed) - static_cast<double>(plain)) <=
                        span * 1.0e-3);
            }
        }
    }
}

// ------------------------------------------------------------------------------------------
// Real-time safety of the audio-thread entry points.
// ------------------------------------------------------------------------------------------

TEST_CASE("Table lookup allocates nothing on the audio thread")
{
    SilentViolations silent;
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }

    // Everything that allocates happens before the scope opens.
    const params::Table layout = makeLayout();
    const params::Id ids[] = {params::Id::of("master.gain"), params::Id::of("master.bypass"),
                             params::Id::of("filter.cutoff"), params::Id::of("lfo.shape"),
                             params::Id::of("voice.note"), params::Id::of("absent.parameter")};

    std::uint32_t found = 0;
    std::uint32_t sizes = 0;
    float plainSum = 0.0f;
    {
        keel::testing::RealtimeProbe scope;
        sizes += layout.size();
        for (const params::Id& id : ids) {
            const std::optional<std::uint32_t> index = layout.indexOf(id);
            if (index.has_value()) {
                ++found;
                const params::Spec& descriptor = layout.at(*index);
                plainSum += descriptor.mapping.toPlain(0.5f);
                plainSum += static_cast<float>(descriptor.group);
            }
        }
        // The text overload is used by state loading, which is a message-thread path, but it
        // must be allocation free all the same.
        if (layout.indexOf(std::string_view("filter.cutoff")).has_value()) {
            ++found;
        }
        for (std::uint32_t i = 0; i < layout.size(); ++i) {
            plainSum += static_cast<float>(layout.at(i).addedInVersion);
        }
        static_cast<void>(layout.descriptors().size());
        static_cast<void>(layout.groupNames().size());
        static_cast<void>(layout.groupName(0));
    }
    REQUIRE(keel::testing::RealtimeProbe::violations() == 0);
    REQUIRE(found == 6);
    REQUIRE(sizes == 5);
    REQUIRE(std::isfinite(plainSum));
}
