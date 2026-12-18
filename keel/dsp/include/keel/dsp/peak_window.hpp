#pragma once

#include <keel/base/assert.hpp>
#include <keel/base/memory.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>

#include <bit>
#include <cmath>
#include <concepts>
#include <cstdint>
#include <limits>
#include <utility>

// Sliding extremum of |x| over the most recent samples: the running maximum a peak meter or a
// hold stage reads, and the running minimum a lookahead limiter takes over its gain requirements.
// Design, measurements and limits: docs/DYNAMICS.md section 2.
//
// The algorithm is the monotonic wedge of D. Lemire, "Streaming maximum-minimum filter using no more
// than three comparisons per element", Nordic Journal of Computing 13(4), 2006: a queue of the samples
// that can still become the extremum, ordered by age, whose values decrease (maximum) or increase
// (minimum) from the front. A new sample removes from the back every entry it dominates, joins at
// the back, and the front leaves once it is older than the window. The front is the reading. Every
// sample enters and leaves the queue at most once, so the work is O(1) amortised per sample; the queue
// lives in a fixed ring allocated by prepare().

namespace keel::dsp {

enum class PeakWindowMode : std::uint8_t {
    Maximum, ///< the largest magnitude in the window
    Minimum, ///< the smallest magnitude in the window
};

/// Allocation bound and mode of a PeakWindow. Out-of-range values make prepare() fail.
struct PeakWindowConfig {
    std::uint32_t capacity = 1; ///< longest window in samples, 1 to PeakWindow::kMaxCapacity
    PeakWindowMode mode = PeakWindowMode::Maximum;
};

/// The extremum of |x| over the last length() samples, for float or double samples.
///
/// Threads: Control calls prepare() with processing stopped; one Realtime owner calls everything
/// else. prepare() makes the only allocation: a ring of bit_ceil(capacity) entries of one sample and
/// one 32-bit index each. Nothing else allocates, locks or calls libm.
///
/// Coverage. The window covers the covered() most recent samples, which grows by one per tick up to
/// length(): after reset() the window is empty and fills sample by sample, and after setLength()
/// lengthens it the samples that had already left cannot return, so the reading covers the last
/// min(length(), covered-before-the-change + ticks-since) samples. Shortening drops the oldest
/// entries at once. An empty window reads the identity of its operation: 0 for Maximum, +infinity
/// for Minimum.
///
/// Cost. A tick performs one expiry test, one comparison per entry it removes plus one, and one
/// write. Entries leave at most once each, so a run of n ticks performs at most 3 n + capacity()
/// comparisons, whatever the signal; a single tick can take O(capacity()) when a new extremum
/// clears the queue (a monotonic run followed by its opposite).
///
/// Non-finite input. NaN and infinities read as +infinity: a Maximum window reports +infinity while
/// such a sample is inside it, and a Minimum window ignores it unless every sample in the window is
/// non-finite. The state stays ordered and bounded either way.
///
/// Determinism: the reading depends only on the samples, the lengths and the ticks at which
/// setLength() and reset() were called, never on how the calls were grouped.
template <class Sample = float>
    requires(std::same_as<Sample, float> || std::same_as<Sample, double>)
class PeakWindow {
public:
    using Config = PeakWindowConfig;

    /// Largest capacity prepare() accepts: 16 777 216 samples (349 s at 48 kHz).
    static constexpr std::uint32_t kMaxCapacity = std::uint32_t{1} << 24;

    PeakWindow() noexcept = default;
    PeakWindow(const PeakWindow&) = delete;
    PeakWindow& operator=(const PeakWindow&) = delete;

    /// Validates the Config and allocates the ring. Success sets the mode, sets length() to the
    /// capacity and empties the window; failure (InvalidArgument, OutOfMemory) keeps the previous
    /// preparation, length and contents.
    [[nodiscard]] base::Status prepare(const base::NonRealtime& nrt, const Config& config) noexcept {
        if (config.capacity == 0 || config.capacity > kMaxCapacity) {
            return base::baseError(base::BaseError::InvalidArgument, "peak window capacity out of range");
        }
        if (config.mode != PeakWindowMode::Maximum && config.mode != PeakWindowMode::Minimum) {
            return base::baseError(base::BaseError::InvalidArgument, "peak window mode unknown");
        }
        const std::uint32_t ringSize = std::bit_ceil(config.capacity);
        auto ring = base::allocateAlignedArray<Entry>(nrt, ringSize);
        if (!ring) {
            return base::baseError(base::BaseError::OutOfMemory, "peak window allocation failed");
        }
        ring_ = std::move(ring);
        mask_ = ringSize - 1;
        capacity_ = config.capacity;
        length_ = config.capacity;
        mode_ = config.mode;
        reset();
        return {};
    }

    // The members below are Realtime but carry no KEEL_RT: inline template members stay unannotated so
    // that Clang infers their effects per instantiation and checks them from every KEEL_RT caller
    // (docs/CODING_STANDARD.md, RS-7).

    /// Empties the window; the length and the mode are kept.
    void reset() noexcept {
        head_ = 0;
        count_ = 0;
        covered_ = 0;
        position_ = 0;
    }

    /// Sets the window length, clamped to [1, capacity()]. Shortening removes the entries that fall
    /// outside at once; lengthening lets the coverage grow tick by tick (see the class comment).
    /// Precondition: prepared (ignored otherwise).
    void setLength(std::uint32_t length) noexcept {
        KEEL_EXPECT(prepared());
        if (!prepared()) {
            return;
        }
        length_ = length < 1 ? 1 : (length > capacity_ ? capacity_ : length);
        if (covered_ <= length_) {
            return;
        }
        covered_ = length_;
        // Ages count from the most recent sample, which is position_ - 1 and always stays.
        const std::uint32_t newest = position_ - 1;
        while (count_ != 0 && newest - ring_[head_].index >= length_) {
            head_ = (head_ + 1) & mask_;
            --count_;
        }
    }

    /// Adds one sample and returns the reading that includes it. Precondition: prepared (returns the
    /// empty reading otherwise).
    [[nodiscard]] Sample tick(Sample input) noexcept {
        KEEL_EXPECT(prepared());
        if (!prepared()) {
            return emptyReading();
        }
        return step(input);
    }

    /// Runs tick() over `frames` samples, writing each reading. input and output may be the same
    /// buffer. Null pointers are allowed only when frames is zero.
    void process(const Sample* input, Sample* output, std::uint32_t frames) noexcept {
        if (frames == 0) {
            return;
        }
        KEEL_EXPECT(prepared() && input != nullptr && output != nullptr);
        if (!prepared() || input == nullptr || output == nullptr) {
            return;
        }
        for (std::uint32_t frame = 0; frame < frames; ++frame) {
            output[frame] = step(input[frame]);
        }
    }

    /// The current reading: the extremum over the covered samples, or the empty reading.
    [[nodiscard]] Sample value() const noexcept { return count_ != 0 ? ring_[head_].value : emptyReading(); }

    [[nodiscard]] bool prepared() const noexcept { return ring_ != nullptr; }
    [[nodiscard]] PeakWindowMode mode() const noexcept { return mode_; }
    [[nodiscard]] std::uint32_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] std::uint32_t length() const noexcept { return length_; }
    /// How many of the most recent samples the reading covers, at most length().
    [[nodiscard]] std::uint32_t covered() const noexcept { return covered_; }
    /// Entries currently queued (at most covered()); exposed for tests.
    [[nodiscard]] std::uint32_t queued() const noexcept { return count_; }

private:
    struct Entry {
        Sample value;
        std::uint32_t index; ///< tick count modulo 2^32 at which the sample arrived
    };

    [[nodiscard]] Sample emptyReading() const noexcept {
        return mode_ == PeakWindowMode::Maximum ? Sample{0} : std::numeric_limits<Sample>::infinity();
    }

    [[nodiscard]] Sample step(Sample input) noexcept {
        constexpr Sample kLargest = std::numeric_limits<Sample>::max();
        Sample magnitude = std::fabs(input); // +0 for -0, so a reading never carries a sign
        magnitude = magnitude <= kLargest ? magnitude : std::numeric_limits<Sample>::infinity();
        covered_ = covered_ < length_ ? covered_ + 1 : length_;
        // Entries are ordered by age, so at most the front can reach the window's edge per tick.
        if (count_ != 0 && position_ - ring_[head_].index >= covered_) {
            head_ = (head_ + 1) & mask_;
            --count_;
        }
        if (mode_ == PeakWindowMode::Maximum) {
            while (count_ != 0 && ring_[(head_ + count_ - 1) & mask_].value <= magnitude) {
                --count_;
            }
        } else {
            while (count_ != 0 && ring_[(head_ + count_ - 1) & mask_].value >= magnitude) {
                --count_;
            }
        }
        ring_[(head_ + count_) & mask_] = Entry{magnitude, position_};
        ++count_;
        ++position_;
        return ring_[head_].value;
    }

    base::UniqueAligned<Entry[]> ring_;
    std::uint32_t mask_ = 0;
    std::uint32_t capacity_ = 0;
    std::uint32_t length_ = 0;
    std::uint32_t head_ = 0;
    std::uint32_t count_ = 0;
    std::uint32_t covered_ = 0;
    std::uint32_t position_ = 0;
    PeakWindowMode mode_ = PeakWindowMode::Maximum;
};

} // namespace keel::dsp
