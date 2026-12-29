#pragma once

#include <cstdint>

// Sample formats at the device and file edges. Internally Keel processes float (ADR-0005);
// integer formats exist only for conversion kernels.

namespace keel::audio {

enum class SampleFormat : uint8_t {
    Float32,
    Float64,
    Int16,
    Int24, ///< packed little-endian, three bytes per sample
    Int32,
};

[[nodiscard]] constexpr uint32_t bytesPerSample(SampleFormat format) noexcept {
    switch (format) {
    case SampleFormat::Float32:
        return 4;
    case SampleFormat::Float64:
        return 8;
    case SampleFormat::Int16:
        return 2;
    case SampleFormat::Int24:
        return 3;
    case SampleFormat::Int32:
        return 4;
    }
    return 0;
}

[[nodiscard]] constexpr bool isFloatFormat(SampleFormat format) noexcept {
    return format == SampleFormat::Float32 || format == SampleFormat::Float64;
}

[[nodiscard]] constexpr const char* sampleFormatName(SampleFormat format) noexcept {
    switch (format) {
    case SampleFormat::Float32:
        return "float32";
    case SampleFormat::Float64:
        return "float64";
    case SampleFormat::Int16:
        return "int16";
    case SampleFormat::Int24:
        return "int24";
    case SampleFormat::Int32:
        return "int32";
    }
    return "unknown";
}

} // namespace keel::audio
