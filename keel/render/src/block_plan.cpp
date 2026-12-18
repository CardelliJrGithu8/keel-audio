#include <keel/render/block_plan.hpp>

#include <utility>

namespace keel::render {
namespace {

// splitmix64: tiny, portable, identical on every platform (std distributions are not).
std::uint64_t nextRandom(std::uint64_t& state) noexcept {
    std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

} // namespace

bool BlockPlan::validate(Frames maxFrames, std::string& error) const {
    const auto inRange = [maxFrames](Frames f) { return f >= 1 && f <= maxFrames; };
    switch (kind) {
    case Kind::Fixed:
        if (!inRange(size)) {
            error = "fixed block size must be within [1, maxFrames]";
            return false;
        }
        return true;
    case Kind::Sequence: {
        if (sizes.empty()) {
            error = "sequence block plan needs at least one size";
            return false;
        }
        bool anyNonZero = false;
        for (const Frames f : sizes) {
            if (f == 0) {
                continue; // one zero-length process() call
            }
            if (!inRange(f)) {
                error = "every sequence block size must be 0 or within [1, maxFrames]";
                return false;
            }
            anyNonZero = true;
        }
        if (!anyNonZero) {
            error = "sequence block plan needs at least one non-zero size";
            return false;
        }
        return true;
    }
    case Kind::Random:
        if (!inRange(minSize) || !inRange(maxSize) || minSize > maxSize) {
            error = "random block plan needs 1 <= min <= max <= maxFrames";
            return false;
        }
        return true;
    case Kind::Pathological:
        if (!inRange(maxSize)) {
            error = "pathological block plan needs 1 <= max <= maxFrames";
            return false;
        }
        return true;
    }
    error = "unknown block plan kind";
    return false;
}

std::string BlockPlan::describe() const {
    switch (kind) {
    case Kind::Fixed:
        return "fixed(" + std::to_string(size) + ")";
    case Kind::Sequence:
        return "sequence(" + std::to_string(sizes.size()) + " sizes)";
    case Kind::Random:
        return "random(" + std::to_string(minSize) + ".." + std::to_string(maxSize) + ", seed " + std::to_string(seed) + ")";
    case Kind::Pathological:
        return "pathological(1, " + std::to_string(maxSize) + ")";
    }
    return "unknown";
}

BlockSequence::BlockSequence(BlockPlan plan) : plan_(std::move(plan)) {
    reset();
}

void BlockSequence::reset() noexcept {
    index_ = 0;
    rngState_ = plan_.seed;
    toggle_ = false;
}

Frames BlockSequence::next(std::int64_t remaining) noexcept {
    if (remaining <= 0) {
        return 0;
    }
    Frames size = 1;
    switch (plan_.kind) {
    case BlockPlan::Kind::Fixed:
        size = plan_.size;
        break;
    case BlockPlan::Kind::Sequence:
        size = plan_.sizes[index_ % plan_.sizes.size()];
        ++index_;
        if (size == 0) {
            return 0; // zero-length call; the position does not advance
        }
        break;
    case BlockPlan::Kind::Random: {
        const std::uint64_t span = static_cast<std::uint64_t>(plan_.maxSize - plan_.minSize) + 1u;
        size = plan_.minSize + static_cast<Frames>(nextRandom(rngState_) % span);
        break;
    }
    case BlockPlan::Kind::Pathological:
        size = toggle_ ? plan_.maxSize : Frames{1};
        toggle_ = !toggle_;
        break;
    }
    if (size < 1) {
        size = 1;
    }
    return static_cast<std::int64_t>(size) > remaining ? static_cast<Frames>(remaining) : size;
}

} // namespace keel::render
