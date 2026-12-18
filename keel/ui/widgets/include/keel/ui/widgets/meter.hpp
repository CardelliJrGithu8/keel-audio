#pragma once

#include <keel/ui/core/element.hpp>
#include <keel/ui/core/look.hpp>

#include <cstdint>
#include <span>

// A level meter (docs/UI_DESIGN.md §11): one bar per channel in decibels with peak hold and
// fall-back ballistics computed on the UI thread from whatever the audio side last published.
// Threads: Control (UI thread); values arrive through a binding that reads a Feeds mailbox.

namespace keel::ui {

class Meter : public Element {
public:
    static constexpr std::uint32_t kMaxChannels = 16;

    explicit Meter(std::uint32_t channels = 2, bool vertical = true);

    /// New peak values in linear amplitude (one per channel); missing channels keep theirs.
    void setLevels(std::span<const float> peaks);
    [[nodiscard]] std::uint32_t channels() const noexcept { return channels_; }
    void setChannels(std::uint32_t channels);
    /// Displayed range in decibels (bottom to top).
    void setRange(float minimumDb, float maximumDb);
    /// Decay of the displayed level and peak hold time.
    void setBallistics(float decayDbPerSecond, float peakHoldSeconds) {
        decay_ = decayDbPerSecond;
        peakHold_ = peakHoldSeconds;
    }
    [[nodiscard]] float displayedDb(std::uint32_t channel) const noexcept {
        return channel < channels_ ? displayed_[channel] : minimumDb_;
    }
    [[nodiscard]] float peakDb(std::uint32_t channel) const noexcept {
        return channel < channels_ ? peakDb_[channel] : minimumDb_;
    }

    Size measure(const BoxConstraints& constraints) override;
    void paint(Painter& painter) override;
    void tick(double now, double dt) override;
    void describe(SemanticNode& node) const override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "Meter"; }

private:
    [[nodiscard]] float fraction(float db) const noexcept;
    std::uint32_t channels_;
    bool vertical_;
    float minimumDb_ = -60.0f;
    float maximumDb_ = 6.0f;
    float decay_ = 40.0f;
    float peakHold_ = 1.5f;
    float displayed_[kMaxChannels] = {};
    float peakDb_[kMaxChannels] = {};
    double peakTime_[kMaxChannels] = {};
    double lastTick_ = 0.0;
    LookScratch lookScratch_;
};

} // namespace keel::ui
