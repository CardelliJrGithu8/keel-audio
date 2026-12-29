#include <keel/state/migrations.hpp>

#include <utility>

namespace keel::state {

using keel::base::BaseError;
using keel::base::Status;

void Migrations::add(const char* moduleId, std::uint32_t fromVersion, Step step)
{
    if (moduleId == nullptr || step == nullptr) {
        return;
    }
    for (Record& record : steps_) {
        if (record.fromVersion == fromVersion && record.moduleId == moduleId) {
            record.step = step;
            return;
        }
    }
    steps_.push_back(Record{std::string(moduleId), fromVersion, step});
}

bool Migrations::has(const char* moduleId, std::uint32_t fromVersion) const noexcept
{
    return moduleId != nullptr && find(std::string_view(moduleId), fromVersion) != nullptr;
}

Migrations::Step Migrations::find(std::string_view moduleId, std::uint32_t fromVersion) const noexcept
{
    for (const Record& record : steps_) {
        if (record.fromVersion == fromVersion && record.moduleId == moduleId) {
            return record.step;
        }
    }
    return nullptr;
}

Status Migrations::migrate(const char* moduleId, Tree& tree, std::uint32_t from, std::uint32_t to) const
{
    if (moduleId == nullptr) {
        return keel::base::baseError(keel::base::BaseError::InvalidArgument, "Migrations::migrate: null module id");
    }
    if (from == to) {
        return keel::base::Status::success();
    }
    if (from > to) {
        return keel::base::baseError(keel::base::BaseError::VersionTooNew,
                          "stored state is newer than the version being migrated to");
    }

    // Migrate a copy: a chain that fails half-way must not leave the caller's tree in an
    // intermediate layout. The loop is bounded because it stops at the first missing step.
    Tree working = tree;
    for (std::uint32_t version = from; version < to; ++version) {
        const Step step = find(std::string_view(moduleId), version);
        if (step == nullptr) {
            return keel::base::baseError(keel::base::BaseError::Unsupported,
                              "no migration step registered for this module and version");
        }
        step(working);
    }
    tree = std::move(working);
    return keel::base::Status::success();
}

}  // namespace keel::state
