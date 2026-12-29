#include <keel/conv/scheme.hpp>

namespace keel::conv {

Scheme Scheme::standard(std::uint32_t head, std::uint32_t maxLength, std::uint32_t maxPartition) {
    Scheme scheme;
    scheme.head_ = head;
    scheme.maxLength_ = maxLength;
    std::uint32_t offset = head;
    std::uint32_t size = head;
    while (offset < maxLength && scheme.levels_ < kMaxLevels) {
        Level& level = scheme.levelsArray_[scheme.levels_];
        level.size = size;
        level.offset = offset;
        const std::uint32_t remaining = maxLength - offset;
        const std::uint32_t needed = (remaining + size - 1) / size;
        const bool last = size >= maxPartition || scheme.levels_ + 1 == kMaxLevels || needed <= kPartitionsPerLevel;
        level.partitions = last ? needed : kPartitionsPerLevel;
        ++scheme.levels_;
        offset += level.partitions * size;
        if (size < maxPartition) {
            size *= kRatio;
            if (size > maxPartition) {
                size = maxPartition;
            }
        }
    }
    return scheme;
}

std::uint32_t Scheme::coverage() const noexcept {
    if (levels_ == 0) {
        return head_;
    }
    const Level& last = levelsArray_[levels_ - 1];
    return last.offset + last.partitions * last.size;
}

base::Status Scheme::validate() const noexcept {
    const bool powerOfTwo = head_ != 0 && (head_ & (head_ - 1)) == 0;
    if (!powerOfTwo || head_ < 16 || head_ > 4096) {
        return base::baseError(base::BaseError::InvalidArgument, "conv::Scheme: head must be a power of two in 16..4096");
    }
    if (maxLength_ == 0) {
        return base::baseError(base::BaseError::InvalidArgument, "conv::Scheme: maxLength must be > 0");
    }
    for (std::uint32_t k = 0; k < levels_; ++k) {
        const Level& level = levelsArray_[k];
        const bool sizePowerOfTwo = level.size != 0 && (level.size & (level.size - 1)) == 0;
        if (!sizePowerOfTwo || level.partitions == 0 || level.offset < level.size) {
            return base::baseError(base::BaseError::InvalidArgument, "conv::Scheme: a level's offset must be at least its size");
        }
    }
    if (coverage() < maxLength_) {
        return base::baseError(base::BaseError::Capacity, "conv::Scheme: the levels do not cover maxLength");
    }
    return {};
}

bool Scheme::operator==(const Scheme& other) const noexcept {
    if (head_ != other.head_ || maxLength_ != other.maxLength_ || levels_ != other.levels_) {
        return false;
    }
    for (std::uint32_t k = 0; k < levels_; ++k) {
        const Level& a = levelsArray_[k];
        const Level& b = other.levelsArray_[k];
        if (a.size != b.size || a.offset != b.offset || a.partitions != b.partitions) {
            return false;
        }
    }
    return true;
}

} // namespace keel::conv
