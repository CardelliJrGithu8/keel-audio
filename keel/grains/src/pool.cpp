#include <keel/grains/pool.hpp>

#include <keel/base/assert.hpp>

#include <algorithm>
#include <bit>

namespace keel::grains {

base::Status GrainPool::allocate(const base::NonRealtime& nrt, std::uint32_t capacity) {
    static_cast<void>(nrt);
    release();
    if (capacity == 0 || capacity > Config::kMaxGrains) {
        return base::baseError(base::BaseError::InvalidArgument, "GrainPool: capacity must be 1..2^20");
    }
    capacity_ = capacity;
    position_.assign(capacity, 0.0);
    increment_.assign(capacity, 0.0);
    incrementEnd_.assign(capacity, 0.0);
    age_.assign(capacity, 0.0f);
    lengthFrames_.assign(capacity, 0.0f);
    windowPhaseInc_.assign(capacity, 0.0f);
    ampStart_.assign(capacity, 0.0f);
    ampEnd_.assign(capacity, 0.0f);
    panStart_.assign(capacity, 0.0f);
    panEnd_.assign(capacity, 0.0f);
    windowIndex_.assign(capacity, 0);
    source_.assign(capacity, 0);
    stream_.assign(capacity, 0);
    flags_.assign(capacity, 0);
    sequence_.assign(capacity, 0);
    sourceVersion_.assign(capacity, 0);
    birthFrame_.assign(capacity, 0);
    deathFrame_.assign(capacity, 0);
    freeBits_.assign((capacity + 63u) / 64u, 0u);
    clear();
    return {};
}

void GrainPool::release() noexcept {
    capacity_ = 0;
    activeCount_ = 0;
    freeCount_ = 0;
    activeBound_ = 0;
    nextSequence_ = 0;
    std::vector<double>().swap(position_);
    std::vector<double>().swap(increment_);
    std::vector<double>().swap(incrementEnd_);
    std::vector<float>().swap(age_);
    std::vector<float>().swap(lengthFrames_);
    std::vector<float>().swap(windowPhaseInc_);
    std::vector<float>().swap(ampStart_);
    std::vector<float>().swap(ampEnd_);
    std::vector<float>().swap(panStart_);
    std::vector<float>().swap(panEnd_);
    std::vector<std::uint16_t>().swap(windowIndex_);
    std::vector<std::uint8_t>().swap(source_);
    std::vector<std::uint8_t>().swap(stream_);
    std::vector<std::uint8_t>().swap(flags_);
    std::vector<std::uint64_t>().swap(sequence_);
    std::vector<std::uint64_t>().swap(sourceVersion_);
    std::vector<base::SamplePosition>().swap(birthFrame_);
    std::vector<base::SamplePosition>().swap(deathFrame_);
    std::vector<std::uint64_t>().swap(freeBits_);
    firstFreeWord_ = 0;
}

void GrainPool::clear() noexcept {
    for (std::uint32_t i = 0; i < capacity_; ++i) {
        flags_[i] = 0;
        age_[i] = 0.0f;
    }
    // Every slot free: a cleared pool spawns into slot 0, 1, 2 ..., reproducible slot for slot.
    for (std::size_t w = 0; w < freeBits_.size(); ++w) {
        const std::uint32_t inWord = std::min<std::uint32_t>(64u, capacity_ - static_cast<std::uint32_t>(w) * 64u);
        freeBits_[w] = inWord == 64u ? ~std::uint64_t{0} : ((std::uint64_t{1} << inWord) - 1u);
    }
    firstFreeWord_ = 0;
    freeCount_ = capacity_;
    activeCount_ = 0;
    activeBound_ = 0;
}

std::int32_t GrainPool::spawn(const GrainParams& params) noexcept {
    if (freeCount_ == 0) {
        return -1;
    }
    std::size_t w = firstFreeWord_;
    while (freeBits_[w] == 0u) {
        ++w; // bounded: freeCount_ > 0 means a set bit exists at or above the hint
    }
    const auto bit = static_cast<std::uint32_t>(std::countr_zero(freeBits_[w]));
    freeBits_[w] &= ~(std::uint64_t{1} << bit);
    firstFreeWord_ = static_cast<std::uint32_t>(w);
    --freeCount_;
    const auto index = static_cast<std::int32_t>(w * 64u + bit);
    const auto k = static_cast<std::size_t>(index);
    if (static_cast<std::uint32_t>(index) >= activeBound_) {
        activeBound_ = static_cast<std::uint32_t>(index) + 1u;
    }
    KEEL_EXPECT((flags_[k] & kGrainActive) == 0u);
    position_[k] = params.position;
    increment_[k] = params.increment;
    incrementEnd_[k] = params.incrementEnd;
    age_[k] = 0.0f;
    lengthFrames_[k] = params.lengthFrames;
    // The renderer multiplies age by this to get the window phase; a grain shorter than one
    // frame dies on its first frame rather than dividing by zero.
    windowPhaseInc_[k] = params.lengthFrames > 0.0f ? (1.0f / params.lengthFrames) : 1.0f;
    ampStart_[k] = params.ampStart;
    ampEnd_[k] = params.ampEnd;
    panStart_[k] = params.panStart;
    panEnd_[k] = params.panEnd;
    windowIndex_[k] = params.windowIndex;
    source_[k] = params.source;
    stream_[k] = params.stream;
    flags_[k] = static_cast<std::uint8_t>(params.flags | kGrainActive);
    sequence_[k] = nextSequence_++;
    sourceVersion_[k] = params.sourceVersion;
    birthFrame_[k] = params.birthFrame;
    deathFrame_[k] = params.deathFrame;
    ++activeCount_;
    return index;
}

void GrainPool::kill(std::int32_t index) noexcept {
    if (index < 0 || static_cast<std::uint32_t>(index) >= capacity_) {
        KEEL_EXPECT(false && "GrainPool::kill: index out of range");
        return;
    }
    const auto k = static_cast<std::size_t>(index);
    if ((flags_[k] & kGrainActive) == 0u) {
        return; // already free: harvesting a slot twice must not corrupt the free list
    }
    flags_[k] = 0;
    const auto w = static_cast<std::uint32_t>(k / 64u);
    freeBits_[w] |= std::uint64_t{1} << (k % 64u);
    if (w < firstFreeWord_) {
        firstFreeWord_ = w;
    }
    ++freeCount_;
    --activeCount_;
    if (static_cast<std::uint32_t>(k) + 1u == activeBound_) {
        // The bound only ever steps down over free slots, so the total work is bounded by
        // the slots freed.
        while (activeBound_ > 0 && (flags_[activeBound_ - 1] & kGrainActive) == 0u) {
            --activeBound_;
        }
    }
}

std::uint32_t GrainPool::harvestBefore(base::SamplePosition frame) noexcept {
    std::uint32_t harvested = 0;
    const std::uint32_t bound = activeBound_; // slots above it are free; kills may lower it
    for (std::uint32_t i = 0; i < bound; ++i) {
        if ((flags_[i] & kGrainActive) != 0u && deathFrame_[i] <= frame) {
            kill(static_cast<std::int32_t>(i));
            ++harvested;
        }
    }
    return harvested;
}

std::uint32_t GrainPool::harvestMissed(base::SamplePosition frame) noexcept {
    std::uint32_t harvested = 0;
    const std::uint32_t bound = activeBound_;
    for (std::uint32_t i = 0; i < bound; ++i) {
        const std::uint8_t flags = flags_[i];
        if ((flags & kGrainActive) == 0u || (flags & kGrainDead) != 0u || birthFrame_[i] >= frame) {
            continue;
        }
        if (static_cast<double>(age_[i]) != static_cast<double>(frame - birthFrame_[i])) {
            kill(static_cast<std::int32_t>(i));
            ++harvested;
        }
    }
    return harvested;
}

std::uint32_t GrainPool::harvestDead() noexcept {
    std::uint32_t harvested = 0;
    const std::uint32_t bound = activeBound_;
    for (std::uint32_t i = 0; i < bound; ++i) {
        if ((flags_[i] & kGrainActive) != 0u && (flags_[i] & kGrainDead) != 0u) {
            kill(static_cast<std::int32_t>(i));
            ++harvested;
        }
    }
    return harvested;
}

} // namespace keel::grains
