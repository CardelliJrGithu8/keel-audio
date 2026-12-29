// Golden comparison policies and the record-or-compare helper.

#include <keel/render/golden.hpp>
#include <keel/testing/test.hpp>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <string>

using namespace keel;
using keel::render::AudioFile;
using keel::render::Comparison;
using keel::render::Tolerance;

namespace {

std::string scratchPath(const char* name) {
    // One file set per test process: suites of two build legs run side by side and must not race
    // on the same names (as keel/ui/hotreload/tests/reload_test.cpp).
    static const std::string suffix = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    return (std::filesystem::temp_directory_path() / (suffix + "-" + name)).string();
}

AudioFile make(float base, std::int64_t frames = 50) {
    AudioFile audio;
    audio.resize(2, frames);
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (std::int64_t f = 0; f < frames; ++f) {
            audio.channels[c][static_cast<std::size_t>(f)] = base + 0.01f * static_cast<float>(f) + static_cast<float>(c);
        }
    }
    return audio;
}

} // namespace

KEEL_TEST(render_golden_comparison_policies) {
    const AudioFile a = make(0.0f);
    AudioFile b = a;
    KEEL_CHECK(render::compare(a, b, Tolerance::exact()).equal);

    b.channels[1][10] += 1e-4f;
    const Comparison exact = render::compare(a, b, Tolerance::exact());
    KEEL_CHECK_FALSE(exact.equal);
    KEEL_CHECK(exact.sameShape);
    KEEL_CHECK_EQ(exact.channel, 1u);
    KEEL_CHECK_EQ(exact.frame, 10);
    KEEL_CHECK_EQ(exact.differing, 1);
    KEEL_CHECK(exact.maxAbsError > 9e-5 && exact.maxAbsError < 1.1e-4);
    KEEL_CHECK(exact.describe().find("frame 10") != std::string::npos);

    KEEL_CHECK(render::compare(a, b, Tolerance::absolute(2e-4)).equal);
    KEEL_CHECK_FALSE(render::compare(a, b, Tolerance::absolute(5e-5)).equal);
    KEEL_CHECK(render::compare(a, b, Tolerance::relative(1e-3)).equal);       // 1e-4 relative to ~1.1
    KEEL_CHECK_FALSE(render::compare(a, b, Tolerance::relative(1e-5)).equal);

    const Comparison shape = render::compare(a, make(0.0f, 40), Tolerance::exact());
    KEEL_CHECK_FALSE(shape.equal);
    KEEL_CHECK_FALSE(shape.sameShape);
    KEEL_CHECK(shape.describe().find("shapes differ") != std::string::npos);
}

KEEL_TEST(render_golden_files_are_recorded_when_missing_and_compared_afterwards) {
    const std::string path = scratchPath("keel-render-golden.wav");
    std::filesystem::remove(path);
    const AudioFile rendered = make(0.1f);
    Comparison comparison;
    std::string error;
    KEEL_REQUIRE(render::compareWithGolden(rendered, path, Tolerance::exact(), false, comparison, error));
    KEEL_CHECK(comparison.equal); // recorded
    KEEL_CHECK(std::filesystem::exists(path));

    KEEL_REQUIRE(render::compareWithGolden(rendered, path, Tolerance::exact(), false, comparison, error));
    KEEL_CHECK(comparison.equal);

    AudioFile changed = rendered;
    changed.channels[0][3] = 5.0f;
    KEEL_REQUIRE(render::compareWithGolden(changed, path, Tolerance::exact(), false, comparison, error));
    KEEL_CHECK_FALSE(comparison.equal);
    KEEL_CHECK_EQ(comparison.frame, 3);

    KEEL_REQUIRE(render::compareWithGolden(changed, path, Tolerance::exact(), true, comparison, error)); // update
    KEEL_REQUIRE(render::compareWithGolden(changed, path, Tolerance::exact(), false, comparison, error));
    KEEL_CHECK(comparison.equal);
    std::filesystem::remove(path);
}

KEEL_TEST(render_a_golden_is_refused_for_a_render_holding_a_sample_that_is_not_a_number) {
    // A WAV stores 0 for a NaN or an infinity whatever the coding (docs/AUDIO_FILES.md §8), so a golden
    // written from a render holding one could never match that render again: every later run would read an
    // infinite error and no cause. The render is the defect, and it is named here, before the file exists.
    const std::string path = scratchPath("keel-render-golden-nan.wav");
    std::filesystem::remove(path);
    AudioFile broken = make(0.2f);
    broken.channels[1][7] = std::numeric_limits<float>::quiet_NaN();
    broken.channels[0][9] = std::numeric_limits<float>::infinity();

    Comparison comparison;
    std::string error;
    KEEL_CHECK_FALSE(render::compareWithGolden(broken, path, Tolerance::exact(), false, comparison, error));
    KEEL_CHECK_FALSE(std::filesystem::exists(path)); // nothing was written
    KEEL_CHECK_EQ(comparison.nonFinite, 2);
    KEEL_CHECK_EQ(comparison.nonFiniteChannel, 0u); // channel 0 frame 9 comes first in the walk
    KEEL_CHECK_EQ(comparison.nonFiniteFrame, 9);
    KEEL_CHECK_FALSE(comparison.equal);
    std::printf("  refused: %s\n", error.c_str());
    KEEL_CHECK(error.find("not numbers") != std::string::npos);
    KEEL_CHECK(error.find("frame 9") != std::string::npos);

    // A render with no such sample still records and matches, so the refusal is about the sample and not
    // about this path.
    const AudioFile sound = make(0.2f);
    KEEL_REQUIRE(render::compareWithGolden(sound, path, Tolerance::exact(), false, comparison, error));
    KEEL_CHECK(comparison.equal);
    KEEL_CHECK_EQ(comparison.nonFinite, 0);

    // Two renders compared in memory still answer their own question: a NaN facing the same NaN is the same
    // output, and the count says they hold one.
    const Comparison twice = render::compare(broken, broken, Tolerance::exact());
    KEEL_CHECK(twice.equal);
    KEEL_CHECK_EQ(twice.nonFinite, 2);
    KEEL_CHECK(twice.describe().find("not numbers") != std::string::npos);
    std::filesystem::remove(path);
}
