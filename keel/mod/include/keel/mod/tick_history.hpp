#pragma once

#include <keel/base/roles.hpp>
#include <keel/base/types.hpp>

#include <cstdint>
#include <span>
#include <vector>

// Per-voice values recorded at control ticks and read back by frame (docs/MODULATION.md §4).
//
// The engine evaluates every control tick of a block before the product renders it, so the
// runtime's per-voice values are those of the block's last tick by the time process() runs. A
// product that renders per control segment records, at each tick, the per-voice values its
// audio side needs (one T per voice: level, frequency, cutoff...) and reads the row in force
// at a segment's frame: the last tick at or before it, or the previous block's last row for
// frames before the block's first tick. Rows are sized by configure(); nothing allocates on the
// realtime thread. A product's own structure, not the runtime's: it holds what that product
// reads.

namespace keel::mod {

template <class T>
class TickHistory {
public:
    /// Rows for every tick of a block of up to `maxFrames` frames at `controlInterval`, one T per
    /// voice. Control.
    void configure(const base::NonRealtime& nrt, base::Frames maxFrames, base::Frames controlInterval, std::uint32_t voices) {
        static_cast<void>(nrt);
        interval_ = controlInterval > 0 ? controlInterval : base::Frames{1};
        voices_ = voices;
        rowsMax_ = maxFrames / interval_ + 2;
        rows_.assign(static_cast<std::size_t>(rowsMax_) * voices_, T{});
        carry_.assign(voices_, T{});
        rowCount_ = 0;
        firstFrame_ = 0;
    }

    /// Starts a block: the previous block's last row becomes the carry.
    void beginBlock() noexcept {
        if (rowCount_ > 0) {
            const T* last = rows_.data() + static_cast<std::size_t>(rowCount_ - 1) * voices_;
            for (std::uint32_t v = 0; v < voices_; ++v) {
                carry_[v] = last[v];
            }
        }
        rowCount_ = 0;
    }

    /// Opens the row for the tick at block-relative `frame` (ticks come in frame order, one
    /// interval apart); fill its voices() entries. When the block holds more ticks than
    /// configured for, the last row is reused.
    [[nodiscard]] std::span<T> push(base::Frames frame) noexcept {
        if (rowCount_ == 0) {
            firstFrame_ = frame;
        }
        const std::uint32_t row = rowCount_ < rowsMax_ ? rowCount_++ : rowsMax_ - 1;
        return std::span<T>(rows_.data() + static_cast<std::size_t>(row) * voices_, voices_);
    }

    /// The row in force at block-relative `frame`: the last tick at or before it, or the carry
    /// before the block's first tick.
    [[nodiscard]] std::span<const T> at(base::Frames frame) const noexcept {
        if (rowCount_ == 0 || frame < firstFrame_) {
            return std::span<const T>(carry_.data(), voices_);
        }
        const std::uint32_t row = std::min(rowCount_ - 1, (frame - firstFrame_) / interval_);
        return std::span<const T>(rows_.data() + static_cast<std::size_t>(row) * voices_, voices_);
    }

    /// Forgets every row and the carry (reset).
    void clear() noexcept {
        for (T& value : rows_) {
            value = T{};
        }
        for (T& value : carry_) {
            value = T{};
        }
        rowCount_ = 0;
    }

    [[nodiscard]] std::uint32_t rows() const noexcept { return rowCount_; }
    [[nodiscard]] std::uint32_t capacity() const noexcept { return rowsMax_; }
    [[nodiscard]] std::uint32_t voices() const noexcept { return voices_; }
    [[nodiscard]] std::span<const T> carry() const noexcept { return std::span<const T>(carry_.data(), voices_); }

private:
    std::vector<T> rows_;
    std::vector<T> carry_;
    base::Frames interval_ = 1;
    base::Frames firstFrame_ = 0;
    std::uint32_t voices_ = 0;
    std::uint32_t rowsMax_ = 0;
    std::uint32_t rowCount_ = 0;
};

} // namespace keel::mod
