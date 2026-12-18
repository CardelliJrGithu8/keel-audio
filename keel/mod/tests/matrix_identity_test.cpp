// A modulation connection names its destination parameter, so inserting a parameter in a later
// version of a product does not re-point every saved routing at the neighbouring control. The
// ordinal is still written beside the name, so a file stays readable by a build that predates it,
// and a file that predates the name still loads by ordinal.

#include <keel/mod/matrix.hpp>
#include <keel/params/table.hpp>
#include <keel/state/tree.hpp>
#include <keel/testing/test.hpp>

#include <cstdint>
#include <optional>
#include <string>

using namespace keel;

namespace {

params::Spec knob(params::Id id, const char* name) {
    return params::Spec{.id = id,
                        .name = name,
                        .shortName = name,
                        .unit = "",
                        .mapping = params::Mapping::linear(0.0f, 1.0f),
                        .defaultPlain = 0.5f,
                        .smoothing = {params::Smoothing::None, 0.0f},
                        .flags = params::Automatable | params::Modulatable};
}

/// Version one of a product: cutoff, then resonance.
const params::Table& version1() {
    static const params::Table kTable = [] {
        params::Table::Builder builder;
        builder.group("Filter");
        builder.add(knob(params::Id::of("p.cutoff"), "Cutoff"));
        builder.add(knob(params::Id::of("p.resonance"), "Resonance"));
        return builder.build();
    }();
    return kTable;
}

/// Version two, with a parameter inserted in front of them both: every ordinal has moved.
const params::Table& version2() {
    static const params::Table kTable = [] {
        params::Table::Builder builder;
        builder.group("Filter");
        builder.add(knob(params::Id::of("p.drive"), "Drive"));
        builder.add(knob(params::Id::of("p.cutoff"), "Cutoff"));
        builder.add(knob(params::Id::of("p.resonance"), "Resonance"));
        return builder.build();
    }();
    return kTable;
}

} // namespace

KEEL_TEST(mod_matrix_connections_name_their_destination) {
    // A routing to Resonance, saved by version one.
    mod::Matrix matrix;
    const base::Result<std::uint32_t> source = matrix.addSource(mod::SourceSpec::lfo("LFO", mod::LfoShape::Sine, 2.0f));
    KEEL_REQUIRE(source.ok());
    const std::optional<std::uint32_t> resonance = version1().indexOf("p.resonance");
    KEEL_REQUIRE(resonance.has_value());
    KEEL_REQUIRE(matrix.addConnection(mod::Connection{.source = source.value(), .destination = *resonance, .depth = 0.25f}).ok());

    state::Tree saved;
    matrix.save(saved, &version1());

    // The name is written, and so is the position it had.
    const state::Tree* list = saved.findChild("connections");
    KEEL_REQUIRE(list != nullptr);
    const state::Tree* first = list->findChild("0");
    KEEL_REQUIRE(first != nullptr);
    KEEL_CHECK(first->get<std::string>("destinationId", std::string()) == "p.resonance");
    KEEL_CHECK_EQ(first->get<std::int64_t>("destination", -1), static_cast<std::int64_t>(*resonance));

    // Version two inserted a parameter in front. Read by name the routing still points at
    // Resonance; read by position it would have landed on Cutoff.
    mod::Matrix later;
    KEEL_REQUIRE(later.load(saved, &version2()).ok());
    KEEL_REQUIRE_EQ(later.connections().size(), std::size_t{1});
    const std::optional<std::uint32_t> wanted = version2().indexOf("p.resonance");
    KEEL_REQUIRE(wanted.has_value());
    KEEL_CHECK_EQ(later.connections()[0].destination, *wanted);
    KEEL_CHECK(*wanted != *resonance); // the position really did move
    KEEL_CHECK_NEAR(later.connections()[0].depth, 0.25f, 1e-6f);

    // A product that hands over no table falls back to the ordinal, which is all a file written
    // before the name had.
    mod::Matrix positional;
    KEEL_REQUIRE(positional.load(saved).ok());
    KEEL_REQUIRE_EQ(positional.connections().size(), std::size_t{1});
    KEEL_CHECK_EQ(positional.connections()[0].destination, *resonance);

    // A file naming a parameter this product does not have is refused, rather than pointed at
    // whatever happens to sit at that ordinal.
    state::Tree foreign = saved;
    foreign.child("connections").child("0").set("destinationId", std::string("p.nothing"));
    mod::Matrix refused;
    const base::Status status = refused.load(foreign, &version2());
    KEEL_CHECK_FALSE(status.ok());
    KEEL_CHECK(status.error().is(base::BaseError::Corrupt));

    // And a file from before the name loads by ordinal even when a table is given.
    state::Tree old = saved;
    old.child("connections").child("0").erase("destinationId");
    mod::Matrix legacy;
    KEEL_REQUIRE(legacy.load(old, &version2()).ok());
    KEEL_REQUIRE_EQ(legacy.connections().size(), std::size_t{1});
    KEEL_CHECK_EQ(legacy.connections()[0].destination, *resonance);
}
