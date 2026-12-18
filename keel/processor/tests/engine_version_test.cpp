// Engine versions (docs/adr/0054-engine-versions.md): a product's DSP version is stored with its state
// and belongs to it. Every load restores its state's version, a project's, a duplicate's, an undo
// step's and a preset's alike; a state that names none plays on 1; a version the build does not play
// is refused before anything changes; and the model is told with the state it loads, so the next block
// plays the new version. Asked for by High Wired Nerves and the DSP roadmap session on 2026-10-03, for
// the owner's option B.

#include <keel/processor/history.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/engine_model.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/testing/test.hpp>

#include <cstdint>
#include <cstdio>
#include <span>

using namespace keel;
using namespace keel::processor;
using keel::base::BaseError;
using keel::base::NonRealtime;
using keel::processor::testing::EngineModel;
using keel::processor::testing::GainModel;
using keel::processor::testing::Host;
using keel::processor::testing::VersionedModel;

namespace {

constexpr double kRate = 48000.0;
constexpr Frames kMax = 64;
constexpr StateContext kContexts[] = {StateContext::Project, StateContext::Duplicate, StateContext::Preset,
                                      StateContext::Undo};

/// What one block plays for an input of ones: the gain divided by the version the model plays, or -1
/// when the block did not run.
float level(Host& host) {
    audio::View<float> in = host.input();
    for (std::uint32_t c = 0; c < in.numChannels(); ++c) {
        for (Frames f = 0; f < kMax; ++f) {
            in.data(c)[f] = 1.0f;
        }
    }
    if (host.process(kMax, 0) != ProcessStatus::Continue) {
        return -1.0f;
    }
    return host.output().data(0)[kMax - 1];
}

/// `instance`'s state as `context` writes it.
state::Tree saved(const Instance& instance, StateContext context) {
    state::Tree tree;
    instance.save(tree, context);
    return tree;
}

/// The version a saved state names; 0 when it names none.
std::int64_t named(const state::Tree& tree) { return tree.get<std::int64_t>("engineVersion", 0); }

} // namespace

KEEL_TEST(processor_a_fresh_instance_plays_the_current_engine_version_and_saves_it_in_every_context) {
    const NonRealtime nrt;
    Host host(nrt, Instance::create<EngineModel>(nrt, nullHostLink()));
    Instance& instance = host.instance();
    EngineModel* model = instance.modelAs<EngineModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_CHECK_EQ(instance.engine(), 2u);
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    KEEL_CHECK_EQ(model->configuredEngine(), 2u);
    KEEL_CHECK_EQ(instance.configuration().engine, 2u);
    KEEL_CHECK_NEAR(level(host), 0.5f, 1e-6f);
    for (const StateContext context : kContexts) {
        KEEL_CHECK_EQ(named(saved(instance, context)), std::int64_t{2});
    }
}

KEEL_TEST(processor_a_state_that_names_no_engine_version_plays_on_version_1) {
    const NonRealtime nrt;
    Host host(nrt, Instance::create<EngineModel>(nrt, nullHostLink()));
    Instance& instance = host.instance();
    EngineModel* model = instance.modelAs<EngineModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());

    // A state saved before the product had engine versions: all of it, and no version.
    state::Tree old = saved(instance, StateContext::Project);
    old.erase("engineVersion");
    KEEL_REQUIRE(instance.load(old, StateContext::Project).ok());
    KEEL_CHECK_EQ(instance.engine(), 1u);
    KEEL_CHECK_EQ(model->loadedEngine(), 1u);
    KEEL_CHECK_NEAR(level(host), 1.0f, 1e-6f);

    // It saves as it came, naming none, and a configure that follows starts the model on it.
    KEEL_CHECK(!saved(instance, StateContext::Project).has("engineVersion"));
    KEEL_REQUIRE(host.configure(kRate, kMax * 2).ok());
    KEEL_CHECK_EQ(model->configuredEngine(), 1u);
    KEEL_CHECK_NEAR(level(host), 1.0f, 1e-6f);
}

KEEL_TEST(processor_every_load_restores_its_state_s_engine_version_and_the_next_block_plays_it) {
    const NonRealtime nrt;
    for (const StateContext context : kContexts) {
        // A sound kept on version 1 goes to an instance playing 2, then one kept on 2 comes back.
        Host from(nrt, Instance::create<EngineModel>(nrt, nullHostLink()));
        KEEL_REQUIRE(from.instance().changeEngine(1).ok());
        Host to(nrt, Instance::create<EngineModel>(nrt, nullHostLink()));
        KEEL_REQUIRE(to.configure(kRate, kMax).ok());
        EngineModel* model = to.instance().modelAs<EngineModel>();
        KEEL_REQUIRE(model != nullptr);
        KEEL_CHECK_NEAR(level(to), 0.5f, 1e-6f);

        KEEL_REQUIRE(to.instance().load(saved(from.instance(), context), context).ok());
        KEEL_CHECK_EQ(to.instance().engine(), 1u);
        KEEL_CHECK_EQ(to.instance().configuration().engine, 1u);
        KEEL_CHECK_EQ(model->loadedEngine(), 1u);
        KEEL_CHECK_NEAR(level(to), 1.0f, 1e-6f);

        KEEL_REQUIRE(from.instance().changeEngine(2).ok());
        KEEL_REQUIRE(to.instance().load(saved(from.instance(), context), context).ok());
        KEEL_CHECK_EQ(to.instance().engine(), 2u);
        KEEL_CHECK_EQ(model->loadedEngine(), 2u);
        KEEL_CHECK_NEAR(level(to), 0.5f, 1e-6f);
    }
}

KEEL_TEST(processor_an_engine_version_the_build_does_not_play_is_refused_before_anything_changes) {
    const NonRealtime nrt;
    Host host(nrt, Instance::create<EngineModel>(nrt, nullHostLink()));
    Instance& instance = host.instance();
    EngineModel* model = instance.modelAs<EngineModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    const std::uint32_t gain = instance.parameters().indexOf(GainModel::kGainId).value_or(0);

    // Every state below would also set the gain to 0.25, so a refusal that came too late would show.
    instance.values().set(gain, 0.25f);
    const state::Tree quarter = saved(instance, StateContext::Project);
    instance.values().set(gain, 1.0f);
    const std::uint32_t loads = model->engineLoads();

    struct Case {
        state::Value version;
        BaseError refusal;
    };
    const Case cases[] = {{state::Value(3), BaseError::VersionTooNew}, {state::Value(0), BaseError::Corrupt},
                          {state::Value(-1), BaseError::Corrupt},      {state::Value("2"), BaseError::Corrupt},
                          {state::Value(2.0), BaseError::Corrupt}};
    for (const Case& c : cases) {
        state::Tree refused = quarter;
        refused.setValue("engineVersion", c.version);
        for (const StateContext context : kContexts) {
            KEEL_CHECK(instance.load(refused, context).error().is(c.refusal));
        }
    }
    KEEL_CHECK_EQ(model->engineLoads(), loads);
    KEEL_CHECK_EQ(instance.engine(), 2u);
    KEEL_CHECK_NEAR(instance.values().get(gain), 1.0f, 1e-6f);
    KEEL_CHECK_NEAR(level(host), 0.5f, 1e-6f);

    KEEL_CHECK(instance.changeEngine(3).error().is(BaseError::VersionTooNew));
    KEEL_CHECK(instance.changeEngine(0).error().is(BaseError::Corrupt));
    KEEL_CHECK_EQ(model->engineLoads(), loads);
    KEEL_CHECK_EQ(instance.engine(), 2u);
}

KEEL_TEST(processor_a_state_on_a_retired_engine_version_is_refused) {
    using Retired = VersionedModel<3, 2>; // version 1 retired on the owner's word
    const NonRealtime nrt;
    Host host(nrt, Instance::create<Retired>(nrt, nullHostLink()));
    Instance& instance = host.instance();
    KEEL_CHECK_EQ(instance.engine(), 3u);
    state::Tree state = saved(instance, StateContext::Project);

    state.erase("engineVersion"); // saved before engine versions, so on version 1
    KEEL_CHECK(instance.load(state, StateContext::Project).error().is(BaseError::Unsupported));
    state.set("engineVersion", 1);
    KEEL_CHECK(instance.load(state, StateContext::Preset).error().is(BaseError::Unsupported));
    KEEL_CHECK(instance.changeEngine(1).error().is(BaseError::Unsupported));
    KEEL_CHECK_EQ(instance.engine(), 3u);

    state.set("engineVersion", 2);
    KEEL_REQUIRE(instance.load(state, StateContext::Project).ok());
    KEEL_CHECK_EQ(instance.engine(), 2u);
}

KEEL_TEST(processor_a_load_the_model_refuses_keeps_the_engine_version) {
    const NonRealtime nrt;
    Host host(nrt, Instance::create<EngineModel>(nrt, nullHostLink()));
    Instance& instance = host.instance();
    EngineModel* model = instance.modelAs<EngineModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    state::Tree onOne = saved(instance, StateContext::Project);
    onOne.erase("engineVersion");

    model->refuseNextLoad();
    KEEL_CHECK(!instance.load(onOne, StateContext::Project).ok());
    model->refuseNextLoad();
    KEEL_CHECK(!instance.changeEngine(1).ok());
    KEEL_CHECK_EQ(instance.engine(), 2u);
    KEEL_CHECK_EQ(model->playing(), 2u);
    KEEL_CHECK_EQ(named(saved(instance, StateContext::Project)), std::int64_t{2});
    KEEL_CHECK_NEAR(level(host), 0.5f, 1e-6f);
}

KEEL_TEST(processor_moving_a_sound_to_another_engine_version_keeps_the_sound_and_is_one_step_to_undo) {
    const NonRealtime nrt;
    Host host(nrt, Instance::create<EngineModel>(nrt, nullHostLink()));
    Instance& instance = host.instance();
    EngineModel* model = instance.modelAs<EngineModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    const std::uint32_t gain = instance.parameters().indexOf(GainModel::kGainId).value_or(0);
    instance.values().set(gain, 0.5f);
    KEEL_CHECK_NEAR(level(host), 0.25f, 1e-6f); // 0.5 on version 2

    History history(instance);
    const std::uint32_t loads = model->engineLoads();
    {
        History::Edit edit = history.edit("Move to engine 1");
        KEEL_REQUIRE(instance.changeEngine(1).ok());
        KEEL_CHECK(edit.commit());
    }
    KEEL_CHECK_EQ(instance.engine(), 1u);
    KEEL_CHECK_EQ(model->engineLoads(), loads + 1); // its own state, handed back with the new version
    KEEL_CHECK(model->loadedContext() == StateContext::Undo);
    KEEL_CHECK_NEAR(instance.values().get(gain), 0.5f, 1e-6f);
    KEEL_CHECK_NEAR(level(host), 0.5f, 1e-6f); // 0.5 on version 1
    KEEL_CHECK_EQ(history.undoDepth(), std::size_t{1});
    KEEL_CHECK(history.undoKind() == History::StepKind::State);

    KEEL_REQUIRE(history.undo());
    KEEL_CHECK_EQ(instance.engine(), 2u);
    KEEL_CHECK_NEAR(level(host), 0.25f, 1e-6f);
    KEEL_REQUIRE(history.redo());
    KEEL_CHECK_EQ(instance.engine(), 1u);
    KEEL_CHECK_NEAR(level(host), 0.5f, 1e-6f);

    // The version it already plays: nothing to load and nothing to record.
    const std::uint32_t settled = model->engineLoads();
    KEEL_REQUIRE(instance.changeEngine(1).ok());
    KEEL_CHECK_EQ(model->engineLoads(), settled);
}

namespace {

/// A product whose version 2 ramps its parameters by the exact law and whose version 1 keeps the
/// summed one (Spec::engine.exactRampsFrom).
class ExactFromTwo : public EngineModel {
public:
    [[nodiscard]] static const Spec& spec() {
        static const Spec kSpec = [] {
            Spec spec = EngineModel::spec();
            spec.id = "org.keel.testing.exact-from-two";
            spec.engine.exactRampsFrom = 2;
            return spec;
        }();
        return kSpec;
    }
};

} // namespace

KEEL_TEST(processor_the_parameter_ramps_take_the_law_of_the_engine_version_the_state_plays_on) {
    // The framework's own share of an engine version (2026-11-12): linearly smoothed parameters ramp by
    // the exact law from the version a product names, and by the summed one before it - so a sound
    // saved on an older version keeps the ramps it was made with, and every load brings its law with it.
    const NonRealtime nrt;
    KEEL_CHECK(!EngineVersions{}.rampsExactly(1)); // a product that names nothing keeps the summed law
    KEEL_CHECK(!(EngineVersions{3, 1, 0}).rampsExactly(3));
    KEEL_CHECK((EngineVersions{3, 1, 2}).rampsExactly(2));
    KEEL_CHECK((EngineVersions{3, 1, 2}).rampsExactly(3));
    KEEL_CHECK(!(EngineVersions{3, 1, 2}).rampsExactly(1));

    Host host(nrt, Instance::create<ExactFromTwo>(nrt, nullHostLink()));
    KEEL_CHECK(!host.instance().pipeline().exactRamps()); // nothing is asked of a pipeline that is not prepared
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    KEEL_CHECK_EQ(host.instance().engine(), 2u);
    KEEL_CHECK(host.instance().pipeline().exactRamps()); // a fresh instance plays the current version
    KEEL_REQUIRE(host.instance().changeEngine(1).ok());
    KEEL_CHECK(!host.instance().pipeline().exactRamps());
    KEEL_REQUIRE(host.instance().changeEngine(2).ok());
    KEEL_CHECK(host.instance().pipeline().exactRamps());
    // A state saved on version 1 brings the summed law with it, in every context.
    for (const StateContext context : kContexts) {
        Host old(nrt, Instance::create<ExactFromTwo>(nrt, nullHostLink()));
        KEEL_REQUIRE(old.instance().changeEngine(1).ok());
        Host to(nrt, Instance::create<ExactFromTwo>(nrt, nullHostLink()));
        KEEL_REQUIRE(to.configure(kRate, kMax).ok());
        KEEL_CHECK(to.instance().pipeline().exactRamps());
        KEEL_REQUIRE(to.instance().load(saved(old.instance(), context), context).ok());
        KEEL_CHECK(!to.instance().pipeline().exactRamps());
    }
    // An instance moved to version 1 before it is configured is configured with version 1's law.
    Host late(nrt, Instance::create<ExactFromTwo>(nrt, nullHostLink()));
    KEEL_REQUIRE(late.instance().changeEngine(1).ok());
    KEEL_REQUIRE(late.configure(kRate, kMax).ok());
    KEEL_CHECK(!late.instance().pipeline().exactRamps());
    // A product that names no version keeps the summed law on every version it plays.
    Host plain(nrt, Instance::create<EngineModel>(nrt, nullHostLink()));
    KEEL_REQUIRE(plain.configure(kRate, kMax).ok());
    KEEL_CHECK(!plain.instance().pipeline().exactRamps());
}

KEEL_TEST(processor_a_product_with_one_engine_version_saves_what_it_always_did) {
    const NonRealtime nrt;
    Host host(nrt, Instance::create<GainModel>(nrt, nullHostLink()));
    Instance& instance = host.instance();
    GainModel* model = instance.modelAs<GainModel>();
    KEEL_REQUIRE(model != nullptr);
    KEEL_CHECK_EQ(instance.engine(), 1u);
    for (const StateContext context : kContexts) {
        KEEL_CHECK(!saved(instance, context).has("engineVersion"));
    }
    state::Tree newer = saved(instance, StateContext::Project);
    newer.set("engineVersion", 2);
    KEEL_CHECK(instance.load(newer, StateContext::Project).error().is(BaseError::VersionTooNew));
    KEEL_CHECK_EQ(model->loads(), 0u);
    KEEL_REQUIRE(instance.load(saved(instance, StateContext::Project), StateContext::Project).ok());
    KEEL_CHECK_EQ(model->loads(), 1u); // its two-argument load
}

KEEL_TEST(processor_saving_into_a_tree_again_leaves_no_older_engine_version_in_it) {
    const NonRealtime nrt;
    Host host(nrt, Instance::create<EngineModel>(nrt, nullHostLink()));
    Instance& instance = host.instance();
    state::Tree tree;
    instance.save(tree, StateContext::Project);
    KEEL_CHECK_EQ(named(tree), std::int64_t{2});
    KEEL_REQUIRE(instance.changeEngine(1).ok());
    instance.save(tree, StateContext::Project);
    KEEL_CHECK(!tree.has("engineVersion"));
}

KEEL_TEST(processor_engine_versions_start_at_1_and_the_oldest_is_no_newer_than_the_current) {
    Spec spec = GainModel::spec();
    KEEL_CHECK(isValid(spec));
    spec.engine = EngineVersions{2, 1};
    KEEL_CHECK(isValid(spec));
    spec.engine = EngineVersions{3, 3};
    KEEL_CHECK(isValid(spec));
    spec.engine = EngineVersions{1, 0};
    KEEL_CHECK(!isValid(spec));
    spec.engine = EngineVersions{1, 2};
    KEEL_CHECK(!isValid(spec));
    constexpr EngineVersions kPlays{3, 2};
    KEEL_CHECK(kPlays.plays(2) && kPlays.plays(3));
    KEEL_CHECK(!kPlays.plays(1) && !kPlays.plays(4));
}

namespace {

/// Engine 2 changed the gain's default; under engine 1 it was 0.25 (Spec::engine.defaults).
class DefaultChangedModel : public VersionedModel<2, 1> {
public:
    static constexpr EngineDefault kOlderDefaults[] = {{GainModel::kGainId, 2, 0.25f}};
    [[nodiscard]] static const Spec& spec() {
        static const Spec kSpec = [] {
            Spec spec = VersionedModel<2, 1>::spec();
            spec.engine.defaults = std::span<const EngineDefault>(kOlderDefaults);
            return spec;
        }();
        return kSpec;
    }
};

} // namespace

// A parameter whose default an engine version changed (Chaos Engine's ask of 2026-11-13): a state on an older
// version that does not carry it takes the default it was made under, not the newest one.
KEEL_TEST(processor_a_state_on_an_older_engine_takes_the_defaults_it_was_made_under) {
    const NonRealtime nrt;
    Host host(nrt, Instance::create<DefaultChangedModel>(nrt, nullHostLink()));
    Instance& instance = host.instance();
    const std::uint32_t gain = GainModel::table().indexOf(GainModel::kGainId).value();
    const float newest = GainModel::table().at(gain).defaultPlain;
    KEEL_REQUIRE(newest != 0.25f);
    state::Tree base = saved(instance, StateContext::Project);

    // Version 1, without the gain: the older default.
    state::Tree older = base;
    older.set("engineVersion", std::int64_t{1});
    older.child("parameters").erase(GainModel::kGainId.view());
    KEEL_REQUIRE(instance.load(older, StateContext::Project).ok());
    KEEL_CHECK_EQ(instance.engine(), 1u);
    std::printf("  a version-1 state without the gain loads %.2f (the table's default is %.2f)\n",
                static_cast<double>(instance.values().get(gain)), static_cast<double>(newest));
    KEEL_CHECK_NEAR(instance.values().get(gain), 0.25f, 1e-6f);

    // Version 1 with no parameter block at all: the same.
    state::Tree bare = older;
    bare.erase("parameters");
    instance.values().set(gain, 0.9f);
    KEEL_REQUIRE(instance.load(bare, StateContext::Project).ok());
    KEEL_CHECK_NEAR(instance.values().get(gain), 0.25f, 1e-6f);

    // Version 1 that carries the gain: its own value, whatever the default.
    state::Tree carried = base;
    carried.set("engineVersion", std::int64_t{1});
    carried.child("parameters").set(GainModel::kGainId.view(), 0.6);
    KEEL_REQUIRE(instance.load(carried, StateContext::Project).ok());
    KEEL_CHECK_NEAR(instance.values().get(gain), 0.6f, 1e-6f);

    // Version 2 without the gain: the table's default.
    state::Tree current = base;
    current.child("parameters").erase(GainModel::kGainId.view());
    KEEL_REQUIRE(instance.load(current, StateContext::Project).ok());
    KEEL_CHECK_EQ(instance.engine(), 2u);
    KEEL_CHECK_NEAR(instance.values().get(gain), newest, 1e-6f);
}
