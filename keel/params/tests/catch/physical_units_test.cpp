#include <keel/params/table.hpp>
#include <keel/params/value_store.hpp>

#include <keel/state/tree.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>

// Contract under test: parameters in physical units (KR-03 of the Electrical Abstractions work,
// 2026-12-10): PhysicalRange and physicalMapping (mapping.hpp), Spec::physicalUnit and its
// validation, display and parsing (spec.hpp), and the refusal of an out-of-range stored value on
// load (value_store.hpp).

namespace params = keel::params;
namespace base = keel::base;
namespace state = keel::state;
using params::PhysicalRange;
using params::PhysicalUnit;

namespace {

params::Spec physical(const char* id, PhysicalRange range, float defaultPlain)
{
    return params::Spec{.id = params::Id::fromText(id),
                        .name = id,
                        .mapping = params::physicalMapping(range),
                        .defaultPlain = defaultPlain,
                        .physicalUnit = range.unit};
}

std::string formatted(const params::Spec& spec, float plain)
{
    char text[params::kMaxFormattedLength + 1] = {};
    (void)params::format(spec, plain, text, sizeof(text));
    return text;
}

} // namespace

TEST_CASE("PhysicalRange::of is logarithmic for quantities that span decades", "[physical]")
{
    CHECK(PhysicalRange::of(100.0, 100e3, PhysicalUnit::Ohm).logarithmic);
    CHECK(PhysicalRange::of(1e-9, 10e-6, PhysicalUnit::Farad).logarithmic);
    CHECK(PhysicalRange::of(1e-6, 500e-6, PhysicalUnit::Ampere).logarithmic);
    CHECK(PhysicalRange::of(1e-3, 10.0, PhysicalUnit::Henry).logarithmic);
    CHECK_FALSE(PhysicalRange::of(-1e-3, 1e-3, PhysicalUnit::Ampere).logarithmic); // a signed current
    CHECK_FALSE(PhysicalRange::of(-5.0, 5.0, PhysicalUnit::Volt).logarithmic);
    CHECK_FALSE(PhysicalRange::of(20.0, 20e3, PhysicalUnit::Hertz).logarithmic);
    CHECK_FALSE(PhysicalRange::of(1.0, 2.0, PhysicalUnit::Dimensionless).logarithmic);
    CHECK(params::physicalMapping(PhysicalRange::of(100.0, 100e3, PhysicalUnit::Ohm)).kind == params::MappingKind::Log);
    CHECK(params::physicalMapping(PhysicalRange::of(-5.0, 5.0, PhysicalUnit::Volt)).kind == params::MappingKind::Linear);

    const params::Spec bias = physical("c.bias", PhysicalRange::of(1e-6, 500e-6, PhysicalUnit::Ampere), 50e-6f);
    const PhysicalRange back = params::physicalRangeOf(bias);
    CHECK(back.min == static_cast<double>(1e-6f));
    CHECK(back.max == static_cast<double>(500e-6f));
    CHECK(back.unit == PhysicalUnit::Ampere);
    CHECK(back.logarithmic);
    CHECK(std::string(params::physicalUnitName(PhysicalUnit::Ohm)) == "ohm");
    CHECK(std::string(params::physicalUnitSymbol(PhysicalUnit::Ohm)) == "Ohm");
}

TEST_CASE("A physical descriptor must be continuous, ascending and carry its unit in physicalUnit only", "[physical]")
{
    const params::Spec good = physical("c.r", PhysicalRange::of(100.0, 100e3, PhysicalUnit::Ohm), 10e3f);
    CHECK(params::isValid(good));
    CHECK(params::isValid(physical("c.n", PhysicalRange::of(1.0, 2.0, PhysicalUnit::Dimensionless), 1.5f)));

    params::Spec skewed = good;
    skewed.mapping = params::Mapping::skewed(100.0f, 100e3f, 0.5f);
    CHECK_FALSE(params::isValid(skewed));
    params::Spec stepped = good;
    stepped.mapping = params::Mapping::discrete(100.0f, 1000.0f, 10);
    stepped.defaultPlain = 100.0f;
    CHECK_FALSE(params::isValid(stepped));
    params::Spec reversed = good;
    reversed.mapping = params::Mapping::logarithmic(100e3f, 100.0f);
    CHECK_FALSE(params::isValid(reversed));
    params::Spec doubled = good;
    doubled.unit = "Ohm";
    CHECK_FALSE(params::isValid(doubled));
    params::Spec unknown = good;
    unknown.physicalUnit = static_cast<PhysicalUnit>(42);
    CHECK_FALSE(params::isValid(unknown));

    params::Table::Builder builder;
    CHECK(builder.tryAdd(good) == params::Table::Builder::AddResult::Added);
    CHECK(builder.tryAdd(skewed) == params::Table::Builder::AddResult::InvalidDescriptor);
}

TEST_CASE("A physical value is displayed with an SI prefix and three significant digits", "[physical]")
{
    const params::Spec ohm = physical("c.r", PhysicalRange::of(1.0, 10e6, PhysicalUnit::Ohm), 10e3f);
    const params::Spec farad = physical("c.c", PhysicalRange::of(1e-15, 1.0, PhysicalUnit::Farad), 1e-9f);
    const params::Spec amp = physical("c.i", PhysicalRange::of(1e-6, 500e-6, PhysicalUnit::Ampere), 50e-6f);
    const params::Spec hertz = physical("c.f", PhysicalRange::of(20.0, 20e3, PhysicalUnit::Hertz), 1e3f);
    const params::Spec volt = physical("c.v", PhysicalRange::of(-5.0, 5.0, PhysicalUnit::Volt), 0.0f);
    const params::Spec kelvin = physical("c.t", PhysicalRange::of(200.0, 400.0, PhysicalUnit::Kelvin), 300.0f);
    const params::Spec emission = physical("c.n", PhysicalRange::of(1.0, 2.0, PhysicalUnit::Dimensionless), 1.5f);

    CHECK(formatted(ohm, 4700.0f) == "4.70 kOhm");
    CHECK(formatted(ohm, 999.6f) == "1.00 kOhm"); // rounding carries into the next prefix
    CHECK(formatted(ohm, 1e6f) == "1.00 MOhm");
    CHECK(formatted(ohm, 1.0f) == "1.00 Ohm");
    CHECK(formatted(ohm, 330.0f) == "330 Ohm");
    CHECK(formatted(farad, 4.7e-8f) == "47.0 nF");
    CHECK(formatted(farad, 1e-15f) == "1.00 fF");
    CHECK(formatted(farad, 2.2e-12f) == "2.20 pF");
    CHECK(formatted(farad, 0.001f) == "1.00 mF");
    CHECK(formatted(amp, 250e-6f) == "250 uA");
    CHECK(formatted(amp, 1e-6f) == "1.00 uA");
    CHECK(formatted(hertz, 1000.0f) == "1.00 kHz");
    CHECK(formatted(hertz, 440.0f) == "440 Hz");
    CHECK(formatted(hertz, 20.0f) == "20.0 Hz");
    CHECK(formatted(volt, 0.0f) == "0.00 V");
    CHECK(formatted(volt, -2.5f) == "-2.50 V");
    CHECK(formatted(volt, 0.0123f) == "12.3 mV");
    CHECK(formatted(kelvin, 300.0f) == "300.0 K");
    CHECK(formatted(emission, 1.5f) == "1.500");
    // The display stays clamped like every other: a stored value is always in range anyway.
    CHECK(formatted(amp, 1.0f) == "500 uA");
}

TEST_CASE("A physical value parses with an SI prefix and refuses what it cannot hold", "[physical]")
{
    const params::Spec ohm = physical("c.r", PhysicalRange::of(1.0, 100e3, PhysicalUnit::Ohm), 10e3f);
    const params::Spec farad = physical("c.c", PhysicalRange::of(1e-15, 1.0, PhysicalUnit::Farad), 1e-9f);
    const params::Spec amp = physical("c.i", PhysicalRange::of(1e-6, 500e-6, PhysicalUnit::Ampere), 50e-6f);
    const params::Spec kelvin = physical("c.t", PhysicalRange::of(200.0, 400.0, PhysicalUnit::Kelvin), 300.0f);
    const params::Spec emission = physical("c.n", PhysicalRange::of(1.0, 2.0, PhysicalUnit::Dimensionless), 1.5f);
    const auto reads = [](const params::Spec& spec, const char* text, double expected) {
        float value = -1.0f;
        const bool ok = params::parse(spec, text, value);
        INFO(text << " -> " << value);
        return ok && std::fabs(static_cast<double>(value) - expected) <= 1e-6 * std::fabs(expected);
    };
    const auto refuses = [](const params::Spec& spec, const char* text) {
        float value = -1.0f;
        const bool ok = params::parse(spec, text, value);
        INFO(text << " -> " << value);
        return !ok && value == -1.0f; // untouched
    };

    const params::Spec wide = physical("c.w", PhysicalRange::of(1e-3, 10e6, PhysicalUnit::Ohm), 1e3f);
    CHECK(reads(wide, "2.2M", 2.2e6));              // M is mega
    CHECK(reads(wide, "2.2 MOhm", 2.2e6));
    CHECK(reads(wide, "2.2 m", 2.2e-3));            // m is milli
    CHECK(reads(wide, "2.2 G", 2.2e9) == false);    // giga, above the range
    CHECK(reads(ohm, "4.7k", 4700.0));
    CHECK(reads(ohm, "4.7 kOhm", 4700.0));
    CHECK(reads(ohm, "4.7kohm", 4700.0));
    CHECK(reads(ohm, "4700", 4700.0));
    CHECK(reads(ohm, "4.7e3 Ohms", 4700.0));
    CHECK(reads(ohm, "4.7 k\xCE\xA9", 4700.0));     // Greek capital omega
    CHECK(reads(ohm, "4.7 k\xE2\x84\xA6", 4700.0)); // the ohm sign
    CHECK(reads(ohm, "  100 Ohm  ", 100.0));
    CHECK(reads(farad, "47n", 4.7e-8));
    CHECK(reads(farad, "47 nF", 4.7e-8));
    CHECK(reads(farad, "10 \xC2\xB5" "F", 10e-6));  // micro sign
    CHECK(reads(farad, "10 \xCE\xBC" "F", 10e-6));  // Greek mu
    CHECK(reads(farad, "10u", 10e-6));
    CHECK(reads(farad, "1 F", 1.0));                // F is farad
    CHECK(reads(farad, "1 f", 1e-15));              // f is femto
    CHECK(reads(farad, "1 mF", 1e-3));              // m is milli
    CHECK(reads(amp, "250 uA", 250e-6));
    CHECK(reads(amp, "0.00025", 250e-6));
    CHECK(reads(amp, "500u", 500e-6));              // the bound itself
    CHECK(reads(amp, "1u", 1e-6));
    CHECK(reads(kelvin, "300 K", 300.0));
    CHECK(reads(emission, "1.25", 1.25));

    CHECK(refuses(ohm, "1 MOhm"));      // above the device range: refused, not clamped to 100 kOhm
    CHECK(refuses(ohm, "0.5"));         // below it
    CHECK(refuses(ohm, "1 m"));         // m is milli, M mega
    CHECK(refuses(ohm, "4.7 kF"));      // another unit's symbol
    CHECK(refuses(ohm, "4.7 kOhmx"));   // stray text
    CHECK(refuses(ohm, "4.7 dB"));
    CHECK(refuses(ohm, "abc"));
    CHECK(refuses(ohm, "1e300"));
    CHECK(refuses(amp, "1 mA"));
    CHECK(refuses(amp, "501u"));
    CHECK(refuses(kelvin, "0.3 kK"));   // kelvins take no prefix
    CHECK(refuses(kelvin, "300 k"));
    CHECK(refuses(emission, "1.5 V"));
    CHECK(refuses(emission, "1.5k"));

    // Every displayed value reads back to within its three significant digits.
    for (const float value : {1.0f, 4.7f, 33.0f, 470.0f, 999.0f, 4700.0f, 47e3f, 100e3f}) {
        float back = 0.0f;
        REQUIRE(params::parse(ohm, formatted(ohm, value).c_str(), back));
        CHECK(std::fabs(back - value) <= 5e-3f * value);
    }

    // An ordinary parameter is unchanged: it ignores trailing text and clamps.
    const params::Spec plainHz{.id = params::Id::of("c.hz"), .name = "Hz", .unit = "Hz",
                               .mapping = params::Mapping::logarithmic(20.0f, 20000.0f), .defaultPlain = 1000.0f};
    float clamped = 0.0f;
    CHECK(params::parse(plainHz, "1 MHz", clamped));
    CHECK(clamped == 20.0f); // the number alone, 1, clamped up to 20 Hz: it knows no prefixes
}

TEST_CASE("A preset value outside a device range is refused, reported, and the parameter takes its default", "[physical]")
{
    params::Table::Builder builder;
    builder.add(physical("c.r", PhysicalRange::of(100.0, 100e3, PhysicalUnit::Ohm), 10e3f));
    builder.add(physical("c.bias", PhysicalRange::of(1e-6, 500e-6, PhysicalUnit::Ampere), 50e-6f));
    builder.add(physical("c.v", PhysicalRange::of(-5.0, 5.0, PhysicalUnit::Volt), 1.0f));
    builder.add(params::Spec{.id = params::Id::of("c.gain"), .name = "Gain", .unit = "dB",
                             .mapping = params::Mapping::linear(-60.0f, 12.0f), .defaultPlain = 0.0f});
    const params::Table table = builder.build();
    const base::NonRealtime nrt;

    SECTION("in range: applied as stored, bounds included")
    {
        state::Tree tree;
        tree.set("c.r", 4700.0);
        tree.set("c.bias", 0.0005); // a hand-written bound, a hair above 500e-6f in double
        tree.set("c.v", -5.0);
        tree.set("c.gain", -6.0);
        params::ValueStore store(nrt, table);
        params::ValueStore::LoadReport report;
        REQUIRE(store.loadFrom(tree, &report).ok());
        CHECK(report.refused == 0u);
        CHECK(report.refusedKeys.empty());
        CHECK(report.applied == 4u);
        CHECK(store.get(0) == 4700.0f);
        CHECK(store.get(1) == 500e-6f);
        CHECK(store.get(2) == -5.0f);
    }
    SECTION("outside: refused, named, defaulted; an ordinary parameter still clamps")
    {
        state::Tree tree;
        tree.set("c.r", 4700.0);
        tree.set("c.bias", 1e-3);                                   // 1 mA against 500 uA
        tree.set("c.v", std::numeric_limits<double>::quiet_NaN()); // not a number is not in range
        tree.set("c.gain", 100.0);                                  // an ordinary parameter: clamped
        params::ValueStore store(nrt, table);
        store.set(1, 200e-6f);
        params::ValueStore::LoadReport report;
        REQUIRE(store.loadFrom(tree, &report).ok());
        CHECK(report.refused == 2u);
        REQUIRE(report.refusedKeys.size() == 2u);
        CHECK(report.refusedKeys[0] == "c.bias");
        CHECK(report.refusedKeys[1] == "c.v");
        CHECK(report.clamped == 1u);
        CHECK(store.get(0) == 4700.0f);
        CHECK(store.get(1) == 50e-6f); // the default, not 500 uA and not the 200 uA it held
        CHECK(store.get(2) == 1.0f);
        CHECK(store.get(3) == 12.0f);
    }
    SECTION("an integer preset value is checked too")
    {
        state::Tree tree;
        tree.set("c.r", std::int64_t{1000000});
        params::ValueStore store(nrt, table);
        params::ValueStore::LoadReport report;
        REQUIRE(store.loadFrom(tree, &report).ok());
        CHECK(report.refused == 1u);
        CHECK(store.get(0) == 10e3f);
    }
    SECTION("a saved store round trips without a refusal")
    {
        params::ValueStore saved(nrt, table);
        saved.set(0, 220.0f);
        saved.set(1, 1e-6f);
        state::Tree tree;
        saved.saveTo(tree);
        params::ValueStore loaded(nrt, table);
        params::ValueStore::LoadReport report;
        REQUIRE(loaded.loadFrom(tree, &report).ok());
        CHECK(report.refused == 0u);
        CHECK(loaded.get(0) == 220.0f);
        CHECK(loaded.get(1) == 1e-6f);
    }
}
