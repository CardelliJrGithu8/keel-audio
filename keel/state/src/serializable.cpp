#include <keel/state/serializable.hpp>

#include <cstdint>
#include <limits>
#include <utility>

namespace keel::state {

using keel::base::BaseError;
using keel::base::Status;

void saveModule(const Serializable& module, Tree& out)
{
    const Schema schema = module.schema();
    out.set(kVersionKey, static_cast<std::int64_t>(schema.version));
    module.save(out);
    // save() must not fight the envelope: restore the version even if it overwrote the key.
    out.set(kVersionKey, static_cast<std::int64_t>(schema.version));
}

Status migrateToSchema(const Migrations& migrations, const Schema& schema, Tree& tree)
{
    const Value* stored = tree.find(kVersionKey);
    if (stored == nullptr) {
        return keel::base::baseError(keel::base::BaseError::Corrupt, "module tree has no version key");
    }
    const std::int64_t* version = stored->asInt();
    constexpr std::int64_t kMaxVersion = static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max());
    if (version == nullptr || *version < 0 || *version > kMaxVersion) {
        return keel::base::baseError(keel::base::BaseError::Corrupt, "module tree has an invalid version key");
    }

    const auto from = static_cast<std::uint32_t>(*version);
    if (from > schema.version) {
        return keel::base::baseError(keel::base::BaseError::VersionTooNew, "module state was written by a newer build");
    }
    if (from == schema.version) {
        return keel::base::Status::success();
    }

    Tree working = tree;
    const Status migrated = migrations.migrate(schema.moduleId, working, from, schema.version);
    if (!migrated) {
        return migrated;
    }
    working.set(kVersionKey, static_cast<std::int64_t>(schema.version));
    tree = std::move(working);
    return keel::base::Status::success();
}

Status loadModule(const Migrations& migrations, Serializable& target, const Tree& stored)
{
    Tree working = stored;
    const Status migrated = migrateToSchema(migrations, target.schema(), working);
    if (!migrated) {
        return migrated;
    }
    return target.load(working);
}

}  // namespace keel::state
