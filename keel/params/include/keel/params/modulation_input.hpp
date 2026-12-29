#pragma once

#include <keel/base/platform.hpp>
#include <keel/base/roles.hpp>

#include <cstdint>
#include <span>
#include <vector>

// The buffers the modulation engine fills for the parameter pipeline, one entry per parameter per
// control tick (docs/ARCHITECTURE.md §4 `params`/`mod`, §7). `params` owns them so that `mod` can
// depend on `params` and never the other way round.
//
// Internal modulation sums in the normalised domain by default (a depth of 0.5 is half the range
// whatever the mapping) and in the plain domain for parameters flagged ModulatePlain; the pipeline
// reads the flag, this class just accumulates. Per-voice modulation arrives through the pipeline's
// note override slots until the SoA voice batches of `mod` land (ROADMAP M6).
//
// Threads: realtime, written between the pipeline's tick callback and the tick evaluation.
// Allocation: at construction only.

namespace keel::params {

class ModulationInput {
public:
    ModulationInput(const base::NonRealtime& nrt, std::uint32_t paramCount) {
        static_cast<void>(nrt);
        values_.assign(paramCount, 0.0f);
        touchedFlag_.assign(paramCount, 0);
        touched_.reserve(paramCount);
    }

    [[nodiscard]] std::uint32_t size() const noexcept { return static_cast<std::uint32_t>(values_.size()); }

    /// Adds `amount` to a parameter's modulation for the current tick.
    void add(std::uint32_t param, float amount) noexcept {
        if (param >= values_.size()) {
            return;
        }
        touch(param);
        values_[param] += amount;
    }

    /// Replaces a parameter's modulation for the current tick.
    void set(std::uint32_t param, float amount) noexcept {
        if (param >= values_.size()) {
            return;
        }
        touch(param);
        values_[param] = amount;
    }

    [[nodiscard]] float value(std::uint32_t param) const noexcept {
        return param < values_.size() ? values_[param] : 0.0f;
    }

    /// Parameters written since the last clear(), in first-touch order.
    [[nodiscard]] std::span<const std::uint32_t> touched() const noexcept {
        return std::span<const std::uint32_t>(touched_.data(), touched_.size());
    }
    [[nodiscard]] bool isTouched(std::uint32_t param) const noexcept {
        return param < touchedFlag_.size() && touchedFlag_[param] != 0;
    }

    /// Zeroes every touched entry. Cost is proportional to the number touched, not to the size.
    void clear() noexcept {
        for (const std::uint32_t param : touched_) {
            values_[param] = 0.0f;
            touchedFlag_[param] = 0;
        }
        touched_.clear();
    }

    /// Raw SoA view for engines that write many destinations at once; call markTouched afterwards.
    [[nodiscard]] std::span<float> values() noexcept { return std::span<float>(values_.data(), values_.size()); }
    void markTouched(std::uint32_t param) noexcept {
        if (param < values_.size()) {
            touch(param);
        }
    }

private:
    void touch(std::uint32_t param) noexcept {
        if (touchedFlag_[param] == 0) {
            touchedFlag_[param] = 1;
            touched_.push_back(param); // capacity reserved for every parameter: never reallocates
        }
    }

    std::vector<float> values_;
    std::vector<std::uint8_t> touchedFlag_;
    std::vector<std::uint32_t> touched_;
};

} // namespace keel::params
