#include <keel/audiofile/wave_stream.hpp>
#include <keel/dsp/rate_converter.hpp>
#include <keel/render/audio_file.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

namespace {
bool number(const char* text, uint32_t& value) {
    const auto result = std::from_chars(text, text + std::strlen(text), value);
    return result.ec == std::errc{} && *result.ptr == '\0';
}
int fail(const char* message) {
    std::fprintf(stderr, "%s\n", message);
    return 4;
}
} // namespace

int main(int argc, char** argv) {
    uint32_t outputRate = 0, block = 512;
    if (argc < 4 || argc > 5 || !number(argv[3], outputRate) || outputRate < 8000 || outputRate > 192000 ||
        (argc == 5 && (!number(argv[4], block) || block == 0 || block > 4096))) {
        std::fprintf(
            stderr,
            "usage: keel-rate-convert INPUT.wav NEW-OUTPUT.wav OUTPUT-HZ:8000..192000 [block:1..4096]\n");
        return 2;
    }
    std::error_code filesystemError;
    if (std::filesystem::exists(argv[2], filesystemError) || filesystemError) {
        std::fprintf(stderr, "output must be a new file\n");
        return 3;
    }
    keel::base::NonRealtime nrt;
    keel::audiofile::WaveReader reader;
    keel::audiofile::WaveReadLimits limits;
    limits.maxChannels = 2;
    limits.maxReadFrames = 1024;
    const auto opened = reader.open(nrt, argv[1], limits);
    if (!opened) {
        return fail(opened.error().message);
    }
    const auto info = reader.info();
    if (info.frames == 0 || info.sampleRate < 8000 || info.sampleRate > 192000) {
        return fail("unsupported input rate or empty file");
    }
    keel::dsp::RateConversionPlan plan;
    const auto prepared = plan.prepare(nrt, static_cast<uint32_t>(info.sampleRate), outputRate);
    if (!prepared) {
        return fail(prepared.error().message);
    }
    const auto length = plan.outputFrames(info.frames);
    if (!length || length.value() * info.channels * sizeof(float) > (256ull << 20)) {
        return fail("output exceeds the example's 256 MiB budget");
    }
    const auto frames = static_cast<uint32_t>(length.value());
    keel::render::AudioFile output;
    output.sampleRate = outputRate;
    output.resize(info.channels, frames);
    keel::audio::Buffer<float> input(nrt, info.channels, 1024);
    if (!input.valid()) {
        return fail("input scratch allocation failed");
    }
    std::array<keel::dsp::RateConverter<float>, 2> converters;
    std::array<uint32_t, 2> written{};
    for (uint32_t c = 0; c < info.channels; ++c) {
        const auto bound = converters[c].prepare(nrt, plan);
        if (!bound) {
            return fail(bound.error().message);
        }
    }
    for (uint64_t first = 0; first < info.frames;) {
        const auto count = static_cast<uint32_t>(std::min<uint64_t>(1024, info.frames - first));
        const auto read = reader.read(nrt, first, input.view(count));
        if (!read || read.value() != count) {
            return fail("incomplete source read");
        }
        for (uint32_t c = 0; c < info.channels; ++c) {
            for (uint32_t i = 0; i < count; ++i) {
                if (!std::isfinite(input.view(count).at(c, i))) {
                    return fail("non-finite source");
                }
            }
            uint32_t used = 0;
            while (used < count) {
                const auto converted = converters[c].process(
                    {input.view(count).data(c) + used, count - used},
                    {output.channels[c].data() + written[c], std::min(block, frames - written[c])});
                if (converted.error.isSet() || (converted.consumed == 0 && converted.produced == 0)) {
                    return fail("conversion made no progress");
                }
                used += converted.consumed;
                written[c] += converted.produced;
            }
        }
        first += count;
    }
    for (uint32_t c = 0; c < info.channels; ++c) {
        for (;;) {
            const auto flushed = converters[c].flush(
                {output.channels[c].data() + written[c], std::min(block, frames - written[c])});
            if (flushed.error.isSet()) {
                return fail(flushed.error.message);
            }
            written[c] += flushed.produced;
            if (flushed.finished) {
                break;
            }
            if (flushed.produced == 0) {
                return fail("flush made no progress");
            }
        }
        if (written[c] != frames) {
            return fail("unexpected output duration");
        }
        for (float sample : output.channels[c]) {
            if (!std::isfinite(sample)) {
                return fail("non-finite output");
            }
        }
    }
    std::string message;
    if (!keel::render::writeWav(argv[2], output, keel::render::WavFormat::Float32, message)) {
        return fail(message.c_str());
    }
    std::printf("Converted %llu frames at %.0f Hz to %u frames at %u Hz; lookahead %u input frames, table "
                "%llu bytes\n",
                static_cast<unsigned long long>(info.frames), info.sampleRate, frames, outputRate,
                plan.lookaheadInputFrames(), static_cast<unsigned long long>(plan.tableBytes()));
    return 0;
}
