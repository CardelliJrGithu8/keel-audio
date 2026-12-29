#include <keel/spectral/frame_ring.hpp>

#include <keel/base/assert.hpp>

#include <algorithm>
#include <cstring>

namespace keel::spectral {

base::Status FrameRing::configure(const base::NonRealtime& nrt, std::uint32_t frameSize, std::uint32_t hop) {
    static_cast<void>(nrt);
    const bool powerOfTwo = frameSize != 0 && (frameSize & (frameSize - 1)) == 0;
    if (frameSize < 4 || !powerOfTwo) {
        return base::baseError(base::BaseError::InvalidArgument, "FrameRing: frame size must be a power of two >= 4");
    }
    if (hop == 0 || hop > frameSize || frameSize % hop != 0) {
        return base::baseError(base::BaseError::InvalidArgument, "FrameRing: hop must divide the frame size");
    }
    size_ = frameSize;
    hop_ = hop;
    in_.assign(frameSize, 0.0f);
    acc_.assign(frameSize, 0.0f);
    reset();
    return {};
}

void FrameRing::reset() noexcept KEEL_RT {
    std::fill(in_.begin(), in_.end(), 0.0f);
    std::fill(acc_.begin(), acc_.end(), 0.0f);
    pushed_ = 0;
    emitted_ = 0;
    sinceFrame_ = 0;
    frameDue_ = false;
}

std::uint32_t FrameRing::push(const float* in, std::uint32_t count) noexcept KEEL_RT {
    KEEL_EXPECT(size_ != 0);
    if (size_ == 0) {
        return count;
    }
    std::uint32_t consumed = 0;
    while (consumed < count && !frameDue_) {
        const std::uint32_t chunk = std::min(count - consumed, hop_ - sinceFrame_);
        std::uint32_t at = static_cast<std::uint32_t>(pushed_ % size_);
        const std::uint32_t untilWrap = size_ - at;
        if (chunk <= untilWrap) {
            std::memcpy(in_.data() + at, in + consumed, sizeof(float) * chunk);
        } else {
            std::memcpy(in_.data() + at, in + consumed, sizeof(float) * untilWrap);
            std::memcpy(in_.data(), in + consumed + untilWrap, sizeof(float) * (chunk - untilWrap));
        }
        pushed_ += chunk;
        sinceFrame_ += chunk;
        consumed += chunk;
        if (sinceFrame_ == hop_) {
            frameDue_ = true;
        }
    }
    return consumed;
}

void FrameRing::readFrame(float* out) const noexcept KEEL_RT {
    // The frame ends at the push count; (pushed - size + j) mod size == (pushed + j) mod size.
    const std::uint32_t start = static_cast<std::uint32_t>(pushed_ % size_);
    const std::uint32_t untilWrap = size_ - start;
    std::memcpy(out, in_.data() + start, sizeof(float) * untilWrap);
    if (start != 0) {
        std::memcpy(out + untilWrap, in_.data(), sizeof(float) * start);
    }
}

void FrameRing::writeFrame(const float* frame) noexcept KEEL_RT {
    KEEL_EXPECT(frameDue_);
    KEEL_EXPECT(available() == 0); // the driver pulls everything final before it adds a frame
    // Slots of the newest hop samples held output that has been emitted: clear before adding.
    const std::uint32_t end = static_cast<std::uint32_t>(pushed_ % size_); // == (t - size) mod size == t mod size
    std::uint32_t slot = (end + size_ - hop_) % size_;
    for (std::uint32_t j = 0; j < hop_; ++j) {
        acc_[slot] = 0.0f;
        slot = slot + 1 == size_ ? 0 : slot + 1;
    }
    slot = end; // the frame starts at t - size, the same slot as t
    for (std::uint32_t j = 0; j < size_; ++j) {
        acc_[slot] += frame[j];
        slot = slot + 1 == size_ ? 0 : slot + 1;
    }
    frameDue_ = false;
    sinceFrame_ = 0;
}

std::uint32_t FrameRing::available() const noexcept KEEL_RT {
    const std::uint64_t limit = pushed_ - (frameDue_ ? 1 : 0); // host positions below the limit are final
    return limit > emitted_ ? static_cast<std::uint32_t>(limit - emitted_) : 0;
}

std::uint32_t FrameRing::pull(float* out, std::uint32_t count) noexcept KEEL_RT {
    const std::uint32_t n = std::min(count, available());
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint64_t position = emitted_ + i;
        if (position + 1 < size_) {
            out[i] = 0.0f; // before the first complete output sample
        } else {
            out[i] = acc_[static_cast<std::uint32_t>((position + 1 - size_) % size_)];
        }
    }
    emitted_ += n;
    return n;
}

} // namespace keel::spectral
