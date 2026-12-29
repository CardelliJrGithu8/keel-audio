// The umbrella header exposes the whole module and the framework bypass spec is well formed.

#include <keel/params/params.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstring>

namespace params = keel::params;

TEST_CASE("params umbrella header exposes the module")
{
    REQUIRE(std::strcmp(params::moduleName(), "params") == 0);

    static constexpr params::Id kMix = params::Id::of("smoke.mix");
    params::Table::Builder builder;
    builder.group("Main");
    builder.add(params::Spec{.id = kMix,
                             .name = "Mix",
                             .shortName = "Mix",
                             .unit = "",
                             .mapping = params::Mapping::linear(0.0f, 1.0f),
                             .defaultPlain = 0.5f,
                             .smoothing = {params::Smoothing::None, 0.0f},
                             .flags = params::Automatable});
    const params::Table table = builder.build();
    REQUIRE(table.size() == 1);
    REQUIRE(table.indexOf(kMix).has_value());
}

TEST_CASE("the framework bypass spec is valid and flagged as the bypass control")
{
    constexpr params::Spec bypass = params::frameworkBypassSpec();
    REQUIRE(params::isValid(bypass));
    REQUIRE(params::hasFlag(bypass, params::BypassParameter));
    REQUIRE(params::hasFlag(bypass, params::Hidden));
    REQUIRE(bypass.id == params::kBypassId);
    REQUIRE(bypass.mapping.kind == params::MappingKind::Bool);
}
