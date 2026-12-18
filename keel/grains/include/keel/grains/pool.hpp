#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/types.hpp>
#include <keel/grains/config.hpp>

#include <cstdint>
#include <vector>

// The grain pool: structure-of-arrays storage for every live grain (docs/GRAINS.md §2).
// The renderer's inner loop touches only the hot fields, and thousands of grains at 48 kHz make
// cache behaviour the dominant cost, so every field is its own array.
//
// Slots: spawn() takes the LOWEST free slot (a bitmap), so live grains cluster at the low end of
// every partition and the renderer's eight-slot batches are full where there are grains and
// empty, and skipped, above them (a sparse cloud would otherwise scatter one grain per batch).
// The choice depends only on the free set, which the harvest by death frame keeps independent
// of the block plan.
//
// Ownership: slots are allocated and freed only on the audio thread, by the scheduler (and by the
// engine when it takes the pool back from a job that did not complete, docs/GRAINS.md §5). The
// renderer mutates a grain's position and age and sets the Dead flag when a grain finishes, but
// never touches the free list; partitions are disjoint index ranges, which is what lets the
// renderer's partitions run on worker threads while allocation stays single threaded, with
// deaths harvested afterwards.

namespace keel::grains {

/// Per-grain flag bits.
enum GrainFlags : std::uint8_t {
    kGrainActive = 1u << 0,  ///< occupies a slot and is rendered
    kGrainReverse = 1u << 1, ///< plays backwards (increment is negative)
    kGrainDead = 1u << 2,    ///< finished this segment; the scheduler harvests it next tick
    kGrainFading = 1u << 3,  ///< its source changed under it; fade out over this segment
};

/// Everything the scheduler decides at birth. Immutable for the grain's lifetime except for the
/// fields the renderer advances (position and age).
struct GrainParams {
    double position = 0.0;     ///< source frames, fractional
    double increment = 0.0;    ///< source frames per output frame; sign is the direction
    double incrementEnd = 0.0; ///< increment at the end of the grain (pitch glide)
    float lengthFrames = 0.0f;
    float ampStart = 1.0f;
    float ampEnd = 1.0f;
    float panStart = 0.0f;
    float panEnd = 0.0f;
    std::uint16_t windowIndex = 0; ///< dsp::WindowBank::index(type, shape), resolved at birth
    std::uint8_t source = 0;
    std::uint8_t stream = 0;
    std::uint8_t flags = 0;
    std::uint64_t sourceVersion = 0; ///< the source version observed at birth
    /// Absolute frame of the birth. The renderer starts the grain at that frame of whichever
    /// segment holds it, so a segment renders once however many births it contains.
    base::SamplePosition birthFrame = 0;
    /// Absolute frame at which this grain stops sounding: its birth frame plus its length. What
    /// makes slot lifetime a function of position rather than of how the host cut the blocks.
    base::SamplePosition deathFrame = 0;
};

/// Fixed-capacity pool of grains. All storage is allocated once by allocate() and never grows;
/// every operation after that is realtime-safe and bounded by the capacity.
class GrainPool {
public:
    /// Allocates storage for `capacity` grains. Non-realtime; call from prepare().
    [[nodiscard]] base::Status allocate(const base::NonRealtime& nrt, std::uint32_t capacity);
    void release() noexcept;
    /// Frees every grain and rewinds the free list. Realtime-safe; keeps the allocation and the
    /// sequence counter (sequence numbers order stealing and must never repeat).
    void clear() noexcept;

    [[nodiscard]] std::uint32_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] std::uint32_t activeCount() const noexcept { return activeCount_; }
    /// One past the highest active slot (0 when none). Every slot at or above it is free, so
    /// a pass over the pool may stop there; with the lowest-free rule it hugs the live prefix.
    /// Kept by spawn() and kill(); read by the renderer's partitions while nothing spawns.
    [[nodiscard]] std::uint32_t activeBound() const noexcept { return activeBound_; }

    /// Claims the lowest free slot and fills it. Returns the slot index, or -1 when the pool is full.
    /// The birth sequence number is assigned here and is unique for the life of the pool.
    [[nodiscard]] std::int32_t spawn(const GrainParams& params) noexcept;
    /// Returns a slot to the free list. Idempotent for a slot that is already free.
    void kill(std::int32_t index) noexcept;
    /// Frees every grain whose death frame is at or before `frame`, and returns how many.
    /// Freeing by absolute position keeps slot lifetime, and therefore the moment stealing
    /// fires, independent of the block plan (the harvest the engine uses).
    std::uint32_t harvestBefore(base::SamplePosition frame) noexcept;
    /// Frees every grain that missed one of its frames before `frame`, and returns how many: born
    /// before it, not finished (no Dead flag), and aged other than the frames since its birth,
    /// which a grain rendered on every frame from its birth to `frame` always is (ages count whole
    /// frames, exactly, below 2^24). What a job that did not complete leaves behind.
    std::uint32_t harvestMissed(base::SamplePosition frame) noexcept;
    /// Frees every grain the renderer flagged Dead; for tests and teardown, not the audio path.
    std::uint32_t harvestDead() noexcept;

    // Hot fields, one array each.
    [[nodiscard]] double* position() noexcept { return position_.data(); }
    [[nodiscard]] double* increment() noexcept { return increment_.data(); }
    [[nodiscard]] double* incrementEnd() noexcept { return incrementEnd_.data(); }
    [[nodiscard]] float* age() noexcept { return age_.data(); }
    [[nodiscard]] float* lengthFrames() noexcept { return lengthFrames_.data(); }
    [[nodiscard]] float* windowPhaseInc() noexcept { return windowPhaseInc_.data(); }
    [[nodiscard]] float* ampStart() noexcept { return ampStart_.data(); }
    [[nodiscard]] float* ampEnd() noexcept { return ampEnd_.data(); }
    [[nodiscard]] float* panStart() noexcept { return panStart_.data(); }
    [[nodiscard]] float* panEnd() noexcept { return panEnd_.data(); }
    [[nodiscard]] std::uint16_t* windowIndex() noexcept { return windowIndex_.data(); }
    [[nodiscard]] std::uint8_t* source() noexcept { return source_.data(); }
    [[nodiscard]] std::uint8_t* stream() noexcept { return stream_.data(); }
    [[nodiscard]] std::uint8_t* flags() noexcept { return flags_.data(); }
    // Cold fields.
    [[nodiscard]] std::uint64_t* sequence() noexcept { return sequence_.data(); }
    [[nodiscard]] std::uint64_t* sourceVersion() noexcept { return sourceVersion_.data(); }
    [[nodiscard]] base::SamplePosition* birthFrame() noexcept { return birthFrame_.data(); }
    [[nodiscard]] base::SamplePosition* deathFrame() noexcept { return deathFrame_.data(); }

    [[nodiscard]] const double* position() const noexcept { return position_.data(); }
    [[nodiscard]] const double* increment() const noexcept { return increment_.data(); }
    [[nodiscard]] const double* incrementEnd() const noexcept { return incrementEnd_.data(); }
    [[nodiscard]] const float* age() const noexcept { return age_.data(); }
    [[nodiscard]] const float* lengthFrames() const noexcept { return lengthFrames_.data(); }
    [[nodiscard]] const float* windowPhaseInc() const noexcept { return windowPhaseInc_.data(); }
    [[nodiscard]] const float* ampStart() const noexcept { return ampStart_.data(); }
    [[nodiscard]] const float* ampEnd() const noexcept { return ampEnd_.data(); }
    [[nodiscard]] const float* panStart() const noexcept { return panStart_.data(); }
    [[nodiscard]] const float* panEnd() const noexcept { return panEnd_.data(); }
    [[nodiscard]] const std::uint16_t* windowIndex() const noexcept { return windowIndex_.data(); }
    [[nodiscard]] const std::uint8_t* source() const noexcept { return source_.data(); }
    [[nodiscard]] const std::uint8_t* stream() const noexcept { return stream_.data(); }
    [[nodiscard]] const std::uint8_t* flags() const noexcept { return flags_.data(); }
    [[nodiscard]] const std::uint64_t* sequence() const noexcept { return sequence_.data(); }
    [[nodiscard]] const std::uint64_t* sourceVersion() const noexcept { return sourceVersion_.data(); }
    [[nodiscard]] const base::SamplePosition* birthFrame() const noexcept { return birthFrame_.data(); }
    [[nodiscard]] const base::SamplePosition* deathFrame() const noexcept { return deathFrame_.data(); }

    [[nodiscard]] bool isActive(std::int32_t index) const noexcept {
        return index >= 0 && static_cast<std::uint32_t>(index) < capacity_ &&
               (flags_[static_cast<std::size_t>(index)] & kGrainActive) != 0u;
    }
    /// Total births since allocate(). Never reused, so it orders every tie deterministically.
    [[nodiscard]] std::uint64_t nextSequence() const noexcept { return nextSequence_; }

private:
    std::uint32_t capacity_ = 0;
    std::uint32_t activeCount_ = 0;
    std::uint32_t freeCount_ = 0;
    std::uint32_t activeBound_ = 0;
    std::uint64_t nextSequence_ = 0;
    std::vector<double> position_;
    std::vector<double> increment_;
    std::vector<double> incrementEnd_;
    std::vector<float> age_;
    std::vector<float> lengthFrames_;
    std::vector<float> windowPhaseInc_;
    std::vector<float> ampStart_;
    std::vector<float> ampEnd_;
    std::vector<float> panStart_;
    std::vector<float> panEnd_;
    std::vector<std::uint16_t> windowIndex_;
    std::vector<std::uint8_t> source_;
    std::vector<std::uint8_t> stream_;
    std::vector<std::uint8_t> flags_;
    std::vector<std::uint64_t> sequence_;
    std::vector<std::uint64_t> sourceVersion_;
    std::vector<base::SamplePosition> birthFrame_;
    std::vector<base::SamplePosition> deathFrame_;
    std::vector<std::uint64_t> freeBits_; ///< bit set = slot free; spawn() takes the lowest
    std::uint32_t firstFreeWord_ = 0;     ///< no word below it has a free slot
};

} // namespace keel::grains
