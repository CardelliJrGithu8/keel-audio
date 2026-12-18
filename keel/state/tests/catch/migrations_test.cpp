// Migration chains, the Serializable glue around them, and the two failure modes document 07
// names: a gap in the chain, and state written by a newer build.

#include <keel/state/migrations.hpp>
#include <keel/state/serializable.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>

using keel::base::BaseError;
using keel::base::Status;
using keel::state::kVersionKey;
using keel::state::loadModule;
using keel::state::migrateToSchema;
using keel::state::Migrations;
using keel::state::saveModule;
using keel::state::Schema;
using keel::state::Serializable;
using keel::state::Tree;

namespace {

// Version 1 stored "gainDb" as a string; 2 made it a double; 3 renamed it to "gain";
// 4 added "pan" with a default. Exactly the kind of history a real module accumulates.
void oneToTwo(Tree& tree)
{
    const std::string text = tree.get<std::string>("gainDb", std::string("0"));
    tree.erase("gainDb");
    tree.set("gainDb", text == "-6" ? -6.0 : 0.0);
}

void twoToThree(Tree& tree)
{
    const double gain = tree.get<double>("gainDb", 0.0);
    tree.erase("gainDb");
    tree.set("gain", gain);
}

void threeToFour(Tree& tree)
{
    tree.set("pan", 0.5);
}

Migrations fullChain()
{
    Migrations migrations;
    migrations.add("demo", 1, &oneToTwo);
    migrations.add("demo", 2, &twoToThree);
    migrations.add("demo", 3, &threeToFour);
    return migrations;
}

Tree storedAtVersionOne()
{
    Tree tree;
    tree.set(kVersionKey, std::int64_t{1});
    tree.set("gainDb", std::string("-6"));
    return tree;
}

/// A module whose current layout is version 4.
class DemoModule final : public Serializable {
public:
    [[nodiscard]] Schema schema() const override { return Schema{"demo", 4}; }

    void save(Tree& out) const override
    {
        out.set("gain", gain);
        out.set("pan", pan);
    }

    [[nodiscard]] Status load(const Tree& in) override
    {
        if (!in.has("gain")) {
            return keel::base::baseError(keel::base::BaseError::InvalidArgument, "demo state has no gain");
        }
        gain = in.get<double>("gain", 0.0);
        pan = in.get<double>("pan", 0.5);
        loadedVersion = in.get<std::uint32_t>(kVersionKey, 0);
        return keel::base::Status::success();
    }

    double gain = 0.0;
    double pan = 0.0;
    std::uint32_t loadedVersion = 0;
};

}  // namespace

TEST_CASE("Migrations registers and finds steps")
{
    Migrations migrations = fullChain();
    REQUIRE(migrations.size() == 3);
    REQUIRE_FALSE(migrations.empty());
    REQUIRE(migrations.has("demo", 1));
    REQUIRE(migrations.has("demo", 3));
    REQUIRE_FALSE(migrations.has("demo", 4));
    REQUIRE_FALSE(migrations.has("other", 1));
    REQUIRE_FALSE(migrations.has(nullptr, 1));

    // Re-registering the same step replaces it rather than adding a second one.
    migrations.add("demo", 1, &threeToFour);
    REQUIRE(migrations.size() == 3);
    // A null id or step is ignored.
    migrations.add(nullptr, 5, &threeToFour);
    migrations.add("demo", 5, nullptr);
    REQUIRE(migrations.size() == 3);

    migrations.clear();
    REQUIRE(migrations.empty());
}

TEST_CASE("Migrations chains every historical version up to the current one")
{
    const Migrations migrations = fullChain();

    Tree fromOne = storedAtVersionOne();
    REQUIRE(migrations.migrate("demo", fromOne, 1, 4));
    REQUIRE(fromOne.get<double>("gain", 0.0) == -6.0);
    REQUIRE(fromOne.get<double>("pan", 0.0) == 0.5);
    REQUIRE_FALSE(fromOne.has("gainDb"));

    Tree fromTwo;
    fromTwo.set("gainDb", -3.0);
    REQUIRE(migrations.migrate("demo", fromTwo, 2, 4));
    REQUIRE(fromTwo.get<double>("gain", 0.0) == -3.0);
    REQUIRE(fromTwo.get<double>("pan", 0.0) == 0.5);

    Tree fromThree;
    fromThree.set("gain", -12.0);
    REQUIRE(migrations.migrate("demo", fromThree, 3, 4));
    REQUIRE(fromThree.get<double>("gain", 0.0) == -12.0);
    REQUIRE(fromThree.get<double>("pan", 0.0) == 0.5);

    // A single step is just a chain of length one.
    Tree oneStep = storedAtVersionOne();
    REQUIRE(migrations.migrate("demo", oneStep, 1, 2));
    REQUIRE(oneStep.get<double>("gainDb", 99.0) == -6.0);
}

TEST_CASE("Migrations leaves a tree untouched when there is nothing to do")
{
    const Migrations migrations = fullChain();
    Tree tree = storedAtVersionOne();
    const Tree before = tree;
    REQUIRE(migrations.migrate("demo", tree, 4, 4));
    REQUIRE(tree == before);
}

TEST_CASE("Migrations reports a gap in the chain and rolls the tree back")
{
    Migrations gapped;
    gapped.add("demo", 1, &oneToTwo);
    gapped.add("demo", 3, &threeToFour);  // 2 -> 3 is missing

    Tree tree = storedAtVersionOne();
    const Tree before = tree;
    const Status migrated = gapped.migrate("demo", tree, 1, 4);
    REQUIRE_FALSE(migrated);
    REQUIRE(migrated.error().is(keel::base::BaseError::Unsupported));
    // The step that did run must not be visible: a failed migration changes nothing.
    REQUIRE(tree == before);

    // An unknown module has no steps at all, so any forward chain is a gap.
    Tree other;
    REQUIRE_FALSE(gapped.migrate("unknown", other, 1, 2));
    REQUIRE(gapped.migrate("unknown", other, 2, 2));
}

TEST_CASE("Migrations reports a backwards migration as VersionTooNew")
{
    const Migrations migrations = fullChain();
    Tree tree;
    const Status migrated = migrations.migrate("demo", tree, 4, 1);
    REQUIRE_FALSE(migrated);
    REQUIRE(migrated.error().is(keel::base::BaseError::VersionTooNew));

    const Status one = migrations.migrate("demo", tree, 2, 1);
    REQUIRE_FALSE(one);
    REQUIRE(one.error().is(keel::base::BaseError::VersionTooNew));
}

TEST_CASE("Migrations rejects a null module id")
{
    const Migrations migrations = fullChain();
    Tree tree;
    const Status migrated = migrations.migrate(nullptr, tree, 1, 2);
    REQUIRE_FALSE(migrated);
    REQUIRE(migrated.error().is(keel::base::BaseError::InvalidArgument));
}

TEST_CASE("saveModule writes the schema version as the first key")
{
    const DemoModule module;
    Tree out;
    saveModule(module, out);
    REQUIRE(out.keyAt(0) == kVersionKey);
    REQUIRE(out.get<std::uint32_t>(kVersionKey, 0) == 4);
    REQUIRE(out.has("gain"));
    REQUIRE(out.has("pan"));
}

TEST_CASE("migrateToSchema brings a stored tree up to the current version")
{
    const Migrations migrations = fullChain();
    Tree tree = storedAtVersionOne();
    REQUIRE(migrateToSchema(migrations, Schema{"demo", 4}, tree));
    REQUIRE(tree.get<std::uint32_t>(kVersionKey, 0) == 4);
    REQUIRE(tree.get<double>("gain", 0.0) == -6.0);
}

TEST_CASE("migrateToSchema rejects a tree with no usable version key")
{
    const Migrations migrations = fullChain();

    Tree noVersion;
    noVersion.set("gain", 1.0);
    const Status missing = migrateToSchema(migrations, Schema{"demo", 4}, noVersion);
    REQUIRE_FALSE(missing);
    REQUIRE(missing.error().is(keel::base::BaseError::Corrupt));

    Tree wrongType;
    wrongType.set(kVersionKey, std::string("four"));
    REQUIRE(migrateToSchema(migrations, Schema{"demo", 4}, wrongType).error().is(keel::base::BaseError::Corrupt));

    Tree negative;
    negative.set(kVersionKey, std::int64_t{-1});
    REQUIRE(migrateToSchema(migrations, Schema{"demo", 4}, negative).error().is(keel::base::BaseError::Corrupt));
}

TEST_CASE("migrateToSchema reports state from a newer build as VersionTooNew")
{
    const Migrations migrations = fullChain();
    Tree future;
    future.set(kVersionKey, std::int64_t{9});
    future.set("gain", 1.0);
    const Tree before = future;

    const Status migrated = migrateToSchema(migrations, Schema{"demo", 4}, future);
    REQUIRE_FALSE(migrated);
    REQUIRE(migrated.error().is(keel::base::BaseError::VersionTooNew));
    REQUIRE(future == before);
}

TEST_CASE("loadModule migrates before load sees the tree")
{
    const Migrations migrations = fullChain();
    DemoModule module;

    const Tree stored = storedAtVersionOne();
    REQUIRE(loadModule(migrations, module, stored));
    REQUIRE(module.gain == -6.0);
    REQUIRE(module.pan == 0.5);
    REQUIRE(module.loadedVersion == 4);
    // The caller's tree is never modified.
    REQUIRE(stored == storedAtVersionOne());
}

TEST_CASE("loadModule round-trips a module through save and load")
{
    const Migrations migrations = fullChain();
    DemoModule source;
    source.gain = -1.5;
    source.pan = 0.25;

    Tree out;
    saveModule(source, out);

    DemoModule target;
    REQUIRE(loadModule(migrations, target, out));
    REQUIRE(target.gain == -1.5);
    REQUIRE(target.pan == 0.25);
    REQUIRE(target.loadedVersion == 4);
}

TEST_CASE("loadModule passes a load failure through unchanged")
{
    const Migrations migrations = fullChain();
    DemoModule module;
    Tree empty;
    empty.set(kVersionKey, std::int64_t{4});
    const Status loaded = loadModule(migrations, module, empty);
    REQUIRE_FALSE(loaded);
    REQUIRE(loaded.error().is(keel::base::BaseError::InvalidArgument));
}
