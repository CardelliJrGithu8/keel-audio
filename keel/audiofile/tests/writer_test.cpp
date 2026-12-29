// Writing WAVE (keel/audiofile/writer.hpp): the quantisation the header states, held against the reader
// and against the rule worked out again here; Float32 bit for bit; the rails and non-finite samples;
// seeded triangular dither and its statistics; the header layouts the WAVE specifications ask for,
// byte for byte against layouts written out here from the specification's tables and through the
// strict streaming reader; more than two channels; a UTF-8 path outside ASCII; and the refusals.

#include <keel/audio/buffer.hpp>
#include <keel/audio/ops.hpp>
#include <keel/audiofile/reader.hpp>
#include <keel/audiofile/wave_stream.hpp>
#include <keel/audiofile/writer.hpp>
#include <keel/base/file.hpp>
#include <keel/base/path.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <span>
#include <string>
#include <system_error>
#include <vector>

using namespace keel;
using namespace keel::audiofile;

namespace {

namespace fs = std::filesystem;

using Bytes = std::vector<std::byte>;
using Channels = std::vector<std::vector<float>>;

void put(Bytes& out, std::uint8_t value) {
    out.push_back(static_cast<std::byte>(value));
}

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

[[nodiscard]] std::uint32_t readLe(const Bytes& bytes, std::size_t at, int count) {
    std::uint32_t value = 0;
    for (int i = count - 1; i >= 0; --i) {
        value = (value << 8) | static_cast<std::uint32_t>(bytes[at + static_cast<std::size_t>(i)]);
    }
    return value;
}

[[nodiscard]] int bitsOf(WaveCoding coding) {
    return coding == WaveCoding::Pcm16 ? 16 : coding == WaveCoding::Pcm24 ? 24 : 32;
}

[[nodiscard]] const char* nameOf(WaveCoding coding) {
    return coding == WaveCoding::Pcm16 ? "Pcm16" : coding == WaveCoding::Pcm24 ? "Pcm24" : "Float32";
}

/// The code writer.hpp's rule gives `x` in an integer coding of `bits` bits, worked out here from the
/// rule's words and not from the writer's code: scale by 2^(bits-1), take the nearest whole number with
/// a tie going to the even one (by the floor, the fraction and the floor's parity, where the writer
/// halves a tie), hold the result to the codes that exist; a NaN or an infinity is 0.
[[nodiscard]] std::int64_t ruleCode(float x, int bits) {
    if (!std::isfinite(x)) {
        return 0;
    }
    const double full = std::ldexp(1.0, bits - 1);
    // Held first to a box one step wider than the codes, which cannot change what the rounding and the
    // final hold give but keeps the conversion to an integer in range.
    const double scaled = std::fmin(std::fmax(static_cast<double>(x) * full, -full - 1.0), full + 1.0);
    const double lower = std::floor(scaled);
    const double fraction = scaled - lower; // exact: a float times a power of two has 24 bits
    const bool lowerIsOdd = std::fmod(lower, 2.0) != 0.0;
    const bool up = fraction > 0.5 || (fraction == 0.5 && lowerIsOdd);
    const auto code = static_cast<std::int64_t>(up ? lower + 1.0 : lower);
    const auto top = static_cast<std::int64_t>(full) - 1;
    const auto bottom = -static_cast<std::int64_t>(full);
    return code > top ? top : (code < bottom ? bottom : code);
}

/// What the reader gives back for a code: k / 2^(bits-1), exact in float.
[[nodiscard]] float decodedOf(std::int64_t code, int bits) {
    return static_cast<float>(static_cast<double>(code) / std::ldexp(1.0, bits - 1));
}

/// Deterministic test numbers: a 64-bit LCG (Knuth's MMIX constants), the top bits taken.
class Numbers {
public:
    explicit Numbers(std::uint64_t seed) : state_(seed) {}
    std::uint32_t next() {
        state_ = state_ * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<std::uint32_t>(state_ >> 32);
    }
    /// Uniform on [lo, hi), worked out in double and rounded to float once, so that every float in the
    /// range can come out: in float arithmetic, lo + (hi - lo) * u lands on the coarser grid of its
    /// larger operand and never on the floats between.
    float between(float lo, float hi) {
        const double u = static_cast<double>(next()) * 0x1p-32;
        return static_cast<float>(static_cast<double>(lo) +
                                  (static_cast<double>(hi) - static_cast<double>(lo)) * u);
    }

private:
    std::uint64_t state_;
};

std::vector<std::span<const float>> spansOf(const Channels& channels) {
    std::vector<std::span<const float>> spans;
    for (const std::vector<float>& channel : channels) {
        spans.emplace_back(channel);
    }
    return spans;
}

[[nodiscard]] Bytes encoded(const Channels& channels, double rate, const WaveOptions& options) {
    base::NonRealtime nrt;
    auto bytes = encodeWave(nrt, spansOf(channels), rate, options);
    if (!bytes.ok()) {
        std::printf("  encodeWave refused: %s\n", bytes.status().error().message);
        return {};
    }
    return std::move(bytes).value();
}

[[nodiscard]] WaveOptions optionsFor(WaveCoding coding, Dither dither = Dither::None,
                                     std::uint64_t seed = 0) {
    WaveOptions options;
    options.coding = coding;
    options.dither = dither;
    options.ditherSeed = seed;
    return options;
}

/// The codes a decoded integer file holds, channel by channel, from the reader's exact k / 2^(bits-1).
[[nodiscard]] std::vector<std::vector<std::int64_t>> codesOf(const Clip& clip, int bits) {
    const double full = std::ldexp(1.0, bits - 1);
    std::vector<std::vector<std::int64_t>> codes(clip.channels());
    for (std::uint32_t c = 0; c < clip.channels(); ++c) {
        const float* samples = clip.samples.channelPointers()[c];
        codes[c].resize(clip.frames());
        for (std::uint32_t f = 0; f < clip.frames(); ++f) {
            codes[c][f] = static_cast<std::int64_t>(static_cast<double>(samples[f]) * full);
        }
    }
    return codes;
}

struct TempDir {
    fs::path path;
    TempDir() {
        std::error_code ec;
        path = fs::temp_directory_path(ec) /
               ("keel-audiofile-writer-" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    [[nodiscard]] std::string file(const char* name) const { return base::utf8FromPath(path / name); }
};

/// How many of quantisationSignal's first samples are plain uniform values, with no ties built in.
constexpr std::uint32_t kUniformSamples = 5000;

/// Samples that exercise the rule at `bits` bits: uniform values across and past full scale first, then
/// codes at both ends of the scale and between, ties both ways from both parities of their lower
/// neighbour (where a tie sent away from zero would differ), the rails and just past them, both zeros
/// and a subnormal. The second channel is the first reversed and negated, so a channel mix-up cannot
/// pass.
[[nodiscard]] Channels quantisationSignal(int bits) {
    const auto full = static_cast<std::int64_t>(1) << (bits - 1);
    const double unit = std::ldexp(1.0, 1 - bits); // one step
    Numbers numbers(static_cast<std::uint64_t>(bits));
    std::vector<float> values;
    for (std::uint32_t i = 0; i < kUniformSamples; ++i) {
        values.push_back(numbers.between(-1.05f, 1.05f));
    }
    for (const std::int64_t k : {-full, -full + 1, std::int64_t{-2}, std::int64_t{-1}, std::int64_t{0},
                                 std::int64_t{1}, std::int64_t{2}, full - 2, full - 1}) {
        values.push_back(static_cast<float>(static_cast<double>(k) * unit)); // on the grid
    }
    for (const double tie :
         {0.5, 1.5, 2.5, 3.5, static_cast<double>(full) - 1.5, static_cast<double>(full) - 0.5}) {
        values.push_back(static_cast<float>(tie * unit));
        values.push_back(static_cast<float>(-tie * unit));
    }
    for (int i = 0; i < 2000; ++i) {
        const auto k =
            static_cast<std::int64_t>(numbers.next() % static_cast<std::uint32_t>(2 * full)) - full;
        values.push_back(static_cast<float>(static_cast<double>(k) * unit));         // a code
        values.push_back(static_cast<float>((static_cast<double>(k) + 0.5) * unit)); // a tie above it
    }
    const float specials[] = {
        0.0f,        -0.0f, 1.0e-30f,    -1.0e-30f,    std::numeric_limits<float>::denorm_min(),
        1.0f,        -1.0f, 0.99999994f, -0.99999994f, 1.0000001f,
        -1.0000001f, 2.0f,  -2.0f};
    for (const float x : specials) {
        values.push_back(x);
    }
    Channels channels(2);
    channels[0] = values;
    for (auto it = values.rbegin(); it != values.rend(); ++it) {
        channels[1].push_back(-*it);
    }
    return channels;
}

void checkQuantisation(testing::Context& ctx, WaveCoding coding) {
    const int bits = bitsOf(coding);
    const Channels input = quantisationSignal(bits);
    base::NonRealtime nrt;
    const Bytes file = encoded(input, 48000.0, optionsFor(coding));
    KEEL_REQUIRE(!file.empty());
    auto clip = decode(nrt, file);
    KEEL_REQUIRE(clip.ok());
    KEEL_CHECK_EQ(clip.value().source.bitsPerSample, bits);
    KEEL_CHECK(clip.value().source.sampleType == SampleType::PcmInteger);
    KEEL_CHECK(clip.value().sampleRate == 48000.0);
    KEEL_REQUIRE_EQ(clip.value().channels(), 2u);
    KEEL_REQUIRE_EQ(clip.value().frames(), input[0].size());

    std::size_t wrong = 0;
    for (std::uint32_t c = 0; c < 2; ++c) {
        const float* got = clip.value().samples.channelPointers()[c];
        for (std::uint32_t f = 0; f < clip.value().frames(); ++f) {
            const float x = input[c][f];
            const float wanted = decodedOf(ruleCode(x, bits), bits);
            if (got[f] != wanted) {
                if (wrong == 0) {
                    std::printf("  %s channel %u frame %u: input %.9g read back %.9g, the rule gives %.9g\n",
                                nameOf(coding), c, f, static_cast<double>(x), static_cast<double>(got[f]),
                                static_cast<double>(wanted));
                }
                ++wrong;
            }
        }
    }
    std::printf("  %s: %zu of %zu samples differ from the rule\n", nameOf(coding), wrong,
                2 * input[0].size());
    KEEL_CHECK_EQ(wrong, std::size_t{0});

    // Why a tie goes to the even code. From 0.5 up at 24 bits a float is a code or a tie, so ties are
    // common, and sent away from zero every one of them would move outward. Measured on the first
    // channel's uniform samples from 0.5 to 1, none of them built as a tie: the mean rounding error as
    // written, and as ties away from zero would have made it (each tie +0.5 step, the rest as written).
    const double full = std::ldexp(1.0, bits - 1);
    std::size_t loud = 0;
    std::size_t ties = 0;
    double sumError = 0.0;
    double sumAway = 0.0;
    for (std::uint32_t f = 0; f < kUniformSamples; ++f) {
        const float x = input[0][f];
        if (!(x >= 0.5f && x < 1.0f)) {
            continue;
        }
        const double exact = static_cast<double>(x) * full;
        const double error = static_cast<double>(clip.value().samples.channelPointers()[0][f]) * full - exact;
        const bool tie = exact - std::floor(exact) == 0.5;
        ++loud;
        ties += tie ? 1u : 0u;
        sumError += error;
        sumAway += tie ? 0.5 : error;
    }
    const double meanError = sumError / static_cast<double>(loud);
    std::printf("  %s: %zu of %zu samples from 0.5 to 1 are ties; mean rounding error %+.4f steps, ties away "
                "from zero would make it %+.4f\n",
                nameOf(coding), ties, loud, meanError, sumAway / static_cast<double>(loud));
    KEEL_CHECK(loud > 1000u);
    KEEL_CHECK(std::fabs(meanError) < 0.05);

    // A decoded clip written back at its own depth is the same file: the writer writes the codes the
    // reader read, which is what scaling by 2^(N-1) rather than 2^(N-1) - 1 buys.
    auto again =
        encodeWave(nrt, clip.value().samples.constView(), clip.value().sampleRate, optionsFor(coding));
    KEEL_REQUIRE(again.ok());
    KEEL_CHECK(again.value() == file);
}

} // namespace

KEEL_TEST(audiofile_writes_24_bit_pcm_that_reads_back_as_the_stated_rounding) {
    checkQuantisation(ctx, WaveCoding::Pcm24);
}

KEEL_TEST(audiofile_writes_16_bit_pcm_that_reads_back_as_the_stated_rounding) {
    checkQuantisation(ctx, WaveCoding::Pcm16);
}

KEEL_TEST(audiofile_writer_and_the_device_edge_give_one_code_for_one_sample) {
    // One float-to-integer rule in Keel (audio::integerCode): what this writer puts in a file is what
    // keel/audio's conversions hand a device. The same samples through both, code for code. Until
    // 2026-09-27 the device kernels scaled by 2^(N-1) - 1, and a sample above half scale went to the
    // file as one code and to the device as another.
    base::NonRealtime nrt;
    for (const WaveCoding coding : {WaveCoding::Pcm16, WaveCoding::Pcm24}) {
        const int bits = bitsOf(coding);
        const Channels input = quantisationSignal(bits);
        const Bytes file = encoded(input, 48000.0, optionsFor(coding));
        KEEL_REQUIRE(!file.empty());
        auto clip = decode(nrt, file);
        KEEL_REQUIRE(clip.ok());
        const auto fileCodes = codesOf(clip.value(), bits);
        KEEL_REQUIRE_EQ(fileCodes.size(), input.size());

        std::size_t differing = 0;
        std::size_t counted = 0;
        for (std::size_t c = 0; c < input.size(); ++c) {
            const auto count = static_cast<std::uint32_t>(input[c].size());
            std::vector<std::int64_t> device(count);
            if (coding == WaveCoding::Pcm16) {
                std::vector<std::int16_t> codes(count);
                audio::convertFloatToInt16(input[c].data(), codes.data(), count);
                for (std::uint32_t f = 0; f < count; ++f) {
                    device[f] = codes[f];
                }
            } else {
                std::vector<unsigned char> packed(3 * static_cast<std::size_t>(count));
                audio::convertFloatToInt24(input[c].data(), packed.data(), count);
                for (std::uint32_t f = 0; f < count; ++f) {
                    const unsigned char* at = packed.data() + static_cast<std::size_t>(f) * 3;
                    device[f] = static_cast<std::int32_t>((static_cast<std::uint32_t>(at[0]) << 8) |
                                                         (static_cast<std::uint32_t>(at[1]) << 16) |
                                                         (static_cast<std::uint32_t>(at[2]) << 24)) >>
                                8;
                }
            }
            for (std::uint32_t f = 0; f < count; ++f) {
                if (device[f] != fileCodes[c][f]) {
                    if (differing == 0) {
                        std::printf("  %s channel %zu frame %u: input %.9g to the file as %lld, to a "
                                    "device as %lld\n",
                                    nameOf(coding), c, f, static_cast<double>(input[c][f]),
                                    static_cast<long long>(fileCodes[c][f]),
                                    static_cast<long long>(device[f]));
                    }
                    ++differing;
                }
                ++counted;
            }
        }
        std::printf("  %s: %zu of %zu samples reach a file and a device as different codes\n",
                    nameOf(coding), differing, counted);
        KEEL_CHECK_EQ(differing, std::size_t{0});
    }
}

KEEL_TEST(audiofile_writes_float_samples_bit_for_bit) {
    base::NonRealtime nrt;
    std::vector<float> values = {0.0f,
                                 -0.0f,
                                 std::numeric_limits<float>::denorm_min(),
                                 -std::numeric_limits<float>::denorm_min(),
                                 std::numeric_limits<float>::min(),
                                 1.0e-30f,
                                 0.5f,
                                 1.0f,
                                 -1.0f,
                                 1.5f,
                                 -7.25f,
                                 1.0e30f,
                                 std::numeric_limits<float>::max(),
                                 std::numeric_limits<float>::lowest()};
    // Finite floats of every exponent: random bit patterns, an exponent field of all ones moved down one.
    Numbers numbers(32);
    for (int i = 0; i < 20000; ++i) {
        std::uint32_t bits = numbers.next();
        if ((bits & 0x7F800000u) == 0x7F800000u) {
            bits &= ~0x00800000u;
        }
        values.push_back(std::bit_cast<float>(bits));
    }
    Channels input(2);
    input[0] = values;
    input[1].assign(values.rbegin(), values.rend());
    const Bytes file = encoded(input, 96000.0, optionsFor(WaveCoding::Float32));
    KEEL_REQUIRE(!file.empty());
    auto clip = decode(nrt, file);
    KEEL_REQUIRE(clip.ok());
    KEEL_CHECK(clip.value().source.sampleType == SampleType::Float);
    KEEL_CHECK_EQ(clip.value().source.bitsPerSample, 32);
    KEEL_REQUIRE_EQ(clip.value().frames(), values.size());
    std::size_t wrong = 0;
    for (std::uint32_t c = 0; c < 2; ++c) {
        const float* got = clip.value().samples.channelPointers()[c];
        for (std::uint32_t f = 0; f < clip.value().frames(); ++f) {
            if (std::bit_cast<std::uint32_t>(got[f]) != std::bit_cast<std::uint32_t>(input[c][f])) {
                if (wrong == 0) {
                    std::printf("  channel %u frame %u: bits %08x read back as %08x\n", c, f,
                                std::bit_cast<std::uint32_t>(input[c][f]),
                                std::bit_cast<std::uint32_t>(got[f]));
                }
                ++wrong;
            }
        }
    }
    KEEL_CHECK_EQ(wrong, std::size_t{0});
    // Dither is for the integer codings: asked for with Float32, it changes nothing.
    KEEL_CHECK(encoded(input, 96000.0, optionsFor(WaveCoding::Float32, Dither::Triangular, 5)) == file);
}

KEEL_TEST(audiofile_writer_holds_integer_codings_at_the_rails_and_writes_non_finite_samples_as_zero) {
    base::NonRealtime nrt;
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    // What the reader must give back: 'T' the top code (one step short of 1), 'B' -1.0 exactly, 'b' -1.0
    // or, dithered, one step above it (the dither can lift -1.0 off the bottom code; nothing can lift
    // anything past the top), '0' positive zero, '=' the input's own bits (Float32 only).
    struct Case {
        float input;
        char integer;
        char floating;
    };
    const Case cases[] = {
        {1.0f, 'T', '='},     {1.5f, 'T', '='},
        {1.0e30f, 'T', '='},  {std::numeric_limits<float>::max(), 'T', '='},
        {-1.0f, 'b', '='},    {-1.5f, 'B', '='},
        {-1.0e30f, 'B', '='}, {std::numeric_limits<float>::lowest(), 'B', '='},
        {inf, '0', '0'},      {-inf, '0', '0'},
        {nan, '0', '0'},      {-nan, '0', '0'},
    };
    Channels input(1);
    for (const Case& c : cases) {
        input[0].push_back(c.input);
    }

    for (const WaveCoding coding : {WaveCoding::Pcm16, WaveCoding::Pcm24}) {
        const int bits = bitsOf(coding);
        const float top = decodedOf((std::int64_t{1} << (bits - 1)) - 1, bits);
        const float stepAboveBottom = decodedOf(-(std::int64_t{1} << (bits - 1)) + 1, bits);
        for (const Dither dither : {Dither::None, Dither::Triangular}) {
            auto clip = decode(nrt, encoded(input, 44100.0, optionsFor(coding, dither, 11)));
            KEEL_REQUIRE(clip.ok());
            const float* got = clip.value().samples.channelPointers()[0];
            for (std::size_t i = 0; i < std::size(cases); ++i) {
                const char want = cases[i].integer;
                const std::uint32_t bitsGot = std::bit_cast<std::uint32_t>(got[i]);
                bool ok = false;
                if (want == 'T') {
                    ok = got[i] == top;
                } else if (want == 'B') {
                    ok = got[i] == -1.0f;
                } else if (want == 'b') {
                    ok = got[i] == -1.0f || (dither == Dither::Triangular && got[i] == stepAboveBottom);
                } else {
                    ok = bitsGot == 0; // +0, not a dithered step and not -0
                }
                if (!ok) {
                    std::printf("  %s %s: input %g read back %.9g (bits %08x), wanted '%c'\n", nameOf(coding),
                                dither == Dither::None ? "rounded" : "dithered",
                                static_cast<double>(cases[i].input), static_cast<double>(got[i]), bitsGot,
                                want);
                }
                KEEL_CHECK(ok);
            }
        }
    }

    // Float32 holds nothing at the rails - it is the coding that keeps what lies past them - and writes a
    // NaN or an infinity as +0.
    auto clip = decode(nrt, encoded(input, 44100.0, optionsFor(WaveCoding::Float32)));
    KEEL_REQUIRE(clip.ok());
    const float* got = clip.value().samples.channelPointers()[0];
    for (std::size_t i = 0; i < std::size(cases); ++i) {
        const std::uint32_t wanted =
            cases[i].floating == '=' ? std::bit_cast<std::uint32_t>(cases[i].input) : 0u;
        if (std::bit_cast<std::uint32_t>(got[i]) != wanted) {
            std::printf("  Float32: input %g read back bits %08x, wanted %08x\n",
                        static_cast<double>(cases[i].input), std::bit_cast<std::uint32_t>(got[i]), wanted);
        }
        KEEL_CHECK_EQ(std::bit_cast<std::uint32_t>(got[i]), wanted);
    }
}

namespace {

/// The dither at one depth over three channels of 2^17 frames - two carrying the same sine, one a ramp,
/// all inside full scale so that nothing is held at a rail - against the undithered rounding and the
/// exact scaled input. Triangular dither of two steps peak to peak predicts: every dithered code within
/// one step of the rounded one, the error against the exact input under 1.5 steps, its mean zero and
/// its RMS half a step (a twelfth of a step squared from the rounding plus a sixth from the dither).
void checkDither(testing::Context& ctx, WaveCoding coding, const TempDir& dir) {
    const int bits = bitsOf(coding);
    const double full = std::ldexp(1.0, bits - 1);
    constexpr std::uint32_t kFrames = 1u << 17;
    Channels input(3, std::vector<float>(kFrames));
    for (std::uint32_t f = 0; f < kFrames; ++f) {
        const double t = static_cast<double>(f);
        const auto sine =
            static_cast<float>(0.5 * std::sin(2.0 * 3.14159265358979323846 * 997.0 * t / 48000.0));
        input[0][f] = sine;
        input[1][f] = sine;
        input[2][f] = static_cast<float>(-0.25 + 0.5 * t / kFrames);
    }
    const Bytes rounded = encoded(input, 48000.0, optionsFor(coding));
    const Bytes seven = encoded(input, 48000.0, optionsFor(coding, Dither::Triangular, 7));
    const Bytes sevenAgain = encoded(input, 48000.0, optionsFor(coding, Dither::Triangular, 7));
    const Bytes eight = encoded(input, 48000.0, optionsFor(coding, Dither::Triangular, 8));
    KEEL_REQUIRE(!rounded.empty() && !seven.empty() && !sevenAgain.empty() && !eight.empty());
    KEEL_CHECK(seven == sevenAgain); // the same samples and seed, the same bytes
    WaveOptions defaults;
    defaults.coding = coding;
    KEEL_CHECK(encoded(input, 48000.0, defaults) == rounded); // no dither unless asked

    base::NonRealtime nrt;
    auto dithered = decode(nrt, seven);
    auto reseeded = decode(nrt, eight);
    auto plain = decode(nrt, rounded);
    KEEL_REQUIRE(dithered.ok() && reseeded.ok() && plain.ok());
    const auto q = codesOf(dithered.value(), bits);
    const auto q8 = codesOf(reseeded.value(), bits);
    const auto q0 = codesOf(plain.value(), bits);

    std::size_t seedsDiffer = 0;
    std::size_t channelsDiffer = 0;
    std::size_t pastOneStep = 0;
    std::size_t pastBound = 0;
    std::size_t offRule = 0;
    double sumError = 0.0;
    double sumSquares = 0.0;
    double sumShift = 0.0;
    std::int64_t widestShift = 0;
    for (std::uint32_t c = 0; c < 3; ++c) {
        for (std::uint32_t f = 0; f < kFrames; ++f) {
            const double exact = static_cast<double>(input[c][f]) * full;
            const double error = static_cast<double>(q[c][f]) - exact;
            const std::int64_t shift = q[c][f] - q0[c][f];
            sumError += error;
            sumSquares += error * error;
            sumShift += static_cast<double>(shift);
            widestShift = std::max(widestShift, shift < 0 ? -shift : shift);
            pastOneStep += (shift > 1 || shift < -1) ? 1u : 0u;
            pastBound += std::fabs(error) >= 1.5 ? 1u : 0u;
            seedsDiffer += q[c][f] != q8[c][f] ? 1u : 0u;
            offRule += q0[c][f] != ruleCode(input[c][f], bits) ? 1u : 0u;
        }
    }
    for (std::uint32_t f = 0; f < kFrames; ++f) {
        channelsDiffer += q[0][f] != q[1][f] ? 1u : 0u;
    }
    const double samples = 3.0 * kFrames;
    const double mean = sumError / samples;
    const double rms = std::sqrt(sumSquares / samples);
    const double meanShift = sumShift / samples;
    std::printf(
        "  %s dither: seeds 7 and 8 differ in %zu of %.0f samples; the two equal channels in %zu of %u "
        "frames; widest |dithered - rounded| %lld step(s), %zu past one; |error| >= 1.5 steps %zu; error "
        "mean %.5f, rms %.5f steps (TPDF predicts 0 and 0.5); mean shift %.5f\n",
        nameOf(coding), seedsDiffer, samples, channelsDiffer, kFrames, static_cast<long long>(widestShift),
        pastOneStep, pastBound, mean, rms, meanShift);
    KEEL_CHECK_EQ(offRule, std::size_t{0});
    KEEL_CHECK_EQ(pastOneStep, std::size_t{0});
    KEEL_CHECK_EQ(pastBound, std::size_t{0});
    KEEL_CHECK(static_cast<double>(seedsDiffer) > samples / 4.0);
    KEEL_CHECK(channelsDiffer > kFrames / 4u);
    KEEL_CHECK(std::fabs(mean) < 0.01);
    KEEL_CHECK(std::fabs(meanShift) < 0.01);
    KEEL_CHECK(rms > 0.48 && rms < 0.52);

    // Written a block at a time, the same bytes as the whole encode: the noise belongs to the frame, not
    // to the block the frame was written in. 2^17 frames of three channels is several 64 KiB blocks.
    const std::string path = dir.file(coding == WaveCoding::Pcm16 ? "dither16.wav" : "dither24.wav");
    KEEL_REQUIRE(
        writeWaveFile(nrt, path.c_str(), spansOf(input), 48000.0, optionsFor(coding, Dither::Triangular, 7))
            .ok());
    auto onDisk = base::readFile(nrt, path.c_str());
    KEEL_REQUIRE(onDisk.ok());
    KEEL_CHECK(onDisk.value() == seven);
}

} // namespace

KEEL_TEST(audiofile_writer_dither_is_triangular_seeded_and_the_same_in_every_block) {
    TempDir dir;
    checkDither(ctx, WaveCoding::Pcm16, dir);
    checkDither(ctx, WaveCoding::Pcm24, dir);
}

namespace {

/// The header the WAVE specifications give for this shape, written out field by field from their
/// tables (Kabal's PCM, non-PCM and extensible layouts, docs/AUDIO_FILES.md §8; Microsoft's
/// WAVEFORMATEXTENSIBLE), not from the writer: everything up to the first sample.
[[nodiscard]] Bytes specifiedHeader(WaveCoding coding, std::uint32_t channels, std::uint32_t rate,
                                    std::uint32_t frames) {
    const auto bits = static_cast<std::uint32_t>(bitsOf(coding));
    const bool floating = coding == WaveCoding::Float32;
    const bool extensible = channels > 2 || (bits > 16 && !floating); // past stereo, or PCM past 16 bits
    const std::uint32_t block = channels * bits / 8;
    const std::uint32_t data = block * frames;
    const std::uint32_t pad = data & 1u;
    const std::uint32_t formatSize = extensible ? 40 : floating ? 18 : 16;
    const bool fact = extensible || floating; // every format but WAVE_FORMAT_PCM
    Bytes out;
    putTag(out, "RIFF");
    putLe(out, 4 + (8 + formatSize) + (fact ? 12 : 0) + (8 + data + pad), 4);
    putTag(out, "WAVE");
    putTag(out, "fmt ");
    putLe(out, formatSize, 4);
    putLe(out, extensible ? 0xFFFE : floating ? 3 : 1, 2); // wFormatTag
    putLe(out, channels, 2);
    putLe(out, rate, 4);
    putLe(out, rate * block, 4); // nAvgBytesPerSec
    putLe(out, block, 2);        // nBlockAlign
    putLe(out, bits, 2);
    if (extensible) {
        putLe(out, 22, 2);                                               // cbSize
        putLe(out, bits, 2);                                             // wValidBitsPerSample
        putLe(out, channels == 1 ? 0x4u : channels == 2 ? 0x3u : 0u, 4); // dwChannelMask
        putLe(out, floating ? 3 : 1, 4);                                 // SubFormat Data1
        putLe(out, 0x0000, 2);                                           // Data2
        putLe(out, 0x0010, 2);                                           // Data3
        constexpr std::uint8_t kData4[] = {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};
        for (const std::uint8_t byte : kData4) {
            put(out, byte);
        }
    } else if (floating) {
        putLe(out, 0, 2); // cbSize: present, and zero
    }
    if (fact) {
        putTag(out, "fact");
        putLe(out, 4, 4);
        putLe(out, frames, 4); // dwSampleLength, the samples per channel
    }
    putTag(out, "data");
    putLe(out, data, 4);
    return out;
}

/// Opens `file` with the strict streaming reader - which checks the RIFF size against the file, every
/// chunk's padding, the byte rate and block alignment against the channels and depth, and the whole
/// sub-format GUID - and checks it reads what the resident reader read.
void checkStrictReader(testing::Context& ctx, const TempDir& dir, const Bytes& file, const Clip& resident,
                       const char* what) {
    base::NonRealtime nrt;
    const std::string path = dir.file("strict.wav");
    KEEL_REQUIRE(base::writeFile(nrt, path.c_str(), file).ok());
    WaveReader reader;
    const base::Status opened = reader.open(nrt, path.c_str());
    if (!opened.ok()) {
        std::printf("  %s: the streaming reader refused it: %s\n", what, opened.error().message);
    }
    KEEL_REQUIRE(opened.ok());
    KEEL_CHECK_EQ(reader.info().channels, resident.channels());
    KEEL_CHECK_EQ(reader.info().frames, std::uint64_t{resident.frames()});
    KEEL_CHECK_EQ(reader.info().bitsPerSample, resident.source.bitsPerSample);
    KEEL_CHECK(reader.info().sampleType == resident.source.sampleType);
    KEEL_CHECK(reader.info().sampleRate == resident.sampleRate);
    audio::Buffer<float> streamed(nrt, resident.channels(), resident.frames());
    auto read = reader.read(nrt, 0, streamed.view());
    KEEL_REQUIRE(read.ok());
    KEEL_CHECK_EQ(read.value(), resident.frames());
    std::size_t differ = 0;
    for (std::uint32_t c = 0; c < resident.channels(); ++c) {
        for (std::uint32_t f = 0; f < resident.frames(); ++f) {
            const float a = streamed.view().at(c, f);
            const float b = resident.samples.channelPointers()[c][f];
            differ += std::bit_cast<std::uint32_t>(a) != std::bit_cast<std::uint32_t>(b) ? 1u : 0u;
        }
    }
    KEEL_CHECK_EQ(differ, std::size_t{0});
}

} // namespace

KEEL_TEST(audiofile_writer_headers_follow_the_wave_specifications) {
    base::NonRealtime nrt;
    TempDir dir;
    for (const WaveCoding coding : {WaveCoding::Pcm16, WaveCoding::Pcm24, WaveCoding::Float32}) {
        for (const std::uint32_t channels : {1u, 2u, 3u}) {
            // Five frames make an odd data chunk wherever a sample is three bytes and the channels odd.
            for (const std::uint32_t frames : {5u, 6u}) {
                Channels input(channels, std::vector<float>(frames));
                for (std::uint32_t c = 0; c < channels; ++c) {
                    for (std::uint32_t f = 0; f < frames; ++f) {
                        input[c][f] = 0.25f * static_cast<float>(c) - 0.0625f * static_cast<float>(f);
                    }
                }
                const Bytes file = encoded(input, 44100.0, optionsFor(coding));
                const Bytes header = specifiedHeader(coding, channels, 44100, frames);
                const std::size_t data = static_cast<std::size_t>(channels) * frames * static_cast<std::size_t>(bitsOf(coding) / 8);
                const std::size_t pad = data & 1u;
                KEEL_CHECK_EQ(file.size(), header.size() + data + pad);
                auto size = waveFileBytes(channels, frames, coding);
                KEEL_CHECK(size.ok() && size.value() == file.size());
                std::size_t firstDifference = header.size();
                for (std::size_t i = 0; i < header.size() && i < file.size(); ++i) {
                    if (file[i] != header[i]) {
                        firstDifference = i;
                        break;
                    }
                }
                if (firstDifference != header.size()) {
                    std::printf(
                        "  %s, %u channel(s), %u frames: header byte %zu is %02x, the specification's %02x\n",
                        nameOf(coding), channels, frames, firstDifference,
                        static_cast<unsigned>(file[firstDifference]),
                        static_cast<unsigned>(header[firstDifference]));
                }
                KEEL_CHECK_EQ(firstDifference, header.size());
                if (pad != 0 && !file.empty()) {
                    KEEL_CHECK(file.back() == std::byte{0}); // the pad byte
                }
                auto clip = decode(nrt, file);
                KEEL_REQUIRE(clip.ok());
                checkStrictReader(ctx, dir, file, clip.value(), nameOf(coding));
            }
        }
    }
}

KEEL_TEST(audiofile_writes_more_than_two_channels_as_wave_format_extensible) {
    base::NonRealtime nrt;
    TempDir dir;
    constexpr std::uint32_t kFrames = 257;
    for (const WaveCoding coding : {WaveCoding::Pcm16, WaveCoding::Pcm24, WaveCoding::Float32}) {
        const int bits = bitsOf(coding);
        for (const std::uint32_t channels : {3u, 6u, 8u}) {
            // A different value in every channel and frame, so that an order or an interleaving mistake
            // cannot pass.
            Channels input(channels, std::vector<float>(kFrames));
            for (std::uint32_t c = 0; c < channels; ++c) {
                for (std::uint32_t f = 0; f < kFrames; ++f) {
                    input[c][f] = (static_cast<float>(c) - 3.5f) * 0.12f + 0.0007f * static_cast<float>(f);
                }
            }
            const Bytes file = encoded(input, 48000.0, optionsFor(coding));
            KEEL_REQUIRE(file.size() > 60);
            KEEL_CHECK_EQ(readLe(file, 20, 2), 0xFFFEu); // WAVE_FORMAT_EXTENSIBLE
            KEEL_CHECK_EQ(readLe(file, 22, 2), channels);
            KEEL_CHECK_EQ(readLe(file, 40, 4), 0u); // no speaker positions
            KEEL_CHECK_EQ(readLe(file, 44, 2), coding == WaveCoding::Float32 ? 3u : 1u); // the real tag

            auto clip = decode(nrt, file);
            KEEL_REQUIRE(clip.ok());
            KEEL_REQUIRE_EQ(clip.value().channels(), channels);
            KEEL_REQUIRE_EQ(clip.value().frames(), kFrames);
            KEEL_CHECK_EQ(clip.value().source.bitsPerSample, bits);
            std::size_t wrong = 0;
            for (std::uint32_t c = 0; c < channels; ++c) {
                for (std::uint32_t f = 0; f < kFrames; ++f) {
                    const float x = input[c][f];
                    const float wanted =
                        coding == WaveCoding::Float32 ? x : decodedOf(ruleCode(x, bits), bits);
                    wrong += clip.value().samples.channelPointers()[c][f] != wanted ? 1u : 0u;
                }
            }
            if (wrong != 0) {
                std::printf("  %s, %u channels: %zu samples wrong\n", nameOf(coding), channels, wrong);
            }
            KEEL_CHECK_EQ(wrong, std::size_t{0});
            checkStrictReader(ctx, dir, file, clip.value(), nameOf(coding));
        }
    }
}

// A product writes where its editor's dialog or a drop pointed, a UTF-8 path (keel/base/path.hpp). The
// file must appear under that name, found and read through the file system's own wide name: a narrow
// write and a narrow read would agree with each other on a code-page misreading of it.
KEEL_TEST(audiofile_writes_to_a_utf8_path_outside_ascii) {
    base::NonRealtime nrt;
    TempDir dir;
    // U+97F3 is outside code page 1252; U+00E9 is inside it, and still not ASCII.
    const fs::path target = dir.path / fs::path(u8"音 été.wav");
    const std::u8string utf8 = target.u8string();
    const std::string path(reinterpret_cast<const char*>(utf8.data()), utf8.size());

    Channels input(2, std::vector<float>(1000));
    for (std::uint32_t f = 0; f < 1000; ++f) {
        input[0][f] = static_cast<float>(0.7 * std::sin(0.05 * f));
        input[1][f] = static_cast<float>(-0.4 * std::cos(0.031 * f));
    }
    const WaveOptions options = optionsFor(WaveCoding::Pcm24);
    KEEL_REQUIRE(writeWaveFile(nrt, path.c_str(), spansOf(input), 48000.0, options).ok());

    std::error_code ec;
    KEEL_CHECK(fs::exists(target, ec));
    std::ifstream stream(target, std::ios::binary);
    KEEL_REQUIRE(stream.is_open());
    const std::vector<char> chars((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    Bytes onDisk(chars.size());
    std::memcpy(onDisk.data(), chars.data(), chars.size());
    KEEL_CHECK(onDisk == encoded(input, 48000.0, options));

    // And the reader opens it by the same UTF-8 text.
    auto clip = decodeFile(nrt, path.c_str());
    KEEL_REQUIRE(clip.ok());
    KEEL_REQUIRE_EQ(clip.value().frames(), 1000u);
    std::size_t wrong = 0;
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (std::uint32_t f = 0; f < 1000; ++f) {
            wrong += clip.value().samples.channelPointers()[c][f] != decodedOf(ruleCode(input[c][f], 24), 24)
                         ? 1u
                         : 0u;
        }
    }
    KEEL_CHECK_EQ(wrong, std::size_t{0});
}

KEEL_TEST(audiofile_writer_refuses_what_plain_riff_cannot_hold) {
    base::NonRealtime nrt;
    TempDir dir;
    using base::BaseError;
    const auto refusedWith = [](const auto& result, BaseError code) {
        return !result.ok() && result.status().error().is(code);
    };
    const auto statusIs = [](const base::Status& status, BaseError code) {
        return !status.ok() && status.error().is(code);
    };

    // No channels, whichever way they come.
    const std::vector<std::span<const float>> none;
    KEEL_CHECK(refusedWith(encodeWave(nrt, none, 48000.0), BaseError::InvalidArgument));
    KEEL_CHECK(refusedWith(encodeWave(nrt, audio::View<const float>{}, 48000.0), BaseError::InvalidArgument));
    KEEL_CHECK(refusedWith(waveFileBytes(0, 10, WaveCoding::Pcm16), BaseError::InvalidArgument));

    // Channels of different lengths: refused before the file is opened, so an existing file keeps its
    // bytes and a new one is never created.
    const std::vector<float> ten(10, 0.25f);
    const std::vector<float> nine(9, 0.25f);
    const std::vector<std::span<const float>> ragged = {std::span<const float>(ten),
                                                        std::span<const float>(nine)};
    const std::vector<std::span<const float>> good = {std::span<const float>(ten),
                                                      std::span<const float>(ten)};
    KEEL_CHECK(refusedWith(encodeWave(nrt, ragged, 48000.0), BaseError::InvalidArgument));
    const std::string existing = dir.file("existing.wav");
    KEEL_REQUIRE(writeWaveFile(nrt, existing.c_str(), good, 48000.0).ok());
    auto before = base::readFile(nrt, existing.c_str());
    KEEL_REQUIRE(before.ok());
    KEEL_CHECK(statusIs(writeWaveFile(nrt, existing.c_str(), ragged, 48000.0), BaseError::InvalidArgument));
    auto after = base::readFile(nrt, existing.c_str());
    KEEL_REQUIRE(after.ok());
    KEEL_CHECK(after.value() == before.value());
    const std::string fresh = dir.file("never.wav");
    KEEL_CHECK(statusIs(writeWaveFile(nrt, fresh.c_str(), ragged, 48000.0), BaseError::InvalidArgument));
    KEEL_CHECK_FALSE(base::fileExists(nrt, fresh.c_str()));

    // Rates WAVE cannot state, and the nearest whole hertz for the rest.
    const double rates[] = {0.0,
                            0.49,
                            -48000.0,
                            std::numeric_limits<double>::quiet_NaN(),
                            std::numeric_limits<double>::infinity(),
                            4294967295.5,
                            1.0e12};
    for (const double rate : rates) {
        KEEL_CHECK(refusedWith(encodeWave(nrt, good, rate), BaseError::InvalidArgument));
    }
    auto up = encodeWave(nrt, good, 44100.5);
    auto down = encodeWave(nrt, good, 44099.4);
    KEEL_REQUIRE(up.ok() && down.ok());
    KEEL_CHECK_EQ(readLe(up.value(), 24, 4), 44101u);
    KEEL_CHECK_EQ(readLe(down.value(), 24, 4), 44099u);

    // The byte rate: 2^31 - 1 hertz of 16-bit mono is 2^32 - 2 bytes a second, which fits; 2^31 is 2^32.
    const std::vector<std::span<const float>> mono = {std::span<const float>(ten)};
    auto fastest = encodeWave(nrt, mono, 2147483647.0, optionsFor(WaveCoding::Pcm16));
    KEEL_REQUIRE(fastest.ok());
    KEEL_CHECK_EQ(readLe(fastest.value(), 28, 4), 4294967294u);
    KEEL_CHECK(
        refusedWith(encodeWave(nrt, mono, 2147483648.0, optionsFor(WaveCoding::Pcm16)), BaseError::Capacity));

    // The 4 GiB edge, to the frame: the largest file is 2^32 + 7 bytes, a RIFF size of 2^32 - 1. For
    // 24-bit mono the next frame would still fit if the pad byte after its odd data chunk were forgotten.
    struct Edge {
        WaveCoding coding;
        std::uint32_t channels;
        std::uint64_t lastFrames;
        std::uint64_t lastBytes;
    };
    const Edge edges[] = {
        {WaveCoding::Pcm16, 1, 2147483629u, 4294967302u},  // a 44-byte header, 2 bytes a frame
        {WaveCoding::Pcm24, 1, 1431655740u, 4294967300u},  // 80 bytes of header; 3 x 1431655741 is odd
        {WaveCoding::Float32, 2, 536870905u, 4294967298u}, // 58 bytes of header, 8 a frame
    };
    for (const Edge& edge : edges) {
        auto last = waveFileBytes(edge.channels, edge.lastFrames, edge.coding);
        KEEL_CHECK(last.ok() && last.value() == edge.lastBytes && last.value() - 8u <= 0xFFFFFFFFull);
        KEEL_CHECK(refusedWith(waveFileBytes(edge.channels, edge.lastFrames + 1u, edge.coding),
                               BaseError::Capacity));
    }

    // The widest frame the format chunk's 16-bit block alignment states is 65535 bytes.
    KEEL_CHECK(waveFileBytes(32767, 1, WaveCoding::Pcm16).ok());
    KEEL_CHECK(refusedWith(waveFileBytes(32768, 1, WaveCoding::Pcm16), BaseError::Capacity));
    KEEL_CHECK(waveFileBytes(21845, 1, WaveCoding::Pcm24).ok());
    KEEL_CHECK(refusedWith(waveFileBytes(21846, 1, WaveCoding::Pcm24), BaseError::Capacity));
    KEEL_CHECK(waveFileBytes(16383, 1, WaveCoding::Float32).ok());
    KEEL_CHECK(refusedWith(waveFileBytes(16384, 1, WaveCoding::Float32), BaseError::Capacity));

    // A view claiming a file past 4 GiB is refused before a sample is read: its one channel is four
    // floats long, and a read past them would not stay quiet. Nothing is created for it either. It
    // claims the most frames a view can (8 GiB of 16-bit mono), so that a limit off by a few bytes, which
    // the edges above catch, cannot turn this refusal into a read out of bounds.
    const std::array<float, 4> small{};
    const float* table[] = {small.data()};
    const audio::View<const float> huge(table, 1, 0xFFFFFFFFu);
    KEEL_CHECK(
        refusedWith(encodeWave(nrt, huge, 48000.0, optionsFor(WaveCoding::Pcm16)), BaseError::Capacity));
    const std::string hugePath = dir.file("huge.wav");
    KEEL_CHECK(statusIs(writeWaveFile(nrt, hugePath.c_str(), huge, 48000.0, optionsFor(WaveCoding::Pcm16)),
                        BaseError::Capacity));
    KEEL_CHECK_FALSE(base::fileExists(nrt, hugePath.c_str()));

    // A view with frames and no channel table, or a null channel.
    KEEL_CHECK(refusedWith(encodeWave(nrt, audio::View<const float>(nullptr, 2, 10), 48000.0),
                           BaseError::InvalidArgument));
    const float* holes[] = {ten.data(), nullptr};
    KEEL_CHECK(refusedWith(encodeWave(nrt, audio::View<const float>(holes, 2, 10), 48000.0),
                           BaseError::InvalidArgument));

    // A coding or a dither that does not exist, and no path.
    WaveOptions strange;
    strange.coding = static_cast<WaveCoding>(9);
    KEEL_CHECK(refusedWith(encodeWave(nrt, good, 48000.0, strange), BaseError::InvalidArgument));
    WaveOptions odd;
    odd.dither = static_cast<Dither>(9);
    KEEL_CHECK(refusedWith(encodeWave(nrt, good, 48000.0, odd), BaseError::InvalidArgument));
    KEEL_CHECK(statusIs(writeWaveFile(nrt, nullptr, good, 48000.0), BaseError::InvalidArgument));

    // No frames is a file, not a refusal: a header and an empty data chunk.
    const std::vector<float> nothing;
    const std::vector<std::span<const float>> silent = {std::span<const float>(nothing),
                                                        std::span<const float>(nothing)};
    auto empty = encodeWave(nrt, silent, 48000.0);
    KEEL_REQUIRE(empty.ok());
    auto emptyBytes = waveFileBytes(2, 0, WaveCoding::Pcm24);
    KEEL_CHECK(emptyBytes.ok() && emptyBytes.value() == empty.value().size());
    auto emptyClip = decode(nrt, empty.value());
    KEEL_REQUIRE(emptyClip.ok());
    KEEL_CHECK_EQ(emptyClip.value().channels(), 2u);
    KEEL_CHECK_EQ(emptyClip.value().frames(), 0u);
}

// Writing is Control or worker work, and a call from a realtime scope must not pass unseen: the guard
// reports the file I/O, which goes through base::File, and the allocations.
KEEL_TEST(audiofile_writer_is_reported_by_the_realtime_guard) {
    if (!base::guard::isCompiledIn()) {
        KEEL_SKIP("the guard reports only where it is compiled in (Guarded)");
    }
    base::NonRealtime nrt; // made outside the realtime scope, as the token must be
    TempDir dir;
    const std::string path = dir.file("realtime.wav");
    const std::vector<float> samples(64, 0.5f);
    const std::vector<std::span<const float>> channels = {std::span<const float>(samples)};
    using base::guard::Violation;
    const std::uint64_t fileIoBefore = base::guard::violationCount(Violation::FileIo);
    const std::uint64_t allocationsBefore = base::guard::violationCount(Violation::Allocation);
    bool wrote = false;
    bool encodedInScope = false;
    {
        testing::RealtimeProbe probe; // counts reports instead of aborting
        wrote = writeWaveFile(nrt, path.c_str(), channels, 48000.0).ok();
        encodedInScope = encodeWave(nrt, channels, 48000.0).ok();
    }
    const std::uint64_t fileIo = base::guard::violationCount(Violation::FileIo) - fileIoBefore;
    const std::uint64_t allocations = base::guard::violationCount(Violation::Allocation) - allocationsBefore;
    std::printf("  in a realtime scope: %llu file-I/O and %llu allocation reports\n",
                static_cast<unsigned long long>(fileIo), static_cast<unsigned long long>(allocations));
    KEEL_CHECK(wrote && encodedInScope); // reported, not stopped: the probe counts and returns
    KEEL_CHECK(fileIo > 0u);
    KEEL_CHECK(allocations > 0u);
}
