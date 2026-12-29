// Every kernel is compared against a plain scalar reference for every compiled and supported
// dispatch target and for frame counts that exercise full vectors, tails and empty input.

#include <keel/audio/buffer.hpp>
#include <keel/audio/detail/kernels.hpp>
#include <keel/audio/ops.hpp>
#include <keel/simd/dispatch.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string_view>
#include <vector>

using namespace keel;
using namespace keel::audio;
using keel::base::NonRealtime;

namespace {

constexpr uint32_t kSizes[] = {0, 1, 3, 4, 7, 8, 15, 16, 31, 64, 129, 512};

struct TargetOverride {
    explicit TargetOverride(simd::Target target) noexcept { simd::overrideTarget(target); }
    ~TargetOverride() noexcept { simd::clearTargetOverride(); }
};

std::vector<simd::Target> availableTargets() {
    std::vector<simd::Target> targets{simd::Target::Baseline};
    if (simd::isTargetCompiled(simd::Target::Avx2) && simd::isTargetSupported(simd::Target::Avx2)) {
        targets.push_back(simd::Target::Avx2);
    }
    return targets;
}

float pseudoRandom(uint32_t& state) noexcept {
    state = state * 1664525u + 1013904223u;
    return static_cast<float>(static_cast<int32_t>(state >> 9) - (1 << 22)) / static_cast<float>(1 << 22);
}

bool nearlyEqual(float a, float b, float tolerance) noexcept { return std::fabs(a - b) <= tolerance; }

/// The code ops.hpp's rule gives `x` at `bits` bits, worked out here from the rule's words and not from
/// the code under test: scale by 2^(bits-1), take the nearest whole number with a tie going to the even
/// one (by the floor, the fraction and the floor's parity, where `integerCode` halves a tie), hold the
/// result to the codes that exist; a sample that is not finite is 0.
[[nodiscard]] std::int64_t codeByTheRule(float x, int bits) {
    if (!std::isfinite(x)) {
        return 0;
    }
    const double full = std::ldexp(1.0, bits - 1);
    // Held to one step past the codes before the rounding, which cannot change what the rounding and
    // the final hold give but keeps the conversion to an integer in range.
    const double scaled = std::fmin(std::fmax(static_cast<double>(x) * full, -full - 1.0), full + 1.0);
    const double lower = std::floor(scaled);
    const double fraction = scaled - lower; // exact: a float times a power of two has 24 bits
    const bool lowerIsOdd = std::fmod(lower, 2.0) != 0.0;
    const bool up = fraction > 0.5 || (fraction == 0.5 && lowerIsOdd);
    const auto code = static_cast<std::int64_t>(up ? lower + 1.0 : lower);
    const std::int64_t top = (std::int64_t{1} << (bits - 1)) - 1;
    const std::int64_t bottom = -(std::int64_t{1} << (bits - 1));
    return code > top ? top : (code < bottom ? bottom : code);
}

/// The code packed at `i` in three little-endian bytes: the three bytes assembled at the top of a word
/// and shifted back down, so the sign comes with them.
[[nodiscard]] std::int64_t packedCode24(const unsigned char* packed, uint32_t i) noexcept {
    const unsigned char* bytes = packed + static_cast<std::size_t>(i) * 3;
    return static_cast<int32_t>((static_cast<uint32_t>(bytes[0]) << 8) |
                                (static_cast<uint32_t>(bytes[1]) << 16) |
                                (static_cast<uint32_t>(bytes[2]) << 24)) >>
           8;
}

void putPackedCode24(unsigned char* packed, uint32_t i, int32_t code) noexcept {
    const auto bits = static_cast<uint32_t>(code);
    unsigned char* bytes = packed + static_cast<std::size_t>(i) * 3;
    bytes[0] = static_cast<unsigned char>(bits & 0xFFu);
    bytes[1] = static_cast<unsigned char>((bits >> 8) & 0xFFu);
    bytes[2] = static_cast<unsigned char>((bits >> 16) & 0xFFu);
}

/// Samples that exercise the rule at `bits` bits: values across and past full scale, codes on the grid,
/// ties either side of both parities of their lower neighbour (where a tie sent away from zero would
/// differ), the rails and just past them, both zeros, a subnormal, and the samples that are not numbers.
[[nodiscard]] std::vector<float> conversionSweep(int bits) {
    const double unit = std::ldexp(1.0, 1 - bits); // one step
    const double full = std::ldexp(1.0, bits - 1);
    uint64_t state = static_cast<uint64_t>(bits) * 2654435761ull + 1ull;
    const auto next = [&state]() noexcept {
        state = state * 6364136223846793005ull + 1442695040888963407ull; // Knuth's MMIX constants
        return static_cast<double>(static_cast<uint32_t>(state >> 32)) * 0x1p-32;
    };
    std::vector<float> values;
    for (int i = 0; i < 4000; ++i) {
        values.push_back(static_cast<float>(-1.05 + 2.1 * next()));
    }
    for (int i = 0; i < 2000; ++i) {
        const double code = std::floor(-full + 2.0 * full * next());
        values.push_back(static_cast<float>(code * unit));         // a code
        values.push_back(static_cast<float>((code + 0.5) * unit)); // a tie above it
    }
    for (const double code : {-full, -full + 1.0, -2.0, -1.0, 0.0, 1.0, 2.0, full - 2.0, full - 1.0}) {
        values.push_back(static_cast<float>(code * unit));
    }
    for (const double tie : {0.5, 1.5, 2.5, 3.5, full - 1.5, full - 0.5}) {
        values.push_back(static_cast<float>(tie * unit));
        values.push_back(static_cast<float>(-tie * unit));
    }
    const float specials[] = {0.0f,
                              -0.0f,
                              1.0f,
                              -1.0f,
                              1.0000001f,
                              -1.0000001f,
                              0.99999994f,
                              -0.99999994f,
                              2.0f,
                              -3.0f,
                              1.0e-30f,
                              std::numeric_limits<float>::denorm_min(),
                              std::numeric_limits<float>::quiet_NaN(),
                              -std::numeric_limits<float>::quiet_NaN(),
                              std::numeric_limits<float>::infinity(),
                              -std::numeric_limits<float>::infinity()};
    for (const float x : specials) {
        values.push_back(x);
    }
    return values;
}

} // namespace

KEEL_TEST(kernels_mix_and_ramp_give_the_same_bits_however_the_block_is_cut) {
    // RS-12b: the same signal split into other block sizes gives the same bits. A mix with a gain was
    // one fused operation in a kernel's vector body and a product and a sum in its tail, so a frame's
    // last bit depended on which of the two the host's cut put it in; a ramp's body accumulated its
    // gain and its tail computed it (found by reading, 2026-11-12). Each is compared with the scalar
    // expression, bit for bit, whole and cut at every frame, on every target - which also makes the
    // targets agree with each other.
    for (const simd::Target target : availableTargets()) {
        TargetOverride override(target);
        const detail::Kernels& k = detail::kernels();
        uint32_t state = 99u;
        std::size_t mixDifferent = 0;
        std::size_t mixCutDifferent = 0;
        for (const uint32_t n : {0u, 1u, 7u, 8u, 9u, 16u, 25u, 33u}) {
            std::vector<float> src(n);
            std::vector<float> dst(n);
            for (uint32_t i = 0; i < n; ++i) {
                src[i] = pseudoRandom(state);
                dst[i] = pseudoRandom(state);
            }
            const float gain = 0.5011872f; // -6 dB: not a power of two, so a fused product rounds otherwise
            std::vector<float> expected = dst;
            for (uint32_t i = 0; i < n; ++i) {
                expected[i] = dst[i] + src[i] * gain;
            }
            std::vector<float> whole = dst;
            k.addScaled(whole.data(), src.data(), n, gain);
            mixDifferent += n != 0 && std::memcmp(whole.data(), expected.data(), n * sizeof(float)) != 0 ? 1u : 0u;
            for (uint32_t cut = 0; cut <= n; ++cut) {
                std::vector<float> parts = dst;
                k.addScaled(parts.data(), src.data(), cut, gain);
                k.addScaled(parts.data() + cut, src.data() + cut, n - cut, gain);
                mixCutDifferent += n != 0 && std::memcmp(parts.data(), expected.data(), n * sizeof(float)) != 0 ? 1u : 0u;
            }
        }
        KEEL_CHECK_EQ(mixDifferent, std::size_t{0});
        KEEL_CHECK_EQ(mixCutDifferent, std::size_t{0});
        // The one sample the review worked by hand: fused, it is 0x35400002; a product and a sum, 0x35400000.
        float one = -1.0f;
        float eight[8] = {-1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f};
        const float source[8] = {1.0000004f, 1.0000004f, 1.0000004f, 1.0000004f, 1.0000004f, 1.0000004f, 1.0000004f, 1.0000004f};
        k.addScaled(&one, source, 1, 1.0000004f);
        k.addScaled(eight, source, 8, 1.0000004f);
        std::uint32_t tailBits = 0;
        std::uint32_t bodyBits = 0;
        std::memcpy(&tailBits, &one, sizeof(tailBits));
        std::memcpy(&bodyBits, &eight[0], sizeof(bodyBits));
        KEEL_CHECK_EQ(tailBits, bodyBits);
        std::printf("  %s: a mix of 1.0000004 * 1.0000004 into -1 is 0x%08x in a tail and 0x%08x in a body\n", k.name, tailBits, bodyBits);
        // The ramp: every frame is from + step * i, at lengths where the accumulated form had parted.
        std::size_t rampDifferent = 0;
        float worst = 0.0f;
        for (const uint32_t n : {1u, 9u, 1000u, 4099u, 48000u, 65541u}) {
            std::vector<float> signal(n);
            for (uint32_t i = 0; i < n; ++i) {
                signal[i] = pseudoRandom(state);
            }
            const float from = 0.0f;
            const float to = 1.0f;
            const float step = (to - from) / static_cast<float>(n);
            std::vector<float> expected = signal;
            for (uint32_t i = 0; i < n; ++i) {
                expected[i] = signal[i] * (from + step * static_cast<float>(i));
            }
            std::vector<float> actual = signal;
            k.ramp(actual.data(), n, from, to);
            for (uint32_t i = 0; i < n; ++i) {
                rampDifferent += std::memcmp(&actual[i], &expected[i], sizeof(float)) != 0 ? 1u : 0u;
                worst = std::fmax(worst, std::fabs(actual[i] - expected[i]));
            }
        }
        KEEL_CHECK_EQ(rampDifferent, std::size_t{0});
        std::printf("  %s: ramps of 1 to 65 541 frames: %zu frame(s) off the formula, the furthest by %g\n", k.name, rampDifferent,
                    static_cast<double>(worst));
    }
}

KEEL_TEST(kernels_match_scalar_reference_on_every_target) {
    for (const simd::Target target : availableTargets()) {
        TargetOverride override(target);
        const detail::Kernels& k = detail::kernels();
        KEEL_CHECK_EQ(std::string_view{k.name}, std::string_view{simd::targetName(target)});
        for (const uint32_t n : kSizes) {
            std::vector<float> a(n + 8, 0.0f);
            std::vector<float> b(n + 8, 0.0f);
            std::vector<float> reference(n + 8, 0.0f);
            std::vector<float> actual(n + 8, 0.0f);
            uint32_t state = 7u + n;
            for (uint32_t i = 0; i < n; ++i) {
                a[i] = pseudoRandom(state);
                b[i] = pseudoRandom(state);
            }
            uint32_t failures = 0;

            // fill
            k.fill(actual.data(), n, 0.25f);
            for (uint32_t i = 0; i < n; ++i) {
                failures += actual[i] == 0.25f ? 0u : 1u;
            }
            failures += actual[n] == 0.0f ? 0u : 1u; // no overrun

            // addScaled
            actual = b;
            k.addScaled(actual.data(), a.data(), n, 0.5f);
            for (uint32_t i = 0; i < n; ++i) {
                failures += nearlyEqual(actual[i], b[i] + a[i] * 0.5f, 1e-6f) ? 0u : 1u;
            }

            // scale
            actual = a;
            k.scale(actual.data(), n, -1.5f);
            for (uint32_t i = 0; i < n; ++i) {
                failures += nearlyEqual(actual[i], a[i] * -1.5f, 1e-6f) ? 0u : 1u;
            }

            // ramp
            actual = a;
            k.ramp(actual.data(), n, 0.0f, 1.0f);
            for (uint32_t i = 0; i < n; ++i) {
                const float gain = static_cast<float>(i) / static_cast<float>(n);
                failures += nearlyEqual(actual[i], a[i] * gain, 1e-5f) ? 0u : 1u;
            }

            // peak, sumSquares, isFinite
            float refPeak = 0.0f;
            double refSum = 0.0;
            for (uint32_t i = 0; i < n; ++i) {
                refPeak = std::fabs(a[i]) > refPeak ? std::fabs(a[i]) : refPeak;
                refSum += static_cast<double>(a[i]) * static_cast<double>(a[i]);
            }
            failures += k.peak(a.data(), n) == refPeak ? 0u : 1u;
            failures += nearlyEqual(k.sumSquares(a.data(), n), static_cast<float>(refSum), 1e-4f * (1.0f + static_cast<float>(refSum))) ? 0u : 1u;
            failures += k.isFinite(a.data(), n) ? 0u : 1u;
            if (n > 0) {
                std::vector<float> poisoned = a;
                poisoned[n - 1] = std::numeric_limits<float>::quiet_NaN();
                failures += k.isFinite(poisoned.data(), n) ? 1u : 0u;
                poisoned[n - 1] = std::numeric_limits<float>::infinity();
                failures += k.isFinite(poisoned.data(), n) ? 1u : 0u;
            }

            // interleave2 / deinterleave2
            std::vector<float> packed(2 * n + 8, 0.0f);
            k.interleave2(a.data(), b.data(), packed.data(), n);
            for (uint32_t i = 0; i < n; ++i) {
                failures += (packed[2 * i] == a[i] && packed[2 * i + 1] == b[i]) ? 0u : 1u;
            }
            std::vector<float> left(n + 8, 0.0f);
            std::vector<float> right(n + 8, 0.0f);
            k.deinterleave2(packed.data(), left.data(), right.data(), n);
            for (uint32_t i = 0; i < n; ++i) {
                failures += (left[i] == a[i] && right[i] == b[i]) ? 0u : 1u;
            }

            if (failures != 0) {
                KEEL_FAIL(std::format("target {} size {}: {} lane mismatches", k.name, n, failures));
            } else {
                ctx.pass();
            }
        }
    }
}

KEEL_TEST(view_operations_cover_channels_and_use_minimum_extents) {
    const NonRealtime nrt;
    Buffer<float> source(nrt, 2, 64);
    Buffer<float> destination(nrt, 3, 48);
    View<float> src = source.view();
    View<float> dst = destination.view();
    for (uint32_t c = 0; c < 2; ++c) {
        for (uint32_t f = 0; f < 64; ++f) {
            src.at(c, f) = static_cast<float>(c + 1) * 0.5f;
        }
    }
    fill(dst, 1.0f);
    copy(dst, src);            // 2 channels, 48 frames
    KEEL_CHECK_EQ(dst.at(0, 47), 0.5f);
    KEEL_CHECK_EQ(dst.at(1, 10), 1.0f);
    KEEL_CHECK_EQ(dst.at(2, 10), 1.0f); // untouched channel
    add(dst, src, 2.0f);       // dst += 2 * src
    KEEL_CHECK_EQ(dst.at(0, 0), 1.5f);
    KEEL_CHECK_EQ(dst.at(1, 0), 3.0f);
    scale(dst.channels(2, 1), 0.0f);
    KEEL_CHECK_EQ(dst.at(2, 5), 0.0f);
    KEEL_CHECK_EQ(peak(dst), 3.0f);
    KEEL_CHECK_NEAR(rms(src), std::sqrt((0.25f + 1.0f) / 2.0f), 1e-6f);
    KEEL_CHECK(isFinite(dst));
    dst.at(1, 3) = std::numeric_limits<float>::infinity();
    KEEL_CHECK(!isFinite(dst));
    clear(dst);
    KEEL_CHECK_EQ(peak(dst), 0.0f);
    KEEL_CHECK_EQ(rms(View<const float>()), 0.0f);
    applyRamp(src, 0.0f, 1.0f);
    KEEL_CHECK_EQ(src.at(0, 0), 0.0f);
    KEEL_CHECK_NEAR(src.at(0, 32), 0.25f, 1e-6f);
}

KEEL_TEST(interleave_round_trips_for_any_channel_count) {
    const NonRealtime nrt;
    for (const uint32_t channels : {1u, 2u, 3u, 6u}) {
        Buffer<float> planar(nrt, channels, 37);
        View<float> view = planar.view();
        for (uint32_t c = 0; c < channels; ++c) {
            for (uint32_t f = 0; f < 37; ++f) {
                view.at(c, f) = static_cast<float>(c * 1000 + f);
            }
        }
        std::vector<float> packed(static_cast<std::size_t>(channels) * 37, -1.0f);
        interleave(view, Interleaved<float>(packed.data(), channels, 37));
        for (uint32_t f = 0; f < 37; ++f) {
            for (uint32_t c = 0; c < channels; ++c) {
                KEEL_CHECK_EQ(packed[f * channels + c], static_cast<float>(c * 1000 + f));
            }
        }
        Buffer<float> restored(nrt, channels, 37);
        deinterleave(Interleaved<const float>(packed.data(), channels, 37), restored.view());
        for (uint32_t c = 0; c < channels; ++c) {
            for (uint32_t f = 0; f < 37; ++f) {
                KEEL_CHECK_EQ(restored.view().at(c, f), static_cast<float>(c * 1000 + f));
            }
        }
    }
}

KEEL_TEST(integer_conversions_scale_clamp_and_round) {
    const int16_t int16Values[5] = {0, 16384, -32768, 32767, -1};
    float floats[5];
    convertInt16ToFloat(int16Values, floats, 5);
    KEEL_CHECK_EQ(floats[0], 0.0f);
    KEEL_CHECK_EQ(floats[1], 0.5f);
    KEEL_CHECK_EQ(floats[2], -1.0f);
    KEEL_CHECK_NEAR(floats[3], 0.99997f, 1e-5f);
    const float wide[6] = {0.0f, 0.5f, -1.0f, 1.0f, 2.0f, -3.0f};
    int16_t back[6];
    convertFloatToInt16(wide, back, 6);
    KEEL_CHECK_EQ(back[0], static_cast<int16_t>(0));
    KEEL_CHECK_EQ(back[1], static_cast<int16_t>(16384));
    KEEL_CHECK_EQ(back[2], static_cast<int16_t>(-32768)); // the lowest code, which is what -1.0 reads as
    KEEL_CHECK_EQ(back[3], static_cast<int16_t>(32767));  // +1.0 is held one step short of the scale
    KEEL_CHECK_EQ(back[4], static_cast<int16_t>(32767));  // clamped
    KEEL_CHECK_EQ(back[5], static_cast<int16_t>(-32768)); // clamped

    int32_t int32Values[3];
    convertFloatToInt32(wide, int32Values, 3);
    KEEL_CHECK_EQ(int32Values[1], 1073741824);
    float fromInt32[3];
    convertInt32ToFloat(int32Values, fromInt32, 3);
    KEEL_CHECK_NEAR(fromInt32[1], 0.5f, 1e-7f);
    KEEL_CHECK_NEAR(fromInt32[2], -1.0f, 1e-7f);

    unsigned char packed24[9];
    convertFloatToInt24(wide, packed24, 3);
    float from24[3];
    convertInt24ToFloat(packed24, from24, 3);
    KEEL_CHECK_NEAR(from24[0], 0.0f, 1e-7f);
    KEEL_CHECK_NEAR(from24[1], 0.5f, 2e-7f);
    KEEL_CHECK_NEAR(from24[2], -1.0f, 2e-7f);
    KEEL_CHECK_EQ(packed24[5], static_cast<unsigned char>(0x40)); // 0.5 * 8388608 = 0x400000 exactly

    double doubles[2];
    float halves[2];
    convertFloatToDouble(wide, doubles, 2);
    convertDoubleToFloat(doubles, halves, 2);
    KEEL_CHECK_EQ(halves[1], 0.5f);
}

KEEL_TEST(integer_conversions_follow_one_rule_at_every_depth) {
    // ops.hpp's integerCode, worked out again above from the words of its documentation: the code
    // nearest x * 2^(N-1), a tie to the even one, held to the codes that exist, and 0 for a sample that
    // is not a number. Until 2026-09-27 these kernels scaled by 2^(N-1) - 1 and cast a NaN to an
    // integer, which is undefined behaviour and on x86 gave the full-negative code.
    for (const int bits : {16, 24, 32}) {
        const std::vector<float> sweep = conversionSweep(bits);
        const auto count = static_cast<uint32_t>(sweep.size());
        std::vector<std::int64_t> got(count);
        if (bits == 16) {
            std::vector<int16_t> codes(count);
            convertFloatToInt16(sweep.data(), codes.data(), count);
            for (uint32_t i = 0; i < count; ++i) {
                got[i] = codes[i];
            }
        } else if (bits == 24) {
            std::vector<unsigned char> packed(3 * static_cast<std::size_t>(count));
            convertFloatToInt24(sweep.data(), packed.data(), count);
            for (uint32_t i = 0; i < count; ++i) {
                got[i] = packedCode24(packed.data(), i);
            }
        } else {
            std::vector<int32_t> codes(count);
            convertFloatToInt32(sweep.data(), codes.data(), count);
            for (uint32_t i = 0; i < count; ++i) {
                got[i] = codes[i];
            }
        }
        std::size_t wrong = 0;
        for (uint32_t i = 0; i < count; ++i) {
            const std::int64_t wanted = codeByTheRule(sweep[i], bits);
            if (got[i] != wanted) {
                if (wrong == 0) {
                    std::printf("    %d-bit: sample %u = %.9g gave %lld, the rule gives %lld\n", bits, i,
                                static_cast<double>(sweep[i]), static_cast<long long>(got[i]),
                                static_cast<long long>(wanted));
                }
                ++wrong;
            }
        }
        std::printf("    %d-bit: %zu of %u samples differ from the rule\n", bits, wrong, count);
        KEEL_CHECK_EQ(wrong, std::size_t{0});
    }

    // A sample that is not a number is code 0 at every depth. The codes are printed because the cast
    // this replaced was undefined behaviour: measured on all four legs with the old rule, a NaN reached
    // a 32-bit device as -2147483648, the loudest code there is, and a 16- or 24-bit one as 0, while an
    // infinity clamped to full scale at every depth. The same expressions at /O2 in a standalone
    // program gave full positive for the NaN under clang-cl instead, so those zeros were never a
    // guarantee. A file has always written 0 for both (docs/AUDIO_FILES.md section 8), and so now does
    // a device: a block that has broken leaves silence, not the worst sample a converter can make.
    const float odd[3] = {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                          -std::numeric_limits<float>::infinity()};
    const char* names[3] = {"NaN", "+inf", "-inf"};
    int16_t odd16[3];
    int32_t odd32[3];
    unsigned char odd24[9];
    convertFloatToInt16(odd, odd16, 3);
    convertFloatToInt32(odd, odd32, 3);
    convertFloatToInt24(odd, odd24, 3);
    for (uint32_t i = 0; i < 3; ++i) {
        std::printf("    %-4s: 16-bit %d, 24-bit %lld, 32-bit %d\n", names[i], odd16[i],
                    static_cast<long long>(packedCode24(odd24, i)), odd32[i]);
        KEEL_CHECK_EQ(odd16[i], static_cast<int16_t>(0));
        KEEL_CHECK_EQ(packedCode24(odd24, i), std::int64_t{0});
        KEEL_CHECK_EQ(odd32[i], 0);
    }
}

KEEL_TEST(integer_conversions_give_back_the_code_a_reader_read) {
    // A float-to-integer conversion is the inverse of the integer-to-float one, so an integer sample
    // converted to float and back is the code it started as: what a device that hands Keel 16- or 24-bit
    // samples gets back unchanged, and what the WAVE writer relies on to save a decoded clip as its own
    // bytes. Scaling by 2^(N-1) - 1 moved every code above half scale down a step.
    {
        std::vector<int16_t> codes(65536);
        for (std::size_t i = 0; i < codes.size(); ++i) {
            codes[i] = static_cast<int16_t>(static_cast<int32_t>(i) - 32768);
        }
        std::vector<float> floats(codes.size());
        std::vector<int16_t> back(codes.size());
        convertInt16ToFloat(codes.data(), floats.data(), 65536);
        convertFloatToInt16(floats.data(), back.data(), 65536);
        std::size_t differing = 0;
        for (std::size_t i = 0; i < codes.size(); ++i) {
            differing += back[i] != codes[i] ? 1u : 0u;
        }
        std::printf("    16-bit: %zu of 65536 codes differ after float and back\n", differing);
        KEEL_CHECK_EQ(differing, std::size_t{0});
    }
    {
        // Every one of the 16,777,216 codes, a block at a time.
        constexpr uint32_t kBlock = 1u << 16;
        std::vector<unsigned char> packed(3 * static_cast<std::size_t>(kBlock));
        std::vector<unsigned char> back(packed.size());
        std::vector<float> floats(kBlock);
        std::size_t differing = 0;
        std::size_t counted = 0;
        for (std::int64_t first = -8388608; first < 8388608; first += kBlock) {
            for (uint32_t i = 0; i < kBlock; ++i) {
                putPackedCode24(packed.data(), i, static_cast<int32_t>(first + i));
            }
            convertInt24ToFloat(packed.data(), floats.data(), kBlock);
            convertFloatToInt24(floats.data(), back.data(), kBlock);
            if (std::memcmp(packed.data(), back.data(), packed.size()) != 0) {
                for (uint32_t i = 0; i < kBlock; ++i) {
                    differing += packedCode24(back.data(), i) != packedCode24(packed.data(), i) ? 1u : 0u;
                }
            }
            counted += kBlock;
        }
        std::printf("    24-bit: %zu of %zu codes differ after float and back\n", differing, counted);
        KEEL_CHECK_EQ(differing, std::size_t{0});
    }
    {
        // A float holds 24 bits of a 32-bit code, so the property holds for the codes a float can carry
        // exactly: multiples of 2^16 across the whole range, and every 1024th code near zero.
        std::vector<int32_t> codes;
        for (std::int64_t code = -2147483648LL; code <= 2147483392LL; code += 65536) {
            codes.push_back(static_cast<int32_t>(code));
        }
        for (std::int32_t code = -8388608; code <= 8388608; code += 1024) {
            codes.push_back(code);
        }
        std::vector<float> floats(codes.size());
        std::vector<int32_t> back(codes.size());
        const auto count = static_cast<uint32_t>(codes.size());
        convertInt32ToFloat(codes.data(), floats.data(), count);
        convertFloatToInt32(floats.data(), back.data(), count);
        std::size_t differing = 0;
        for (std::size_t i = 0; i < codes.size(); ++i) {
            differing += back[i] != codes[i] ? 1u : 0u;
        }
        std::printf("    32-bit: %zu of %u codes a float carries exactly differ after float and back\n",
                    differing, count);
        KEEL_CHECK_EQ(differing, std::size_t{0});
    }
}

KEEL_TEST(ops_are_realtime_safe) {
    const NonRealtime nrt;
    Buffer<float> a(nrt, 2, 256);
    Buffer<float> b(nrt, 2, 256);
    std::vector<float> packed(512, 0.0f);
    float result = 0.0f;
    KEEL_CHECK_REALTIME_SAFE("audio ops", [&]() noexcept {
        fill(a.view(), 0.5f);
        copy(b.view(), a.constView());
        add(b.view(), a.constView(), 0.25f);
        scale(b.view(), 0.9f);
        applyRamp(b.view(), 1.0f, 0.0f);
        interleave(b.constView(), Interleaved<float>(packed.data(), 2, 256));
        deinterleave(Interleaved<const float>(packed.data(), 2, 256), a.view());
        result = peak(a.constView()) + rms(a.constView()) + (isFinite(a.constView()) ? 1.0f : 0.0f);
    });
    KEEL_CHECK(result > 1.0f);
    KEEL_CHECK(std::string_view{activeKernelName()}.size() > 0);
}
