#include <keel/render/golden.hpp>

#include <cmath>
#include <filesystem>
#include <sstream>

namespace keel::render {

std::string Comparison::describe() const {
    std::ostringstream s;
    if (!sameShape) {
        s << "shapes differ";
        return s.str();
    }
    if (equal) {
        s << "equal (max abs error " << maxAbsError << ", rms error " << rmsError << ")";
        if (nonFinite > 0) {
            s << "; " << nonFinite << " samples are not numbers, the first at channel " << nonFiniteChannel
              << " frame " << nonFiniteFrame;
        }
        return s.str();
    }
    s << differing << " samples outside the tolerance; first at channel " << channel << " frame " << frame
      << "; max abs error " << maxAbsError << ", rms error " << rmsError;
    if (nonFinite > 0) {
        // Without this the reader sees an infinite error and no cause, which is what a golden written from
        // a render holding a NaN looks like on its next run: the file stores 0 where the render has a NaN.
        s << "; " << nonFinite << " samples of the render are not numbers, the first at channel "
          << nonFiniteChannel << " frame " << nonFiniteFrame;
    }
    return s.str();
}

Comparison compare(const AudioFile& actual, const AudioFile& expected, const Tolerance& tolerance) noexcept {
    Comparison result;
    result.sameShape = actual.numChannels() == expected.numChannels() && actual.numFrames() == expected.numFrames() &&
                       actual.isRectangular() && expected.isRectangular();
    if (!result.sameShape) {
        return result;
    }
    double sumSquares = 0.0;
    std::int64_t count = 0;
    for (std::uint32_t c = 0; c < actual.numChannels(); ++c) {
        for (std::int64_t f = 0; f < actual.numFrames(); ++f) {
            const double a = static_cast<double>(actual.at(c, f));
            const double b = static_cast<double>(expected.at(c, f));
            const double error = std::fabs(a - b);
            bool within = false;
            switch (tolerance.kind) {
            case Tolerance::Kind::Exact:
                within = actual.at(c, f) == expected.at(c, f) || (std::isnan(a) && std::isnan(b));
                break;
            case Tolerance::Kind::Absolute:
                within = error <= tolerance.value;
                break;
            case Tolerance::Kind::Relative: {
                const double magnitude = std::fmax(std::fmax(std::fabs(a), std::fabs(b)), tolerance.floor);
                within = error <= tolerance.value * magnitude;
                break;
            }
            }
            if (std::isfinite(error)) {
                result.maxAbsError = error > result.maxAbsError ? error : result.maxAbsError;
                sumSquares += error * error;
            } else if (!within) {
                result.maxAbsError = std::numeric_limits<double>::infinity();
            }
            if (!std::isfinite(a)) {
                if (result.nonFinite == 0) {
                    result.nonFiniteChannel = c;
                    result.nonFiniteFrame = f;
                }
                ++result.nonFinite;
            }
            ++count;
            if (!within) {
                if (result.differing == 0) {
                    result.channel = c;
                    result.frame = f;
                }
                ++result.differing;
            }
        }
    }
    result.rmsError = count > 0 ? std::sqrt(sumSquares / static_cast<double>(count)) : 0.0;
    result.equal = result.differing == 0;
    return result;
}

bool compareWithGolden(const AudioFile& actual, const std::string& goldenPath, const Tolerance& tolerance, bool update,
                       Comparison& out, std::string& error) {
    if (update || !std::filesystem::exists(goldenPath)) {
        // Compared with itself first, which counts the samples that are not numbers. A WAV stores 0 for
        // those whatever the coding (docs/AUDIO_FILES.md §8), so a golden written from such a render could
        // never match it again: the next run would read an infinite error and no cause. The render is the
        // defect; refusing here says so while the file that cannot be matched does not yet exist.
        out = compare(actual, actual, tolerance);
        if (out.nonFinite > 0) {
            std::ostringstream s;
            s << goldenPath << ": not written, because the render holds " << out.nonFinite
              << " samples that are not numbers, the first at channel " << out.nonFiniteChannel << " frame "
              << out.nonFiniteFrame << "; a WAV golden stores 0 for those and could never match this render";
            error = s.str();
            out.equal = false;
            return false;
        }
        if (!writeWav(goldenPath, actual, WavFormat::Float32, error)) {
            return false;
        }
        return true;
    }
    AudioFile golden;
    if (!readWav(goldenPath, golden, error)) {
        return false;
    }
    out = compare(actual, golden, tolerance);
    return true;
}

} // namespace keel::render
