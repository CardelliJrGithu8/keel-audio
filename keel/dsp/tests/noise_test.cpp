// Position-hashed white noise: statistics, determinism and partition independence.

#include <keel/dsp/noise.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <vector>

using namespace keel;
using keel::dsp::WhiteNoise;

KEEL_TEST(dsp_white_noise_is_uniform_and_deterministic) {
    WhiteNoise noise(7, 0);
    double sum = 0.0;
    double sumSquares = 0.0;
    float low = 1.0f;
    float high = -1.0f;
    constexpr int count = 100000;
    for (int i = 0; i < count; ++i) {
        const float v = noise.tick();
        sum += static_cast<double>(v);
        sumSquares += static_cast<double>(v) * static_cast<double>(v);
        low = std::fmin(low, v);
        high = std::fmax(high, v);
    }
    KEEL_CHECK(std::fabs(sum / count) < 0.01);                    // zero mean
    KEEL_CHECK_NEAR(std::sqrt(sumSquares / count), 1.0 / std::sqrt(3.0), 0.01); // uniform on [-1, 1)
    KEEL_CHECK(low >= -1.0f && low < -0.99f);
    KEEL_CHECK(high <= 1.0f && high > 0.99f);
    KEEL_CHECK_EQ(noise.position(), count);

    WhiteNoise again(7, 0);
    again.seek(1234);
    KEEL_CHECK_EQ(again.tick(), noise.at(1234));
    WhiteNoise otherStream(7, 1);
    KEEL_CHECK(otherStream.at(1234) != noise.at(1234));
    WhiteNoise otherSeed(8, 0);
    KEEL_CHECK(otherSeed.at(1234) != noise.at(1234));
    KEEL_CHECK_EQ(noise.seed(), 7u);
    KEEL_CHECK_EQ(otherStream.stream(), 1u);
}

KEEL_TEST(dsp_white_noise_does_not_depend_on_block_boundaries) {
    WhiteNoise whole(3, 2);
    std::vector<float> reference(1000);
    whole.process(reference.data(), 1000);

    WhiteNoise cut(3, 2);
    std::vector<float> pieces(1000);
    uint32_t offset = 0;
    const uint32_t plan[] = {7, 1, 300, 64, 128, 500};
    std::size_t index = 0;
    while (offset < 1000) {
        uint32_t n = plan[index++ % 6];
        if (n > 1000 - offset) {
            n = 1000 - offset;
        }
        cut.process(pieces.data() + offset, n);
        offset += n;
    }
    KEEL_CHECK(pieces == reference);

    float sink = 0.0f;
    KEEL_CHECK_REALTIME_SAFE("noise tick", [&]() noexcept {
        for (int i = 0; i < 64; ++i) {
            sink += cut.tick();
        }
    });
    KEEL_CHECK(std::isfinite(sink));
}
