#include <keel/grains/config.hpp>

namespace keel::grains {

base::Status Config::validate() const noexcept {
    if (maxGrains == 0 || maxGrains > kMaxGrains) {
        return base::baseError(base::BaseError::InvalidArgument, "grains::Config: maxGrains must be 1..2^20");
    }
    if (maxStreams == 0 || maxStreams > kMaxStreams) {
        return base::baseError(base::BaseError::InvalidArgument, "grains::Config: maxStreams must be 1..256");
    }
    if (maxSources == 0 || maxSources > kMaxSources) {
        return base::baseError(base::BaseError::InvalidArgument, "grains::Config: maxSources must be 1..256");
    }
    if (outputChannels == 0) {
        return base::baseError(base::BaseError::InvalidArgument, "grains::Config: at least one output channel");
    }
    if (grainsPerPartition == 0) {
        return base::baseError(base::BaseError::InvalidArgument, "grains::Config: grainsPerPartition must be > 0");
    }
    if (maxBirthsPerStreamPerTick == 0) {
        return base::baseError(base::BaseError::InvalidArgument, "grains::Config: maxBirthsPerStreamPerTick must be > 0");
    }
    return {};
}

} // namespace keel::grains
