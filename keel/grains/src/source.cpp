#include <keel/grains/source.hpp>

#include <keel/base/assert.hpp>

#include <algorithm>
#include <cstring>

namespace keel::grains {

base::Status SourceViews::configure(const base::NonRealtime& nrt, std::uint32_t slots) {
    static_cast<void>(nrt);
    if (slots == 0 || slots > Config::kMaxSources) {
        return base::baseError(base::BaseError::InvalidArgument, "SourceViews: slots must be 1..256");
    }
    views_.assign(slots, SourceView{});
    return {};
}

void SourceViews::clear() noexcept {
    for (SourceView& view : views_) {
        view = SourceView{};
    }
}

void SourceViews::set(std::uint32_t slot, const SourceView& view) noexcept {
    if (slot < views_.size()) {
        views_[slot] = view;
    }
}

base::Status Sample::configure(const base::NonRealtime& nrt, std::uint32_t channels, std::int64_t frames, double sampleRate) {
    static_cast<void>(nrt);
    if (channels == 0 || channels > 64 || frames <= 0 || frames > (std::int64_t{1} << 31) || !(sampleRate > 0.0)) {
        return base::baseError(base::BaseError::InvalidArgument, "grains::Sample: channels 1..64, frames > 0, rate > 0");
    }
    channels_ = channels;
    frames_ = frames;
    stride_ = frames + 2 * static_cast<std::int64_t>(kGuardFrames);
    sampleRate_ = sampleRate;
    storage_.assign(static_cast<std::size_t>(stride_) * channels, 0.0f);
    pointers_.resize(channels);
    for (std::uint32_t c = 0; c < channels; ++c) {
        pointers_[c] = storage_.data() + static_cast<std::size_t>(stride_) * c + kGuardFrames;
    }
    ++version_;
    return {};
}

std::span<float> Sample::channel(std::uint32_t index) noexcept {
    if (index >= channels_) {
        return {};
    }
    return std::span<float>(storage_.data() + static_cast<std::size_t>(stride_) * index + kGuardFrames,
                            static_cast<std::size_t>(frames_));
}

std::span<const float> Sample::channel(std::uint32_t index) const noexcept {
    if (index >= channels_) {
        return {};
    }
    return std::span<const float>(storage_.data() + static_cast<std::size_t>(stride_) * index + kGuardFrames,
                                  static_cast<std::size_t>(frames_));
}

SourceView Sample::view(double engineSampleRate) const noexcept {
    SourceView view;
    if (channels_ == 0 || frames_ <= 0) {
        return view;
    }
    view.channels = pointers_.data();
    view.mask = SourceView::kLinear;
    view.length = frames_;
    view.writeHead = frames_;
    view.numChannels = channels_;
    view.sampleRateRatio = engineSampleRate > 0.0 ? sampleRate_ / engineSampleRate : 1.0;
    view.version = version_;
    view.kind = SourceKind::Sample;
    return view;
}

base::Status LiveRing::configure(const base::NonRealtime& nrt, std::uint32_t channels, std::uint32_t minFrames) {
    static_cast<void>(nrt);
    if (channels == 0 || channels > 64 || minFrames == 0 || minFrames > (1u << 28)) {
        return base::baseError(base::BaseError::InvalidArgument, "LiveRing: channels 1..64, frames 1..2^28");
    }
    std::uint32_t capacity = 1;
    while (capacity < minFrames) {
        capacity <<= 1;
    }
    channels_ = channels;
    capacity_ = capacity;
    storage_.assign(static_cast<std::size_t>(capacity) * channels, 0.0f);
    pointers_.resize(channels);
    for (std::uint32_t c = 0; c < channels; ++c) {
        pointers_[c] = storage_.data() + static_cast<std::size_t>(capacity) * c;
    }
    writeHead_ = 0;
    return {};
}

void LiveRing::clear() noexcept {
    std::fill(storage_.begin(), storage_.end(), 0.0f);
    writeHead_ = 0;
}

void LiveRing::write(const float* const* in, std::uint32_t frames) noexcept {
    if (capacity_ == 0 || frames == 0) {
        return;
    }
    const std::uint32_t mask = capacity_ - 1;
    for (std::uint32_t c = 0; c < channels_; ++c) {
        float* ring = storage_.data() + static_cast<std::size_t>(capacity_) * c;
        const float* src = in[c];
        std::uint32_t at = static_cast<std::uint32_t>(writeHead_) & mask;
        std::uint32_t remaining = frames;
        std::uint32_t offset = 0;
        while (remaining > 0) {
            const std::uint32_t chunk = std::min(remaining, capacity_ - at);
            std::memcpy(ring + at, src + offset, sizeof(float) * chunk);
            at = (at + chunk) & mask;
            offset += chunk;
            remaining -= chunk;
        }
    }
    writeHead_ += frames;
}

SourceView LiveRing::view() const noexcept {
    SourceView view;
    if (capacity_ == 0) {
        return view;
    }
    view.channels = pointers_.data();
    view.mask = capacity_ - 1;
    view.length = capacity_;
    view.writeHead = writeHead_;
    view.numChannels = channels_;
    view.sampleRateRatio = 1.0;
    view.version = 1;
    view.kind = SourceKind::Ring;
    return view;
}

} // namespace keel::grains
