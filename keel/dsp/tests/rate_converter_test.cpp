#include <keel/dsp/rate_converter.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <vector>

using namespace keel;

namespace {
bool restartRate(dsp::RateConverter<float>& converter, const dsp::RateConversionPlan& plan) noexcept KEEL_RT {
    return converter.restart(plan).ok();
}
} // namespace

KEEL_TEST(dsp_rate_converter_restart_borrows_a_prepared_plan_without_allocation) {
    base::NonRealtime nrt;
    dsp::RateConversionPlan first, second, invalid;
    KEEL_REQUIRE(first.prepare(nrt, 1, 2));
    KEEL_REQUIRE(second.prepare(nrt, 2, 1));
    dsp::RateConverter<float> stream, fresh;
    KEEL_REQUIRE(stream.prepare(nrt, first));
    KEEL_REQUIRE(fresh.prepare(nrt, second));
    std::array<float, 512> input{}, a{}, b{};
    input.fill(.25f);
    KEEL_REQUIRE(stream.process(input, a).consumed != 0);
    const auto before = stream.inputFrames();
    KEEL_CHECK(!stream.restart(invalid));
    KEEL_CHECK_EQ(stream.inputFrames(), before);
    bool restarted = false;
    KEEL_CHECK_REALTIME_SAFE("rate plan restart",
                             [&]() noexcept { restarted = restartRate(stream, second); });
    KEEL_CHECK(restarted);
    KEEL_CHECK_EQ(stream.inputFrames(), 0u);
    KEEL_CHECK_EQ(stream.phaseNumerator(), 0u);
    const auto left = stream.process(input, a), right = fresh.process(input, b);
    KEEL_CHECK_EQ(left.consumed, right.consumed);
    KEEL_CHECK_EQ(left.produced, right.produced);
    for (uint32_t i = 0; i < left.produced; ++i) {
        KEEL_CHECK_EQ(a[i], b[i]);
    }
}

namespace {
template <class T>
std::vector<T> convert(const dsp::RateConversionPlan& plan, const std::vector<T>& input, uint32_t inputBlock,
                       uint32_t outputBlock) {
    base::NonRealtime nrt;
    dsp::RateConverter<T> converter;
    if (!converter.prepare(nrt, plan)) {
        return {};
    }
    std::vector<T> result, buffer(outputBlock, T{123});
    size_t offset = 0;
    while (offset < input.size()) {
        const auto count = std::min<size_t>(inputBlock, input.size() - offset);
        const auto r = converter.process({input.data() + offset, count}, buffer);
        if (r.error.isSet() || (r.consumed == 0 && r.produced == 0)) {
            return {};
        }
        offset += r.consumed;
        result.insert(result.end(), buffer.begin(), buffer.begin() + r.produced);
        const auto zero = converter.process({}, {});
        if (zero.error.isSet() || zero.consumed || zero.produced) {
            return {};
        }
    }
    for (;;) {
        const auto r = converter.flush(buffer);
        if (r.error.isSet()) {
            return {};
        }
        result.insert(result.end(), buffer.begin(), buffer.begin() + r.produced);
        if (r.finished) {
            return result;
        }
        if (r.produced == 0) {
            return {};
        }
    }
}

// Direct evaluation, with the standard library's Bessel function and no phase table/ring.
double reference(const std::vector<double>& input, uint64_t frame, uint32_t in, uint32_t out) {
    const double position = static_cast<double>(frame * in) / out;
    // I0 by its power series, written here so that the reference needs no std::cyl_bessel_i (absent
    // from some standard libraries) and shares no code with the converter it checks.
    const auto besselI0 = [](double x) {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 200 && term > 1e-17 * sum; ++k) {
            term *= (x * 0.5 / k) * (x * 0.5 / k);
            sum += term;
        }
        return sum;
    };
    const double scale = std::min(1.0, static_cast<double>(out) / in);
    const double radius = std::ceil(96 / scale), cutoff = .94 * scale;
    const int64_t center = static_cast<int64_t>(std::floor(position));
    double result = 0, norm = 0;
    for (int64_t k = center - static_cast<int64_t>(radius); k <= center + static_cast<int64_t>(radius); ++k) {
        const double d = static_cast<double>(k) - position;
        if (std::abs(d) >= radius) {
            continue;
        }
        const double window = besselI0(12 * std::sqrt(1 - d * d / (radius * radius))) / besselI0(12.0);
        const double weight =
            window * (d == 0 ? cutoff : std::sin(std::numbers::pi * cutoff * d) / (std::numbers::pi * d));
        norm += weight;
        if (k >= 0 && static_cast<uint64_t>(k) < input.size()) {
            result += input[static_cast<size_t>(k)] * weight;
        }
    }
    return result / norm;
}

dsp::RateConversionResult rtProcess(dsp::RateConverter<float>& converter, std::span<const float> input,
                                    std::span<float> output) noexcept KEEL_RT {
    return converter.process(input, output);
}
bool rtFlushReset(dsp::RateConverter<float>& converter, std::span<float> output) noexcept KEEL_RT {
    const auto r = converter.flush(output);
    converter.reset();
    return !r.error.isSet() && converter.inputFrames() == 0 && converter.nextInputFrame() == 0 &&
           converter.phaseNumerator() == 0 && converter.historyBytes() != 0;
}
} // namespace

KEEL_TEST(dsp_rate_plan_limits_transactional_preparation_and_frame_counts) {
    base::NonRealtime nrt;
    dsp::RateConversionPlan plan;
    KEEL_CHECK(!plan.valid());
    KEEL_CHECK(!plan.outputFrames(0));
    KEEL_CHECK(plan.phase(0).empty());
    for (auto rates : {std::pair{0u, 48000u}, {1u, 9u}, {9u, 1u}, {1000000001u, 1000000001u}}) {
        KEEL_CHECK(!plan.prepare(nrt, rates.first, rates.second));
    }
    KEEL_REQUIRE(plan.prepare(nrt, 48000, 44100));
    const double* before = plan.phase(0).data();
    KEEL_CHECK(!plan.prepare(nrt, 1, 8, 1));
    KEEL_CHECK_EQ(before, plan.phase(0).data());
    KEEL_CHECK_EQ(plan.inputRate(), 48000u);
    KEEL_CHECK_EQ(plan.outputFrames(48000).value(), 44100u);
    KEEL_CHECK_EQ(plan.outputFrames(1).value(), 1u);
    KEEL_CHECK_EQ(plan.outputFrames(0).value(), 0u);
    KEEL_CHECK(!plan.outputFrames(dsp::RateConversionPlan::kMaxInputFrames + 1));
    KEEL_CHECK(plan.phase(dsp::RateConversionPlan::kPhases + 1).empty());
    for (auto rates : {std::pair{1u, 8u}, {8u, 1u}, {999999937u, 999999929u}}) {
        KEEL_REQUIRE(plan.prepare(nrt, rates.first, rates.second));
        const auto maximum = plan.outputFrames(dsp::RateConversionPlan::kMaxInputFrames);
        KEEL_REQUIRE(maximum);
        KEEL_CHECK(maximum.value() <= dsp::RateConversionPlan::kMaxInputFrames * 8);
        KEEL_CHECK(plan.lookaheadInputFrames() <= 768);
        KEEL_CHECK(plan.tableBytes() <= (16ull << 20));
        for (uint32_t p = 0; p <= dsp::RateConversionPlan::kPhases; p += 17) {
            double sum = 0;
            for (double w : plan.phase(p)) {
                sum += w;
            }
            KEEL_CHECK_NEAR(sum, 1, 3e-14);
        }
    }
}

KEEL_TEST(dsp_rate_plan_fits_a_budget_of_exactly_its_table_and_not_one_byte_less) {
    // The DSP library's mutation run OR-009 (2026-10-06, property P8): a budget check that counted one
    // phase row too many survived every suite, whose budgets were the default 16 MiB or far too small.
    // The boundary: a plan prepares with maxTableBytes equal to the table it builds (tableBytes(), read
    // from a plan prepared under the default) and fails one byte below it, keeping the plan it had.
    base::NonRealtime nrt;
    std::uint32_t failures = 0;
    for (auto rates : {std::pair{44100u, 48000u}, {48000u, 44100u}, {96000u, 44100u}, {8000u, 48000u}}) {
        dsp::RateConversionPlan reference;
        KEEL_REQUIRE(reference.prepare(nrt, rates.first, rates.second));
        const std::uint64_t bytes = reference.tableBytes();
        dsp::RateConversionPlan exact;
        const bool fits = exact.prepare(nrt, rates.first, rates.second, bytes).ok() && exact.tableBytes() == bytes;
        dsp::RateConversionPlan tight;
        KEEL_REQUIRE(tight.prepare(nrt, 48000, 48000));
        const std::uint64_t kept = tight.tableBytes();
        const bool refused = !tight.prepare(nrt, rates.first, rates.second, bytes - 1).ok() && tight.valid() &&
                             tight.inputRate() == 48000u && tight.tableBytes() == kept;
        failures += fits && refused ? 0u : 1u;
        std::printf("    %u -> %u Hz: table %llu bytes; prepares within exactly that %s, refuses one byte less %s\n",
                    rates.first, rates.second, static_cast<unsigned long long>(bytes), fits ? "yes" : "NO",
                    refused ? "yes" : "NO");
    }
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_rate_converter_matches_direct_reference_and_partition_plans) {
    base::NonRealtime nrt;
    std::vector<double> signal(2107);
    for (uint32_t i = 0; i < signal.size(); ++i) {
        signal[i] = .7 * std::sin(.17 * i) + .2 * std::cos(1.93 * i);
    }
    for (auto rates : {std::pair{44100u, 48000u},
                       {48000u, 44100u},
                       {96000u, 44100u},
                       {48000u, 96000u},
                       {7u, 11u},
                       {8u, 1u},
                       {1u, 8u},
                       {48000u, 48000u}}) {
        dsp::RateConversionPlan plan;
        KEEL_REQUIRE(plan.prepare(nrt, rates.first, rates.second));
        const auto whole = convert(plan, signal, 4096, 8192);
        KEEL_REQUIRE(whole.size() == plan.outputFrames(signal.size()).value());
        for (auto blocks : {std::pair{1u, 1u}, {7u, 31u}, {257u, 3u}, {64u, 512u}}) {
            KEEL_CHECK(whole == convert(plan, signal, blocks.first, blocks.second));
        }
        double error = 0;
        for (size_t i = 0; i < whole.size(); i += 73) {
            error = std::max(error, std::abs(whole[i] - reference(signal, i, rates.first, rates.second)));
        }
        KEEL_CHECK(error <= 1e-6);
        std::vector<float> floats(signal.size());
        std::transform(signal.begin(), signal.end(), floats.begin(),
                       [](double sample) { return static_cast<float>(sample); });
        const auto f = convert(plan, floats, 31, 64);
        const auto d = convert(plan, std::vector<double>(floats.begin(), floats.end()), 31, 64);
        KEEL_REQUIRE(f.size() == whole.size());
        for (size_t i = 0; i < f.size(); ++i) {
            KEEL_CHECK_EQ(f[i], static_cast<float>(d[i]));
        }
    }
}

KEEL_TEST(dsp_rate_converter_impulse_dc_boundaries_and_empty_flush) {
    base::NonRealtime nrt;
    dsp::RateConversionPlan plan;
    KEEL_REQUIRE(plan.prepare(nrt, 48000, 96000));
    std::vector<double> signal(2048, 0);
    signal[1024] = 1;
    const auto impulse = convert(plan, signal, 7, 31);
    KEEL_REQUIRE(impulse.size() == 4096);
    KEEL_CHECK_EQ(std::distance(impulse.begin(), std::max_element(impulse.begin(), impulse.end())), 2048);
    for (size_t i = 1; i < 190; ++i) {
        KEEL_CHECK_NEAR(impulse[2048 - i], impulse[2048 + i], 1e-14);
    }
    signal.assign(signal.size(), 1);
    const auto dc = convert(plan, signal, 31, 7);
    for (size_t i = 200; i < dc.size() - 200; ++i) {
        KEEL_CHECK_NEAR(dc[i], 1, 3e-14);
    }
    const std::vector<double> shortInput{1};
    const auto edge = convert(plan, shortInput, 1, 1);
    KEEL_REQUIRE(edge.size() == 2);
    KEEL_CHECK_NEAR(edge[0], reference(shortInput, 0, 48000, 96000), 1e-13);
    KEEL_CHECK_NEAR(edge[1], reference(shortInput, 1, 48000, 96000), 1e-13);
    dsp::RateConverter<double> stream;
    KEEL_REQUIRE(stream.prepare(nrt, plan));
    std::array<double, 4> output{12, 12, 12, 12};
    const auto empty = stream.flush(output);
    KEEL_CHECK(empty.finished && empty.produced == 0 && output[0] == 12);
    KEEL_CHECK(stream.process({}, {}).error.isSet());
    stream.reset();
    const auto noCapacity = stream.process(shortInput, {});
    KEEL_CHECK_EQ(noCapacity.consumed, 0u);
    KEEL_CHECK_EQ(stream.inputFrames(), 0u);
}

KEEL_TEST(dsp_rate_converter_invalid_calls_reset_and_realtime_contract) {
    base::NonRealtime nrt;
    dsp::RateConversionPlan plan, unprepared;
    dsp::RateConverter<float> stream;
    std::array<float, 512> input{}, output{};
    input.fill(.25f);
    output.fill(19);
    KEEL_CHECK(stream.process(input, output).error.isSet());
    KEEL_CHECK_EQ(output[0], 19.0f);
    KEEL_REQUIRE(plan.prepare(nrt, 48000, 44100));
    KEEL_REQUIRE(stream.prepare(nrt, plan));
    std::vector<float> oversized(dsp::RateConverter<float>::kMaxBlockFrames + 1);
    KEEL_CHECK(stream.process(oversized, output).error.isSet());
    KEEL_CHECK(stream.process(input, oversized).error.isSet());
    KEEL_CHECK(stream.flush(oversized).error.isSet());
    KEEL_CHECK(stream.process(input, input).error.isSet());
    KEEL_CHECK(stream.process({input.data() + 10, 20}, {input.data(), 30}).error.isSet());
    KEEL_CHECK(stream.process({input.data(), 20}, {input.data() + 10, 30}).error.isSet());
    KEEL_CHECK_EQ(input[10], .25f);
    KEEL_CHECK(!stream.prepare(nrt, unprepared));
    KEEL_CHECK_EQ(stream.inputFrames(), 0u);
    uint32_t violations = 0, produced = 0;
    bool reset = false;
    {
        testing::RealtimeProbe probe;
        produced = rtProcess(stream, input, output).produced;
        reset = rtFlushReset(stream, output);
        violations = testing::RealtimeProbe::violations();
    }
    KEEL_CHECK_EQ(violations, 0u);
    KEEL_CHECK(produced > 0 && reset);
    input[0] = std::numeric_limits<float>::quiet_NaN();
    const auto invalid = stream.process(input, output);
    KEEL_REQUIRE(invalid.produced > 0);
    KEEL_CHECK(!std::isfinite(output[0]));
    input[0] = .25f;
    stream.reset();
    const auto recovered = stream.process(input, output);
    for (uint32_t i = 0; i < recovered.produced; ++i) {
        KEEL_CHECK(std::isfinite(output[i]));
    }
}

KEEL_TEST(dsp_rate_converter_sweep_and_buffered_output_delivery) {
    base::NonRealtime nrt;
    dsp::RateConversionPlan plan;
    KEEL_REQUIRE(plan.prepare(nrt, 48000, 44100));
    std::vector<double> sweep(8192);
    for (size_t i = 0; i < sweep.size(); ++i) {
        const double time = static_cast<double>(i);
        sweep[i] = std::sin(std::numbers::pi * .49 * time * time / static_cast<double>(sweep.size()));
    }
    const auto output = convert(plan, sweep, 31, 7);
    KEEL_REQUIRE(output.size() == plan.outputFrames(sweep.size()).value());
    KEEL_CHECK(output == convert(plan, sweep, 8192, 4096));
    double error = 0;
    for (size_t i = 0; i < output.size(); i += 89) {
        error = std::max(error, std::abs(output[i] - reference(sweep, i, 48000, 44100)));
    }
    KEEL_CHECK(error < 1e-6);

    // An upsampler can produce more output without accepting another input frame. Neither
    // a short output span nor an empty input call may discard those pending samples.
    dsp::RateConversionPlan up;
    KEEL_REQUIRE(up.prepare(nrt, 1, 8));
    dsp::RateConverter<double> stream;
    KEEL_REQUIRE(stream.prepare(nrt, up));
    std::array<double, 97> input{};
    input.fill(1);
    double first = 0;
    const auto a = stream.process(input, {&first, 1});
    KEEL_CHECK_EQ(a.consumed, 97u);
    KEEL_CHECK_EQ(a.produced, 1u);
    std::array<double, 10> rest{};
    rest.fill(17);
    const auto b = stream.process({}, rest);
    KEEL_CHECK_EQ(b.consumed, 0u);
    KEEL_CHECK_EQ(b.produced, 7u);
    KEEL_CHECK_EQ(rest[7], 17);
    const auto expected = convert(up, std::vector<double>(input.begin(), input.end()), 97, 4096);
    KEEL_CHECK_EQ(first, expected[0]);
    for (size_t i = 0; i < 7; ++i) {
        KEEL_CHECK_EQ(rest[i], expected[i + 1]);
    }
    const auto closes = stream.flush({});
    KEEL_CHECK(!closes.finished && closes.produced == 0);
    KEEL_CHECK(stream.process({}, rest).error.isSet());
}

KEEL_TEST(dsp_rate_converter_exact_clock_over_many_ring_wraps) {
    base::NonRealtime nrt;
    dsp::RateConversionPlan plan;
    KEEL_REQUIRE(plan.prepare(nrt, 999999937, 999999929));
    dsp::RateConverter<float> stream;
    KEEL_REQUIRE(stream.prepare(nrt, plan));
    std::array<float, 512> input{}, output{};
    uint64_t outputs = 0;
    for (uint32_t block = 0; block < 1024; ++block) {
        uint32_t offset = 0;
        while (offset < input.size()) {
            const auto r = stream.process(std::span<const float>(input).subspan(offset), output);
            KEEL_REQUIRE(!r.error.isSet() && (r.consumed || r.produced));
            offset += r.consumed;
            outputs += r.produced;
        }
    }
    for (;;) {
        const auto r = stream.flush(output);
        outputs += r.produced;
        if (r.finished) {
            break;
        }
        KEEL_REQUIRE(r.produced > 0);
    }
    KEEL_CHECK_EQ(stream.inputFrames(), 524288u);
    KEEL_CHECK_EQ(outputs, plan.outputFrames(524288).value());
    KEEL_CHECK_EQ(stream.nextInputFrame(), outputs * plan.inputRate() / plan.outputRate());
    KEEL_CHECK_EQ(stream.phaseNumerator(), outputs * plan.inputRate() % plan.outputRate());
}

KEEL_TEST(dsp_rate_converter_quality_passband_alias_and_image_residual) {
    base::NonRealtime nrt;
    std::puts("SRC candidate: beta=12, radius=ceil(96/min(1,out/in)), phases=1024; amplitude dB");
    std::puts("input_rate,output_rate,max_passband_error_db,max_passband_residual_db,max_stopband_db,radius,"
              "table_bytes,max_image_residual_db");
    for (auto rates : {std::pair{44100u, 48000u},
                       {48000u, 44100u},
                       {96000u, 44100u},
                       {44100u, 96000u},
                       {96000u, 48000u},
                       {48000u, 96000u},
                       {7u, 11u},
                       {8u, 1u},
                       {1u, 8u}}) {
        dsp::RateConversionPlan plan;
        KEEL_REQUIRE(plan.prepare(nrt, rates.first, rates.second));
        const double ratio = static_cast<double>(rates.second) / rates.first;
        const double scale = std::min(1.0, ratio);
        std::vector<float> input(8192);
        double passError = 0, residual = -300, stop = -300;
        for (double frequency : {.01, .1, .25, .45, .7, .85, .9, 1.0, 1.03, 1.1, 1.4, 2.1, 3.1, 5.1, 7.9}) {
            const bool pass = frequency <= .9;
            const double omega = std::numbers::pi * scale * frequency;
            if (!pass && (ratio >= 1 || omega >= std::numbers::pi)) {
                continue;
            }
            for (size_t i = 0; i < input.size(); ++i) {
                input[i] = static_cast<float>(std::cos(omega * static_cast<double>(i)));
            }
            const auto output = convert(plan, input, 257, 511);
            KEEL_REQUIRE(!output.empty());
            const size_t margin = static_cast<size_t>(std::ceil((plan.lookaheadInputFrames() + 2) * ratio));
            double energy = 0, error = 0, referenceEnergy = 0;
            for (size_t i = margin; i < output.size() - margin; ++i) {
                const double expected = std::cos(omega * static_cast<double>(i) / ratio);
                energy += static_cast<double>(output[i]) * static_cast<double>(output[i]);
                referenceEnergy += expected * expected;
                error += (static_cast<double>(output[i]) - expected) * (static_cast<double>(output[i]) - expected);
            }
            const double db = 10 * std::log10(std::max(energy / referenceEnergy, 1e-30));
            if (pass) {
                passError = std::max(passError, std::abs(db));
                residual = std::max(residual, 10 * std::log10(std::max(error / referenceEnergy, 1e-30)));
            } else {
                stop = std::max(stop, db);
            }
        }
        // The images an upsampler leaves. A tone at a fraction f of the source Nyquist has images at
        // 2 - f, 2 + f, 4 - f ... in the same units, all at or above the source Nyquist, which for
        // ratio > 1 is the lower Nyquist the contract wants 100 dB of rejection from
        // (docs/RATE_CONVERSION.md). The passband tones above carry their images inside `residual`,
        // but those images land at 1.1 and beyond. A tone in the transition band (90..100% of the
        // source Nyquist) puts its first image just above the Nyquist, where the kernel rejects
        // least, and the tone itself comes out attenuated by an amount the contract leaves free, so
        // comparing it with the exact sinusoid would measure that attenuation and not the image.
        // So fit the converted tone, at whatever gain and phase it has, by least squares on a cosine
        // and a sine at its exact output frequency, and gate everything the fit leaves: the images
        // and whatever else is not the tone. The level is relative to the unit input tone's energy
        // over the same interior (the sum of the fitted cosine's squares). No tone sits on the
        // Nyquist itself, where the tone and its first image are one frequency and no fit can tell
        // them apart. Until this check the clause's band just above the Nyquist (1.0 to about 1.1,
        // where the images of these tones land) was held only by the direct reference above, which
        // repeats the kernel's constants and is retuned along with them; the passband residual
        // already held the images of tones up to 0.9, which land higher. This one holds the band
        // through a retune. A ratio at or below 1 prints the -300 sentinel here.
        double image = -300;
        if (ratio > 1) {
            for (double fraction : {.92, .95, .98, .995, .999}) {
                const double omega = std::numbers::pi * fraction;
                for (size_t i = 0; i < input.size(); ++i) {
                    input[i] = static_cast<float>(std::cos(omega * static_cast<double>(i)));
                }
                const auto output = convert(plan, input, 257, 511);
                KEEL_REQUIRE(!output.empty());
                const size_t margin = static_cast<size_t>(std::ceil((plan.lookaheadInputFrames() + 2) * ratio));
                const double step = omega / ratio;
                const auto basis = [step](size_t i) {
                    const double angle = step * static_cast<double>(i);
                    return std::pair{std::cos(angle), std::sin(angle)};
                };
                double cc = 0, cs = 0, ss = 0, yc = 0, ys = 0;
                for (size_t i = margin; i < output.size() - margin; ++i) {
                    const auto [c, s] = basis(i);
                    cc += c * c;
                    cs += c * s;
                    ss += s * s;
                    yc += static_cast<double>(output[i]) * c;
                    ys += static_cast<double>(output[i]) * s;
                }
                const double det = cc * ss - cs * cs;
                const double a = (yc * ss - ys * cs) / det, b = (ys * cc - yc * cs) / det;
                double left = 0;
                for (size_t i = margin; i < output.size() - margin; ++i) {
                    const auto [c, s] = basis(i);
                    const double rest = static_cast<double>(output[i]) - a * c - b * s;
                    left += rest * rest;
                }
                // Not std::max: it would keep the old value against a NaN, and an upsampler writing
                // NaN into the interior - or a degenerate fit - would pass silently at -300.
                KEEL_CHECK(std::isfinite(left) && det > 0);
                const double level = 10 * std::log10(std::max(left / cc, 1e-30));
                if (!(level <= image)) {
                    image = level;
                }
            }
        }
        std::printf("%u,%u,%.9f,%.6f,%.6f,%u,%llu,%.6f\n", rates.first, rates.second, passError, residual, stop,
                    plan.lookaheadInputFrames(), static_cast<unsigned long long>(plan.tableBytes()), image);
        KEEL_CHECK(passError <= .01);
        KEEL_CHECK(residual <= -100);
        if (ratio < 1) {
            KEEL_CHECK(stop <= -100);
        }
        if (ratio > 1) {
            KEEL_CHECK(image <= -100);
        }
    }
}
