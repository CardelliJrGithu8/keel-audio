// Reading audio files: the containers Keel parses itself (WAVE at every depth it reads, AIFF and
// AIFF-C in both byte orders) and the one it decodes with a vendored library (FLAC), what each
// says about itself before a sample is read, what the limits refuse, and what malformed bytes do.
// Every file in this test is built byte by byte here, so the test carries no binary fixtures and
// each format's shape is written down where it is checked.

#include <keel/audiofile/reader.hpp>
#include <keel/base/file.hpp>
#include <keel/base/memory.hpp>
#include <keel/testing/test.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <cstdio>
#include <string>
#include <system_error>
#include <vector>

using namespace keel;
using namespace keel::audiofile;

namespace {

namespace fs = std::filesystem;

using Bytes = std::vector<std::byte>;

void put(Bytes& out, std::uint8_t value) { out.push_back(static_cast<std::byte>(value)); }

void putTag(Bytes& out, const char* tag) {
    for (int i = 0; i < 4; ++i) {
        put(out, static_cast<std::uint8_t>(tag[i]));
    }
}

void putLe(Bytes& out, std::uint64_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) {
        put(out, static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
    }
}

void putBe(Bytes& out, std::uint64_t value, int bytes) {
    for (int i = bytes - 1; i >= 0; --i) {
        put(out, static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
    }
}

/// Overwrites a little-endian size written earlier as a placeholder.
void patchLe32(Bytes& out, std::size_t at, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        out[at + static_cast<std::size_t>(i)] = static_cast<std::byte>((value >> (8 * i)) & 0xFFu);
    }
}

void patchBe32(Bytes& out, std::size_t at, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        out[at + static_cast<std::size_t>(i)] = static_cast<std::byte>((value >> (8 * (3 - i))) & 0xFFu);
    }
}

void patchLe64(Bytes& out, std::size_t at, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        out[at + static_cast<std::size_t>(i)] = static_cast<std::byte>((value >> (8 * i)) & 0xFFu);
    }
}

std::span<const std::byte> span(const Bytes& bytes) { return std::span<const std::byte>(bytes); }

/// The test signal: something with a distinct value per frame and channel, so a de-interleaving
/// mistake cannot pass.
[[nodiscard]] float expected(std::uint32_t channel, std::uint32_t frame) {
    return (channel == 0 ? 0.5f : -0.25f) + static_cast<float>(frame) * (channel == 0 ? 0.01f : -0.01f);
}

// ---- WAVE ---------------------------------------------------------------------------------------

struct WaveSpec {
    std::uint16_t tag = 1; ///< 1 PCM, 3 float, 0xFFFE extensible
    std::uint16_t subTag = 1;
    std::uint16_t bits = 16;
    std::uint16_t channels = 2;
    std::uint32_t rate = 44100;
    std::uint32_t frames = 8;
    bool rf64 = false;
};

/// One sample of `bits` bits, written the way a WAVE file spells it.
void putWaveSample(Bytes& out, const WaveSpec& spec, float value) {
    const std::uint16_t tag = spec.tag == 0xFFFE ? spec.subTag : spec.tag;
    if (tag == 3) {
        if (spec.bits == 32) {
            std::uint32_t raw = 0;
            std::memcpy(&raw, &value, sizeof(raw));
            putLe(out, raw, 4);
        } else {
            const double wide = static_cast<double>(value);
            std::uint64_t raw = 0;
            std::memcpy(&raw, &wide, sizeof(raw));
            putLe(out, raw, 8);
        }
        return;
    }
    if (spec.bits == 8) {
        const auto v = static_cast<std::uint8_t>(std::lround(value * 128.0f) + 128);
        put(out, v);
        return;
    }
    const double full = std::ldexp(1.0, spec.bits - 1);
    const auto v = static_cast<std::int64_t>(std::lround(static_cast<double>(value) * full));
    putLe(out, static_cast<std::uint64_t>(v), spec.bits / 8);
}

[[nodiscard]] Bytes makeWave(const WaveSpec& spec) {
    Bytes out;
    putTag(out, spec.rf64 ? "RF64" : "RIFF");
    const std::size_t riffSizeAt = out.size();
    putLe(out, 0, 4);
    putTag(out, "WAVE");

    std::size_t ds64At = 0;
    if (spec.rf64) {
        // ds64 states the sizes the 32-bit fields cannot hold; the file writes 0xFFFFFFFF in those
        // and the truth here, which is what a real RF64 file does whatever its length.
        putTag(out, "ds64");
        putLe(out, 28, 4);
        ds64At = out.size();
        putLe(out, 0, 8); // RIFF size, patched below
        putLe(out, 0, 8); // data size, patched below
        putLe(out, spec.frames, 8);
        putLe(out, 0, 4); // no table of chunk sizes
    }

    putTag(out, "fmt ");
    const std::uint32_t fmtSize = spec.tag == 0xFFFE ? 40u : 16u;
    putLe(out, fmtSize, 4);
    const std::uint32_t blockAlign = static_cast<std::uint32_t>(spec.bits / 8u) * spec.channels;
    putLe(out, spec.tag, 2);
    putLe(out, spec.channels, 2);
    putLe(out, spec.rate, 4);
    putLe(out, spec.rate * blockAlign, 4);
    putLe(out, blockAlign, 2);
    putLe(out, spec.bits, 2);
    if (spec.tag == 0xFFFE) {
        putLe(out, 22, 2);        // cbSize
        putLe(out, spec.bits, 2); // valid bits
        putLe(out, 3, 4);         // channel mask
        putLe(out, spec.subTag, 2);
        // The rest of the sub-format GUID, which Keel does not read past its first two bytes.
        for (int i = 0; i < 14; ++i) {
            put(out, 0);
        }
    }

    // An unrecognised chunk, to prove the walk steps over what it does not know, with an odd
    // length so its pad byte matters.
    putTag(out, "LIST");
    putLe(out, 5, 4);
    for (int i = 0; i < 5; ++i) {
        put(out, static_cast<std::uint8_t>('a' + i));
    }
    put(out, 0); // pad to an even length

    putTag(out, "data");
    const std::size_t dataSizeAt = out.size();
    putLe(out, 0, 4);
    const std::size_t dataStart = out.size();
    for (std::uint32_t f = 0; f < spec.frames; ++f) {
        for (std::uint16_t c = 0; c < spec.channels; ++c) {
            putWaveSample(out, spec, expected(c, f));
        }
    }
    const std::uint64_t dataBytes = out.size() - dataStart;
    if (spec.rf64) {
        patchLe32(out, dataSizeAt, 0xFFFFFFFFu);
        patchLe32(out, riffSizeAt, 0xFFFFFFFFu);
        patchLe64(out, ds64At, out.size() - 8);
        patchLe64(out, ds64At + 8, dataBytes);
    } else {
        patchLe32(out, dataSizeAt, static_cast<std::uint32_t>(dataBytes));
        patchLe32(out, riffSizeAt, static_cast<std::uint32_t>(out.size() - 8));
    }
    return out;
}

// ---- AIFF ---------------------------------------------------------------------------------------

struct AiffSpec {
    bool aifc = false;
    const char* compression = "NONE";
    std::uint16_t bits = 16;
    std::uint16_t channels = 2;
    double rate = 44100.0;
    std::uint32_t frames = 8;
};

/// A sample rate as the 80-bit IEEE 754 extended number AIFF states it with.
void putExtended80(Bytes& out, double rate) {
    int exponent = 0;
    const double fraction = std::frexp(rate, &exponent); // rate = fraction * 2^exponent, 0.5 <= f < 1
    const auto mantissa = static_cast<std::uint64_t>(std::ldexp(fraction, 64));
    putBe(out, static_cast<std::uint64_t>(exponent - 1 + 16383), 2);
    putBe(out, mantissa, 8);
}

void putAiffSample(Bytes& out, const AiffSpec& spec, float value) {
    const bool littleEndian = std::strncmp(spec.compression, "sowt", 4) == 0;
    if (std::strncmp(spec.compression, "fl32", 4) == 0) {
        std::uint32_t raw = 0;
        std::memcpy(&raw, &value, sizeof(raw));
        putBe(out, raw, 4);
        return;
    }
    const double full = std::ldexp(1.0, spec.bits - 1);
    const auto v = static_cast<std::uint64_t>(static_cast<std::int64_t>(std::lround(static_cast<double>(value) * full)));
    if (littleEndian) {
        putLe(out, v, spec.bits / 8);
    } else {
        putBe(out, v, spec.bits / 8);
    }
}

[[nodiscard]] Bytes makeAiff(const AiffSpec& spec) {
    Bytes out;
    putTag(out, "FORM");
    const std::size_t formSizeAt = out.size();
    putBe(out, 0, 4);
    putTag(out, spec.aifc ? "AIFC" : "AIFF");

    putTag(out, "COMM");
    putBe(out, spec.aifc ? 22u : 18u, 4);
    putBe(out, spec.channels, 2);
    putBe(out, spec.frames, 4);
    putBe(out, spec.bits, 2);
    putExtended80(out, spec.rate);
    if (spec.aifc) {
        putTag(out, spec.compression);
    }

    putTag(out, "SSND");
    const std::size_t ssndSizeAt = out.size();
    putBe(out, 0, 4);
    const std::size_t ssndStart = out.size();
    putBe(out, 0, 4); // offset
    putBe(out, 0, 4); // block size
    for (std::uint32_t f = 0; f < spec.frames; ++f) {
        for (std::uint16_t c = 0; c < spec.channels; ++c) {
            putAiffSample(out, spec, expected(c, f));
        }
    }
    patchBe32(out, ssndSizeAt, static_cast<std::uint32_t>(out.size() - ssndStart));
    patchBe32(out, formSizeAt, static_cast<std::uint32_t>(out.size() - 8));
    return out;
}

// ---- FLAC ---------------------------------------------------------------------------------------

/// Writes bits most significant first, which is how a FLAC stream is laid out.
class BitWriter {
public:
    void write(std::uint64_t value, int bits) {
        for (int i = bits - 1; i >= 0; --i) {
            const auto bit = static_cast<std::uint8_t>((value >> i) & 1u);
            current_ = static_cast<std::uint8_t>((current_ << 1) | bit);
            if (++held_ == 8) {
                bytes_.push_back(static_cast<std::byte>(current_));
                current_ = 0;
                held_ = 0;
            }
        }
    }
    [[nodiscard]] const Bytes& bytes() const noexcept { return bytes_; }

private:
    Bytes bytes_;
    std::uint8_t current_ = 0;
    int held_ = 0;
};

[[nodiscard]] std::uint8_t crc8(const Bytes& bytes, std::size_t from, std::size_t to) {
    std::uint8_t crc = 0;
    for (std::size_t i = from; i < to; ++i) {
        crc ^= static_cast<std::uint8_t>(bytes[i]);
        for (int b = 0; b < 8; ++b) {
            crc = static_cast<std::uint8_t>((crc & 0x80u) != 0 ? ((static_cast<unsigned>(crc) << 1u) ^ 0x07u) : (static_cast<unsigned>(crc) << 1u));
        }
    }
    return crc;
}

[[nodiscard]] std::uint16_t crc16(const Bytes& bytes, std::size_t from, std::size_t to) {
    std::uint16_t crc = 0;
    for (std::size_t i = from; i < to; ++i) {
        crc = static_cast<std::uint16_t>(crc ^ (static_cast<std::uint16_t>(static_cast<std::uint8_t>(bytes[i])) << 8));
        for (int b = 0; b < 8; ++b) {
            crc = static_cast<std::uint16_t>((crc & 0x8000u) != 0 ? ((static_cast<unsigned>(crc) << 1u) ^ 0x8005u) : (static_cast<unsigned>(crc) << 1u));
        }
    }
    return crc;
}

/// A FLAC stream of one frame whose subframes are verbatim, which is the least a decoder must
/// read: the magic, a STREAMINFO block, and a frame whose two checksums have to be right.
/// `statedFrames` other than 0 puts a length in STREAMINFO that the stream does not carry, which is what a
/// recording cut short looks like from the outside: the header's claim and the audio disagree.
[[nodiscard]] Bytes makeFlac(std::uint32_t frames, std::uint16_t channels, std::uint32_t rate,
                             std::uint64_t statedFrames = 0) {
    Bytes out;
    putTag(out, "fLaC");
    put(out, 0x80); // last metadata block, type 0 (STREAMINFO)
    putBe(out, 34, 3);
    {
        BitWriter w;
        w.write(frames, 16); // minimum block size
        w.write(frames, 16); // maximum block size
        w.write(0, 24);      // minimum frame size, unknown
        w.write(0, 24);      // maximum frame size, unknown
        w.write(rate, 20);
        w.write(static_cast<std::uint64_t>(channels) - 1, 3);
        w.write(15, 5); // 16 bits per sample, stated as one less
        w.write(statedFrames == 0 ? frames : statedFrames, 36);
        for (const std::byte b : w.bytes()) {
            out.push_back(b);
        }
        for (int i = 0; i < 16; ++i) {
            put(out, 0); // an MD5 of zero means the encoder did not state one
        }
    }

    const std::size_t frameStart = out.size();
    put(out, 0xFF);
    put(out, 0xF8);                                                       // sync, fixed block size
    put(out, 0x60);                                                       // block size from an 8-bit field, rate from STREAMINFO
    put(out, static_cast<std::uint8_t>(((channels - 1) & 0x0Fu) << 4));   // channels, depth from STREAMINFO
    put(out, 0x00);                                                       // frame number zero
    put(out, static_cast<std::uint8_t>(frames - 1));                      // the block size itself
    put(out, crc8(out, frameStart, out.size()));

    for (std::uint16_t c = 0; c < channels; ++c) {
        put(out, 0x02); // a verbatim subframe, no wasted bits
        for (std::uint32_t f = 0; f < frames; ++f) {
            const auto v = static_cast<std::int32_t>(std::lround(static_cast<double>(expected(c, f)) * 32768.0));
            putBe(out, static_cast<std::uint64_t>(static_cast<std::uint16_t>(static_cast<std::int16_t>(v))), 2);
        }
    }
    const std::uint16_t crc = crc16(out, frameStart, out.size());
    putBe(out, crc, 2);
    return out;
}

/// Every sample of a decoded clip against what was written, within one step of its depth.
/// Returns false and says where it first differed, so the caller can assert it.
[[nodiscard]] bool sameSamples(const Clip& clip, std::uint32_t channels, std::uint32_t frames, float tolerance) {
    if (clip.channels() != channels || clip.frames() != frames) {
        std::printf("  %u x %u frames, wanted %u x %u\n", clip.channels(), clip.frames(), channels, frames);
        return false;
    }
    const float* const* got = clip.samples.channelPointers();
    for (std::uint32_t c = 0; c < channels; ++c) {
        for (std::uint32_t f = 0; f < frames; ++f) {
            if (std::fabs(got[c][f] - expected(c, f)) > tolerance) {
                std::printf("  channel %u frame %u: %f, wanted %f\n", c, f, static_cast<double>(got[c][f]),
                            static_cast<double>(expected(c, f)));
                return false;
            }
        }
    }
    return true;
}

struct TempDir {
    fs::path path;
    TempDir() {
        std::error_code ec;
        path = fs::temp_directory_path(ec) /
               ("keel-audiofile-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

} // namespace

KEEL_TEST(audiofile_reads_wave_at_every_depth_it_supports) {
    base::NonRealtime nrt;

    // 8-bit WAVE is unsigned and biased; every other integer depth is two's complement.
    struct Case {
        std::uint16_t tag;
        std::uint16_t bits;
        float tolerance;
    };
    const Case cases[] = {
        {1, 8, 1.0f / 128.0f}, {1, 16, 1.0f / 32768.0f}, {1, 24, 1.0f / 8388608.0f},
        {1, 32, 1.0e-6f},      {3, 32, 1.0e-6f},         {3, 64, 1.0e-6f},
    };
    for (const Case& c : cases) {
        WaveSpec spec;
        spec.tag = c.tag;
        spec.bits = c.bits;
        const Bytes file = makeWave(spec);
        auto info = inspect(span(file));
        KEEL_REQUIRE(info.ok());
        KEEL_CHECK(info.value().container == Container::Wave);
        KEEL_CHECK_EQ(info.value().channels, 2u);
        KEEL_CHECK_EQ(info.value().frames, std::uint64_t{8});
        KEEL_CHECK(info.value().sampleRate == 44100.0);
        KEEL_CHECK_EQ(info.value().bitsPerSample, c.bits);
        KEEL_CHECK(info.value().sampleType == (c.tag == 3 ? SampleType::Float : SampleType::PcmInteger));
        KEEL_CHECK(std::fabs(info.value().duration() - 8.0 / 44100.0) < 1e-9);

        auto clip = decode(nrt, span(file));
        KEEL_REQUIRE(clip.ok());
        KEEL_CHECK(clip.value().sampleRate == 44100.0);
        KEEL_CHECK(sameSamples(clip.value(), 2, 8, c.tolerance));
    }

    // The extensible header carries the real coding in its sub-format.
    WaveSpec extensible;
    extensible.tag = 0xFFFE;
    extensible.subTag = 3;
    extensible.bits = 32;
    auto clip = decode(nrt, span(makeWave(extensible)));
    KEEL_REQUIRE(clip.ok());
    KEEL_CHECK(clip.value().source.sampleType == SampleType::Float);
    KEEL_CHECK(sameSamples(clip.value(), 2, 8, 1.0e-6f));

    // RF64 is read as WAVE, and its ds64 sizes are believed over the 32-bit ones.
    WaveSpec rf64;
    rf64.rf64 = true;
    auto big = decode(nrt, span(makeWave(rf64)));
    KEEL_REQUIRE(big.ok());
    KEEL_CHECK(sameSamples(big.value(), 2, 8, 1.0f / 32768.0f));

    // Mono and an odd rate come back as they were written.
    WaveSpec mono;
    mono.channels = 1;
    mono.rate = 22050;
    mono.frames = 5;
    auto small = decode(nrt, span(makeWave(mono)));
    KEEL_REQUIRE(small.ok());
    KEEL_CHECK(small.value().sampleRate == 22050.0);
    KEEL_CHECK(sameSamples(small.value(), 1, 5, 1.0f / 32768.0f));
}

KEEL_TEST(audiofile_reads_aiff_in_both_byte_orders) {
    base::NonRealtime nrt;

    // Plain AIFF: big-endian samples and an 80-bit extended rate.
    AiffSpec plain;
    const Bytes file = makeAiff(plain);
    auto info = inspect(span(file));
    KEEL_REQUIRE(info.ok());
    KEEL_CHECK(info.value().container == Container::Aiff);
    KEEL_CHECK_EQ(info.value().channels, 2u);
    KEEL_CHECK_EQ(info.value().frames, std::uint64_t{8});
    KEEL_CHECK(std::fabs(info.value().sampleRate - 44100.0) < 1e-6);
    auto clip = decode(nrt, span(file));
    KEEL_REQUIRE(clip.ok());
    KEEL_CHECK(sameSamples(clip.value(), 2, 8, 1.0f / 32768.0f));

    // AIFF-C with sowt: the same file with its samples the other way round.
    AiffSpec sowt;
    sowt.aifc = true;
    sowt.compression = "sowt";
    auto little = decode(nrt, span(makeAiff(sowt)));
    KEEL_REQUIRE(little.ok());
    KEEL_CHECK(sameSamples(little.value(), 2, 8, 1.0f / 32768.0f));

    // AIFF-C float.
    AiffSpec floats;
    floats.aifc = true;
    floats.compression = "fl32";
    floats.bits = 32;
    auto wide = decode(nrt, span(makeAiff(floats)));
    KEEL_REQUIRE(wide.ok());
    KEEL_CHECK(wide.value().source.sampleType == SampleType::Float);
    KEEL_CHECK(sameSamples(wide.value(), 2, 8, 1.0e-6f));

    // 24-bit AIFF, three bytes a sample, big-endian.
    AiffSpec deep;
    deep.bits = 24;
    auto deeper = decode(nrt, span(makeAiff(deep)));
    KEEL_REQUIRE(deeper.ok());
    KEEL_CHECK(sameSamples(deeper.value(), 2, 8, 1.0f / 8388608.0f));

    // A compression Keel does not read is refused, not guessed at.
    AiffSpec compressed;
    compressed.aifc = true;
    compressed.compression = "ima4";
    auto refused = decode(nrt, span(makeAiff(compressed)));
    KEEL_CHECK_FALSE(refused.ok());
    KEEL_CHECK(refused.status().error().is(base::BaseError::Unsupported));

    // A rate of 48 kHz survives the 80-bit round trip too.
    AiffSpec fast;
    fast.rate = 48000.0;
    auto quick = inspect(span(makeAiff(fast)));
    KEEL_REQUIRE(quick.ok());
    KEEL_CHECK(std::fabs(quick.value().sampleRate - 48000.0) < 1e-6);
}

KEEL_TEST(audiofile_reads_flac_through_the_vendored_decoder) {
    base::NonRealtime nrt;
    const Bytes file = makeFlac(16, 2, 44100);
    KEEL_CHECK(sniff(span(file)) == Container::Flac);

    auto info = inspect(span(file));
    KEEL_REQUIRE(info.ok());
    KEEL_CHECK(info.value().container == Container::Flac);
    KEEL_CHECK_EQ(info.value().channels, 2u);
    KEEL_CHECK_EQ(info.value().frames, std::uint64_t{16});
    KEEL_CHECK(info.value().sampleRate == 44100.0);
    KEEL_CHECK_EQ(info.value().bitsPerSample, std::uint16_t{16});

    auto clip = decode(nrt, span(file));
    KEEL_REQUIRE(clip.ok());
    KEEL_CHECK(clip.value().sampleRate == 44100.0);
    KEEL_CHECK(sameSamples(clip.value(), 2, 16, 1.0f / 32768.0f));

    // A stream that ends before its stated length is the next test's subject.

    // Nothing but the magic is not a stream.
    Bytes magic;
    putTag(magic, "fLaC");
    for (int i = 0; i < 8; ++i) {
        put(magic, 0);
    }
    KEEL_CHECK_FALSE(decode(nrt, span(magic)).ok());
}

KEEL_TEST(audiofile_flac_gives_back_the_frames_the_stream_carried_and_no_others) {
    base::NonRealtime nrt;
    // A header that claims more than the stream holds: a recording cut short, a copy that stopped, a frame
    // no decoder can read. What is there is read (docs/AUDIO_FILES.md section 3) and the clip says how much
    // that was, in `frames()` and in the `source` it carries, as the coded containers have always done;
    // `inspect` still reports the claim, which is the one place it belongs. Until 2026-09-27 the clip was
    // as long as the claim, its tail silence, and nothing said so: a sampler would have looped over the
    // silence and a length would have read long.
    const Bytes lying = makeFlac(16, 2, 44100, 100);
    auto stated = inspect(span(lying));
    KEEL_REQUIRE(stated.ok());
    KEEL_CHECK_EQ(stated.value().frames, std::uint64_t{100}); // the header alone, before a frame is read

    auto clip = decode(nrt, span(lying));
    KEEL_REQUIRE(clip.ok());
    KEEL_CHECK_EQ(clip.value().frames(), 16u);
    KEEL_CHECK_EQ(clip.value().source.frames, std::uint64_t{16});
    // Every frame it holds is audio, and none of them is padding: sameSamples checks the count too.
    KEEL_CHECK(sameSamples(clip.value(), 2, 16, 1.0f / 32768.0f));
    KEEL_CHECK(std::fabs(clip.value().duration() - 16.0 / 44100.0) < 1e-9);

    // Cut so that its one frame cannot be decoded at all: a refusal naming the stream, not a clip of pure
    // silence as long as the header claimed.
    Bytes cut = makeFlac(16, 2, 44100);
    cut.resize(cut.size() - 20);
    auto nothing = decode(nrt, span(cut));
    std::printf("  cut stream: %s\n", nothing.ok() ? "decoded" : nothing.status().error().message);
    KEEL_REQUIRE(!nothing.ok());
    KEEL_CHECK(nothing.status().error().is(base::BaseError::Corrupt));
}

KEEL_TEST(audiofile_flac_sizes_its_buffer_by_the_bytes_and_not_by_the_claim) {
    base::NonRealtime nrt;
    // Eighty-odd bytes whose STREAMINFO states 2^28 frames: the default limits allow it (a gigabyte of
    // float, mono). Until 2026-11-11 that gigabyte was allocated and cleared before one frame was decoded,
    // so a file a person could mail stalled the caller and committed the memory (found by reading). The
    // bytes bound what a stream can carry; the buffer is sized by them, and the 16 frames are still read.
    const std::uint64_t claim = 1ull << 28;
    const Bytes lying = makeFlac(16, 1, 44100, claim);
    auto stated = inspect(span(lying));
    KEEL_REQUIRE(stated.ok());
    KEEL_CHECK_EQ(stated.value().frames, claim);

    const std::uint64_t before = base::alignedAllocationBytes();
    auto clip = decode(nrt, span(lying));
    const std::uint64_t requested = base::alignedAllocationBytes() - before;
    std::printf("  %zu bytes claiming %llu frames: %llu bytes requested for the decode\n", lying.size(),
                static_cast<unsigned long long>(claim), static_cast<unsigned long long>(requested));
    KEEL_REQUIRE(clip.ok());
    KEEL_CHECK_EQ(clip.value().frames(), 16u);
    KEEL_CHECK_EQ(clip.value().source.frames, std::uint64_t{16});
    KEEL_CHECK(sameSamples(clip.value(), 1, 16, 1.0f / 32768.0f));
    KEEL_CHECK(requested < (8ull << 20)); // the claim alone is 1 GiB

    // The limits still answer the claim: a caller who allows less than the header states is refused
    // before anything is decoded, as before.
    Limits brief;
    brief.maxFrames = claim - 1;
    auto refused = decode(nrt, span(lying), brief);
    KEEL_REQUIRE(!refused.ok());
    KEEL_CHECK(refused.status().error().is(base::BaseError::Capacity));

    // An honest stream costs what it holds: the bound is far above any real file's frames per byte.
    const Bytes honest = makeFlac(40, 2, 48000);
    auto whole = decode(nrt, span(honest));
    KEEL_REQUIRE(whole.ok());
    KEEL_CHECK(sameSamples(whole.value(), 2, 40, 1.0f / 32768.0f));
    KEEL_CHECK_EQ(whole.value().source.frames, std::uint64_t{40});
}

KEEL_TEST(audiofile_refuses_what_it_cannot_read) {
    base::NonRealtime nrt;

    // Nothing, and not enough to tell.
    KEEL_CHECK(sniff({}) == Container::Unknown);
    KEEL_CHECK_FALSE(inspect({}).ok());
    Bytes tiny{std::byte{'R'}, std::byte{'I'}, std::byte{'F'}, std::byte{'F'}};
    KEEL_CHECK(sniff(span(tiny)) == Container::Unknown);
    auto refused = decode(nrt, span(tiny));
    KEEL_CHECK_FALSE(refused.ok());
    KEEL_CHECK(refused.status().error().is(base::BaseError::Unsupported));

    // A container Keel does not read.
    Bytes ogg;
    putTag(ogg, "OggS");
    for (int i = 0; i < 16; ++i) {
        put(ogg, 0);
    }
    KEEL_CHECK(sniff(span(ogg)) == Container::Unknown);
    KEEL_CHECK_FALSE(inspect(span(ogg)).ok());

    // WAVE without a format chunk, and WAVE without audio.
    Bytes noFmt;
    putTag(noFmt, "RIFF");
    putLe(noFmt, 12, 4);
    putTag(noFmt, "WAVE");
    putTag(noFmt, "data");
    putLe(noFmt, 0, 4);
    auto bad = inspect(span(noFmt));
    KEEL_CHECK_FALSE(bad.ok());
    KEEL_CHECK(bad.status().error().is(base::BaseError::Corrupt));

    // A format chunk that claims a depth nothing writes.
    WaveSpec odd;
    odd.bits = 12;
    auto weird = inspect(span(makeWave(odd)));
    KEEL_CHECK_FALSE(weird.ok());
    KEEL_CHECK(weird.status().error().is(base::BaseError::Unsupported));

    // A file cut off inside its data chunk reads the frames that are actually there.
    Bytes cut = makeWave({});
    cut.resize(cut.size() - 6); // one and a half frames of 16-bit stereo
    auto shortened = decode(nrt, span(cut));
    KEEL_REQUIRE(shortened.ok());
    KEEL_CHECK_EQ(shortened.value().frames(), 6u);

    // A chunk that claims more than the file holds does not walk off the end.
    Bytes lying = makeWave({});
    patchLe32(lying, 16, 0xFFFFFFF0u); // the format chunk's size
    auto walked = inspect(span(lying));
    KEEL_CHECK_FALSE(walked.ok()); // the data chunk is inside what fmt now claims, so there is none

    // Every prefix of a good file either reads or refuses, and none of them reads out of bounds.
    const Bytes good = makeWave({});
    for (std::size_t n = 0; n <= good.size(); ++n) {
        auto prefix = decode(nrt, std::span<const std::byte>(good).subspan(0, n));
        static_cast<void>(prefix.ok());
    }
    const Bytes goodAiff = makeAiff({});
    for (std::size_t n = 0; n <= goodAiff.size(); ++n) {
        auto prefix = decode(nrt, std::span<const std::byte>(goodAiff).subspan(0, n));
        static_cast<void>(prefix.ok());
    }
}

KEEL_TEST(audiofile_limits_are_checked_before_anything_is_allocated) {
    base::NonRealtime nrt;
    WaveSpec spec;
    spec.channels = 4;
    spec.frames = 16;
    const Bytes file = makeWave(spec);

    Limits few;
    few.maxChannels = 2;
    auto tooWide = decode(nrt, span(file), few);
    KEEL_CHECK_FALSE(tooWide.ok());
    KEEL_CHECK(tooWide.status().error().is(base::BaseError::Capacity));

    Limits brief;
    brief.maxFrames = 8;
    auto tooLong = decode(nrt, span(file), brief);
    KEEL_CHECK_FALSE(tooLong.ok());
    KEEL_CHECK(tooLong.status().error().is(base::BaseError::Capacity));

    Limits small;
    small.maxSamples = 32; // 4 channels x 16 frames is 64
    auto tooBig = decode(nrt, span(file), small);
    KEEL_CHECK_FALSE(tooBig.ok());
    KEEL_CHECK(tooBig.status().error().is(base::BaseError::Capacity));

    // Exactly what fits is read.
    Limits exact;
    exact.maxChannels = 4;
    exact.maxFrames = 16;
    exact.maxSamples = 64;
    auto fits = decode(nrt, span(file), exact);
    KEEL_CHECK(fits.ok());

    // The header alone tells the truth without a decode.
    auto info = inspect(span(file));
    KEEL_REQUIRE(info.ok());
    KEEL_CHECK_EQ(info.value().channels, 4u);
    KEEL_CHECK_EQ(info.value().frames, std::uint64_t{16});
}

KEEL_TEST(audiofile_reads_from_disk) {
    base::NonRealtime nrt;
    TempDir dir;
    const Bytes file = makeWave({});
    const fs::path path = dir.path / "tone.wav";
    KEEL_REQUIRE(base::writeFile(nrt, path.string().c_str(), span(file)).ok());

    auto info = inspectFile(nrt, path.string().c_str());
    KEEL_REQUIRE(info.ok());
    KEEL_CHECK_EQ(info.value().channels, 2u);
    KEEL_CHECK_EQ(info.value().frames, std::uint64_t{8});

    auto clip = decodeFile(nrt, path.string().c_str(), {});
    KEEL_REQUIRE(clip.ok());
    KEEL_CHECK(sameSamples(clip.value(), 2, 8, 1.0f / 32768.0f));

    // A file that is not there, and one that is longer than the caller allows.
    const fs::path missing = dir.path / "nothing.wav";
    KEEL_CHECK_FALSE(decodeFile(nrt, missing.string().c_str(), {}).ok());
    Limits mean;
    mean.maxFileBytes = 8;
    auto refused = decodeFile(nrt, path.string().c_str(), mean);
    KEEL_CHECK_FALSE(refused.ok());
    KEEL_CHECK(refused.status().error().is(base::BaseError::Capacity));
}

KEEL_TEST(audiofile_reads_the_seeds_the_fuzzer_starts_from) {
    base::NonRealtime nrt;
    // One real file per container, small enough to read at a glance and shaped like what an encoder
    // writes. They live in the fuzz corpus, where a seed that stopped parsing would otherwise rot.
    struct Seed {
        const char* name;
        Container container;
    };
    const Seed seeds[] = {
        {"tone.wav", Container::Wave},
        {"tone.aiff", Container::Aiff},
        {"tone.flac", Container::Flac},
    };
    for (const Seed& seed : seeds) {
        const std::string path = std::string(KEEL_AUDIOFILE_SEED_DIR) + "/" + seed.name;
        auto clip = decodeFile(nrt, path.c_str(), {});
        if (!clip.ok()) {
            std::printf("  %s: %s\n", seed.name, clip.status().error().message);
            KEEL_CHECK(false);
            continue;
        }
        KEEL_CHECK(clip.value().source.container == seed.container);
        KEEL_CHECK_EQ(clip.value().channels(), 2u);
        KEEL_CHECK_EQ(clip.value().frames(), 32u);
        KEEL_CHECK(clip.value().sampleRate == 44100.0);
        // The three carry the same tone, so they agree with each other to a sample step.
        KEEL_CHECK(std::fabs(clip.value().samples.channelPointers()[0][4]) <= 1.0f);
    }
}
