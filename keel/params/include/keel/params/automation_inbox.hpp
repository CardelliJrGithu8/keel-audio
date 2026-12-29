#pragma once

#include <keel/base/platform.hpp>
#include <keel/base/roles.hpp>
#include <keel/params/lane.hpp>

#include <cstdint>
#include <span>
#include <vector>

// Sample-accurate host parameter traffic for one block (docs/ARCHITECTURE.md §7, ADR-0007).
//
// Adapters translate host value and modulation events into points before the block is rendered;
// the pipeline consumes them at the control ticks, or at their own frames for a parameter with no
// smoothing (keel/params/pipeline.hpp), and clears the inbox at the end of the block.
// Points are plain-domain (the adapter converts a normalised VST3 value with the parameter's
// mapping). Order of arrival per parameter is preserved, which is all the pipeline needs because
// hosts deliver events time-ordered.
//
// Threads: realtime, single owner. Allocation: at construction only; push() never allocates and
// reports a full inbox by returning false.

namespace keel::params {

/// Which quantity a point carries.
enum class PointKind : std::uint8_t {
    Value,      ///< the authoritative value changes (host automation or a host-side user edit)
    Modulation, ///< a plain-domain delta added after mapping (CLAP parameter modulation)
};

/// Note addressing of a point: global when every field is unset. Per-note addressing is used by
/// hosts for parameters flagged PerNote; the pipeline keeps override slots per addressed note.
struct NoteScope {
    std::int32_t noteId = -1; ///< host note id, -1 for none
    std::int16_t port = -1;
    std::int16_t channel = -1;
    std::int16_t key = -1;

    [[nodiscard]] constexpr bool isGlobal() const noexcept { return noteId < 0 && port < 0 && channel < 0 && key < 0; }

    /// True when `other` (a note's identity) is addressed by this scope: a note id matches exactly;
    /// otherwise every set field of the scope must agree with the note.
    [[nodiscard]] constexpr bool addresses(const NoteScope& note) const noexcept {
        if (noteId >= 0) {
            return note.noteId == noteId;
        }
        return (port < 0 || note.port == port) && (channel < 0 || note.channel == channel) &&
               (key < 0 || note.key == key);
    }

    [[nodiscard]] constexpr bool operator==(const NoteScope&) const noexcept = default;
};

struct AutomationPoint {
    Frames frame = 0;       ///< block-relative; the adapter clamps to [0, frames)
    std::uint32_t param = 0; ///< index into the Table
    float value = 0.0f;      ///< plain value, or plain delta for Modulation
    PointKind kind = PointKind::Value;
    NoteScope scope{};
};

class AutomationInbox {
public:
    static constexpr std::int32_t kNone = -1;

    /// Capacity is the largest number of points one block can carry; points beyond it are dropped
    /// and counted.
    AutomationInbox(const base::NonRealtime& nrt, std::uint32_t paramCount, std::uint32_t capacity)
        : paramCount_(paramCount) {
        static_cast<void>(nrt);
        points_.resize(capacity);
        next_.assign(capacity, kNone);
        head_.assign(paramCount, kNone);
        tail_.assign(paramCount, kNone);
    }

    /// Appends a point to its parameter's chain. Returns false (and counts the drop) when the inbox
    /// is full or the parameter index is out of range.
    [[nodiscard]] bool push(const AutomationPoint& point) noexcept {
        if (point.param >= paramCount_ || size_ >= points_.size()) {
            ++dropped_;
            return false;
        }
        const auto index = static_cast<std::int32_t>(size_);
        points_[size_] = point;
        next_[size_] = kNone;
        ++size_;
        if (tail_[point.param] == kNone) {
            head_[point.param] = index;
        } else {
            next_[static_cast<std::size_t>(tail_[point.param])] = index;
        }
        tail_[point.param] = index;
        return true;
    }

    /// Forgets every point; the drop counter survives for diagnostics until resetDropped().
    void clear() noexcept {
        for (std::size_t i = 0; i < size_; ++i) {
            head_[points_[i].param] = kNone;
            tail_[points_[i].param] = kNone;
        }
        size_ = 0;
    }

    [[nodiscard]] std::uint32_t size() const noexcept { return static_cast<std::uint32_t>(size_); }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
    [[nodiscard]] std::uint32_t capacity() const noexcept { return static_cast<std::uint32_t>(points_.size()); }
    [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_; }
    void resetDropped() noexcept { dropped_ = 0; }
    [[nodiscard]] std::uint32_t paramCount() const noexcept { return paramCount_; }

    /// All points in arrival order.
    [[nodiscard]] std::span<const AutomationPoint> points() const noexcept {
        return std::span<const AutomationPoint>(points_.data(), size_);
    }

    /// Chain walk per parameter: firstOf(param) then nextOf(index) until kNone.
    [[nodiscard]] std::int32_t firstOf(std::uint32_t param) const noexcept {
        return param < paramCount_ ? head_[param] : kNone;
    }
    [[nodiscard]] std::int32_t nextOf(std::int32_t index) const noexcept {
        return index >= 0 && static_cast<std::size_t>(index) < size_ ? next_[static_cast<std::size_t>(index)] : kNone;
    }
    [[nodiscard]] const AutomationPoint& at(std::int32_t index) const noexcept {
        return points_[static_cast<std::size_t>(index)];
    }
    [[nodiscard]] bool hasPoints(std::uint32_t param) const noexcept { return firstOf(param) != kNone; }

private:
    std::uint32_t paramCount_ = 0;
    std::size_t size_ = 0;
    std::uint64_t dropped_ = 0;
    std::vector<AutomationPoint> points_;
    std::vector<std::int32_t> next_;
    std::vector<std::int32_t> head_;
    std::vector<std::int32_t> tail_;
};

} // namespace keel::params
