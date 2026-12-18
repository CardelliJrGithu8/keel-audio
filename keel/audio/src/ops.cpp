#include <keel/audio/ops.hpp>

#include <keel/audio/detail/kernels.hpp>

#include <cmath>

namespace keel::audio {

namespace {

uint32_t minimum(uint32_t a, uint32_t b) noexcept KEEL_RT { return a < b ? a : b; }

} // namespace

void clear(View<float> view) noexcept KEEL_RT { fill(view, 0.0f); }

void fill(View<float> view, float value) noexcept KEEL_RT {
    const detail::Kernels& k = detail::kernels();
    for (uint32_t c = 0; c < view.numChannels(); ++c) {
        k.fill(view.data(c), view.numFrames(), value);
    }
}

void copy(View<float> dst, View<const float> src) noexcept KEEL_RT {
    const detail::Kernels& k = detail::kernels();
    const uint32_t channels = minimum(dst.numChannels(), src.numChannels());
    const uint32_t frames = minimum(dst.numFrames(), src.numFrames());
    for (uint32_t c = 0; c < channels; ++c) {
        if (dst.data(c) != src.data(c)) {
            k.copy(dst.data(c), src.data(c), frames);
        }
    }
}

void add(View<float> dst, View<const float> src, float gain) noexcept KEEL_RT {
    const detail::Kernels& k = detail::kernels();
    const uint32_t channels = minimum(dst.numChannels(), src.numChannels());
    const uint32_t frames = minimum(dst.numFrames(), src.numFrames());
    for (uint32_t c = 0; c < channels; ++c) {
        k.addScaled(dst.data(c), src.data(c), frames, gain);
    }
}

void scale(View<float> view, float gain) noexcept KEEL_RT {
    const detail::Kernels& k = detail::kernels();
    for (uint32_t c = 0; c < view.numChannels(); ++c) {
        k.scale(view.data(c), view.numFrames(), gain);
    }
}

void applyRamp(View<float> view, float from, float to) noexcept KEEL_RT {
    const detail::Kernels& k = detail::kernels();
    for (uint32_t c = 0; c < view.numChannels(); ++c) {
        k.ramp(view.data(c), view.numFrames(), from, to);
    }
}

float peak(View<const float> view) noexcept KEEL_RT {
    const detail::Kernels& k = detail::kernels();
    float result = 0.0f;
    for (uint32_t c = 0; c < view.numChannels(); ++c) {
        const float channelPeak = k.peak(view.data(c), view.numFrames());
        result = channelPeak > result ? channelPeak : result;
    }
    return result;
}

float rms(View<const float> view) noexcept KEEL_RT {
    if (view.empty()) {
        return 0.0f;
    }
    const detail::Kernels& k = detail::kernels();
    float sum = 0.0f;
    for (uint32_t c = 0; c < view.numChannels(); ++c) {
        sum += k.sumSquares(view.data(c), view.numFrames());
    }
    const float count = static_cast<float>(view.numChannels()) * static_cast<float>(view.numFrames());
    return std::sqrt(sum / count);
}

bool isFinite(View<const float> view) noexcept KEEL_RT {
    const detail::Kernels& k = detail::kernels();
    for (uint32_t c = 0; c < view.numChannels(); ++c) {
        if (!k.isFinite(view.data(c), view.numFrames())) {
            return false;
        }
    }
    return true;
}

void interleave(View<const float> src, Interleaved<float> dst) noexcept KEEL_RT {
    const uint32_t channels = minimum(src.numChannels(), dst.channels);
    const uint32_t frames = minimum(src.numFrames(), dst.frames);
    if (channels == 2 && dst.channels == 2) {
        detail::kernels().interleave2(src.data(0), src.data(1), dst.data, frames);
        return;
    }
    for (uint32_t f = 0; f < frames; ++f) {
        float* out = dst.data + static_cast<std::size_t>(f) * dst.channels;
        for (uint32_t c = 0; c < channels; ++c) {
            out[c] = src.data(c)[f];
        }
    }
}

void deinterleave(Interleaved<const float> src, View<float> dst) noexcept KEEL_RT {
    const uint32_t channels = minimum(src.channels, dst.numChannels());
    const uint32_t frames = minimum(src.frames, dst.numFrames());
    if (channels == 2 && src.channels == 2) {
        detail::kernels().deinterleave2(src.data, dst.data(0), dst.data(1), frames);
        return;
    }
    for (uint32_t f = 0; f < frames; ++f) {
        const float* in = src.data + static_cast<std::size_t>(f) * src.channels;
        for (uint32_t c = 0; c < channels; ++c) {
            dst.data(c)[f] = in[c];
        }
    }
}

void convertInt16ToFloat(const int16_t* src, float* dst, uint32_t count) noexcept KEEL_RT {
    detail::kernels().int16ToFloat(src, dst, count);
}

void convertFloatToInt16(const float* src, int16_t* dst, uint32_t count) noexcept KEEL_RT {
    detail::kernels().floatToInt16(src, dst, count);
}

void convertInt32ToFloat(const int32_t* src, float* dst, uint32_t count) noexcept KEEL_RT {
    detail::kernels().int32ToFloat(src, dst, count);
}

void convertFloatToInt32(const float* src, int32_t* dst, uint32_t count) noexcept KEEL_RT {
    detail::kernels().floatToInt32(src, dst, count);
}

void convertInt24ToFloat(const unsigned char* src, float* dst, uint32_t count) noexcept KEEL_RT {
    constexpr float kScale = 1.0f / 8388608.0f;
    for (uint32_t i = 0; i < count; ++i) {
        const unsigned char* bytes = src + static_cast<std::size_t>(i) * 3;
        const int32_t raw = static_cast<int32_t>((static_cast<uint32_t>(bytes[0]) << 8) |
                                                 (static_cast<uint32_t>(bytes[1]) << 16) |
                                                 (static_cast<uint32_t>(bytes[2]) << 24)) >> 8; // sign-extend
        dst[i] = static_cast<float>(raw) * kScale;
    }
}

void convertFloatToInt24(const float* src, unsigned char* dst, uint32_t count) noexcept KEEL_RT {
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t bits = static_cast<uint32_t>(integerCode(src[i], 8388608.0));
        unsigned char* bytes = dst + static_cast<std::size_t>(i) * 3;
        bytes[0] = static_cast<unsigned char>(bits & 0xFFu);
        bytes[1] = static_cast<unsigned char>((bits >> 8) & 0xFFu);
        bytes[2] = static_cast<unsigned char>((bits >> 16) & 0xFFu);
    }
}

void convertFloatToDouble(const float* src, double* dst, uint32_t count) noexcept KEEL_RT {
    for (uint32_t i = 0; i < count; ++i) {
        dst[i] = static_cast<double>(src[i]);
    }
}

void convertDoubleToFloat(const double* src, float* dst, uint32_t count) noexcept KEEL_RT {
    for (uint32_t i = 0; i < count; ++i) {
        dst[i] = static_cast<float>(src[i]);
    }
}

const char* activeKernelName() noexcept KEEL_RT { return detail::kernels().name; }

} // namespace keel::audio
