#include <keel/dsp/sinc_table.hpp>

#include <keel/base/assert.hpp>
#include <keel/dsp/types.hpp>

#include <cmath>
#include <cstdint>
#include <numbers>
#include <utility>

namespace keel::dsp {

namespace {

/// Modified Bessel function of the first kind, order 0, by the power series
/// sum_k ((x/2)^k / k!)^2, terminated when a term drops below 1e-17 of the running sum.
[[nodiscard]] double besselI0(double x) noexcept
{
    const double halfX = 0.5 * x;
    double term = 1.0;
    double sum = 1.0;
    for (int k = 1; k <= 500; ++k) {
        const double factor = halfX / static_cast<double>(k);
        term *= factor * factor;
        sum += term;
        if (term < 1.0e-17 * sum) {
            break;
        }
    }
    return sum;
}

constexpr std::size_t kAlignFloats = kBufferAlignment / sizeof(float);

}  // namespace

std::size_t SincTable::alignedOffset(const float* base) noexcept KEEL_RT
{
    const auto address = reinterpret_cast<std::uintptr_t>(base);
    const std::size_t misalignment = static_cast<std::size_t>(address % kBufferAlignment);
    return ((kBufferAlignment - misalignment) % kBufferAlignment) / sizeof(float);
}

SincTable::SincTable(const base::NonRealtime&, int taps, int oversample)
    : SincTable(Build{}, taps, oversample, defaultKaiserBeta(taps), 1.0)
{
}

SincTable::SincTable(const base::NonRealtime&, int taps, int oversample, double kaiserBeta, double cutoff)
    : SincTable(Build{}, taps, oversample, kaiserBeta, cutoff)
{
}

SincTable::SincTable(int taps, int oversample)
    : SincTable(Build{}, taps, oversample, defaultKaiserBeta(taps), 1.0)
{
}

SincTable::SincTable(int taps, int oversample, double kaiserBeta, double cutoff)
    : SincTable(Build{}, taps, oversample, kaiserBeta, cutoff)
{
}

SincTable::SincTable(Build, int taps, int oversample, double kaiserBeta, double cutoff)
    : taps_(taps), oversample_(oversample), beta_(kaiserBeta), cutoff_(cutoff)
{
    KEEL_ASSERT(taps >= 2 && taps <= 64 && (taps % 2) == 0);
    KEEL_ASSERT(oversample >= 1 && oversample <= 65536);
    KEEL_ASSERT(kaiserBeta > 0.0);
    KEEL_ASSERT(cutoff > 0.0 && cutoff <= 1.0);
    build();
}

SincTable::SincTable(const SincTable& other)
    : taps_(other.taps_), oversample_(other.oversample_), beta_(other.beta_), cutoff_(other.cutoff_)
{
    // The aligned start depends on the new allocation's address, so copy row by row into a
    // freshly aligned buffer rather than copying the padding layout.
    storage_.assign(other.storage_.size(), 0.0f);
    float* rowData = storage_.data() + alignedOffset(storage_.data());
    rows_ = rowData;
    if (other.rows_ != nullptr) {
        const std::size_t rowFloats = static_cast<std::size_t>(rows()) * static_cast<std::size_t>(taps_);
        for (std::size_t i = 0; i < rowFloats; ++i) {
            rowData[i] = other.rows_[i];
        }
    }
}

SincTable::SincTable(SincTable&& other) noexcept
    : storage_(std::move(other.storage_)), rows_(other.rows_), taps_(other.taps_), oversample_(other.oversample_),
      beta_(other.beta_), cutoff_(other.cutoff_)
{
    // Moving a std::vector keeps its buffer, so rows_ stays valid.
    other.rows_ = nullptr;
    other.taps_ = 0;
    other.oversample_ = 0;
}

SincTable& SincTable::operator=(const SincTable& other)
{
    if (this != &other) {
        SincTable copy(other);
        *this = std::move(copy);
    }
    return *this;
}

SincTable& SincTable::operator=(SincTable&& other) noexcept
{
    if (this != &other) {
        storage_ = std::move(other.storage_);
        rows_ = other.rows_;
        taps_ = other.taps_;
        oversample_ = other.oversample_;
        beta_ = other.beta_;
        cutoff_ = other.cutoff_;
        other.rows_ = nullptr;
        other.taps_ = 0;
        other.oversample_ = 0;
    }
    return *this;
}

const float* SincTable::row(int phaseIndex) const noexcept KEEL_RT
{
    KEEL_EXPECT(phaseIndex >= 0 && phaseIndex <= oversample_ + 1);
    return rows_ + static_cast<std::size_t>(phaseIndex) * static_cast<std::size_t>(taps_);
}

std::size_t SincTable::footprintBytes() const noexcept KEEL_RT
{
    return storage_.capacity() * sizeof(float);
}

void SincTable::build()
{
    const int n = taps_;
    const int half = n / 2;
    const int numRows = rows();
    const std::size_t rowFloats = static_cast<std::size_t>(numRows) * static_cast<std::size_t>(n);

    // Over-allocate by one alignment unit so row 0 can start on a 64-byte boundary.
    storage_.assign(rowFloats + kAlignFloats, 0.0f);
    float* rowData = storage_.data() + alignedOffset(storage_.data());
    rows_ = rowData;

    const double pi = std::numbers::pi;
    const double invI0Beta = 1.0 / besselI0(beta_);
    const double invR = 1.0 / static_cast<double>(oversample_);
    const bool fullBand = cutoff_ == 1.0;

    double weights[64];
    for (int p = 0; p < numRows; ++p) {
        const double phi = static_cast<double>(p) * invR;
        const double sinPiPhi = std::sin(pi * phi);
        double sum = 0.0;
        for (int k = 0; k < n; ++k) {
            const int m = k - (half - 1);  // tap offset relative to floor(pos)
            const double d = static_cast<double>(m) - phi;  // signed distance from the read position
            double s;
            if (std::fabs(d) < 1.0e-12) {
                s = cutoff_;
            } else if (fullBand) {
                // sinc(m - phi) = -(-1)^m sin(pi phi) / (pi (m - phi)): exact zeros at integers.
                const double sign = ((m & 1) != 0) ? -1.0 : 1.0;
                s = -sign * sinPiPhi / (pi * d);
            } else {
                s = std::sin(pi * cutoff_ * d) / (pi * d);
            }
            const double u = d / static_cast<double>(half);
            const double w =
                (std::fabs(u) >= 1.0) ? 0.0 : besselI0(beta_ * std::sqrt(1.0 - u * u)) * invI0Beta;
            double v = s * w;
            if (std::fabs(v) < 1.0e-12) {
                v = 0.0;
            }
            weights[static_cast<std::size_t>(k)] = v;
            sum += v;
        }
        KEEL_ASSERT(sum > 0.5);
        const double norm = 1.0 / sum;
        float* rowOut = rowData + static_cast<std::size_t>(p) * static_cast<std::size_t>(n);
        double floatSum = 0.0;
        std::size_t largest = 0;
        for (int k = 0; k < n; ++k) {
            const std::size_t j = static_cast<std::size_t>(k);
            rowOut[j] = static_cast<float>(weights[j] * norm);
            floatSum += static_cast<double>(rowOut[j]);
            if (std::fabs(rowOut[j]) > std::fabs(rowOut[largest])) {
                largest = j;
            }
        }
        // Fold the float rounding residual into the largest tap so the row of floats sums to 1
        // within half an ulp of that tap (DC gain exact to ~1e-7 after float accumulation).
        rowOut[largest] = static_cast<float>(static_cast<double>(rowOut[largest]) + (1.0 - floatSum));
    }
}

}  // namespace keel::dsp
