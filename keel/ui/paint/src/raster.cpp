#include <keel/ui/paint/raster.hpp>

#include <keel/base/assert.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace keel::ui {

double CoverageMask::area() const noexcept {
    double sum = 0.0;
    for (const std::uint8_t c : coverage) {
        sum += c;
    }
    return sum / 255.0;
}

// The accumulation buffer has (width + 2) columns per row: a segment ending exactly at
// x = width touches column width and spills into width + 1. Every value is the signed area a
// segment sweeps in a pixel; a running sum along the row yields the winding-weighted coverage.
// The buffer stays zero between calls (touched cells are cleared after resolving), and every
// row records the span of columns it touched and a bit per cell a sweep wrote, so that resolving
// is proportional to the edges: between two written cells the running sum is constant.
void Rasterizer::accumulateLine(Point p0, Point p1, std::int32_t width, std::int32_t height) noexcept {
    if (std::abs(p0.y - p1.y) < 1.0e-9f) {
        return; // horizontal edges sweep no area between scanlines
    }
    float dir = 1.0f;
    if (p0.y > p1.y) {
        std::swap(p0, p1);
        dir = -1.0f;
    }
    const std::size_t stride = static_cast<std::size_t>(width) + 2;
    const float dxdy = (p1.x - p0.x) / (p1.y - p0.y);
    float x = p0.x;
    std::int32_t y0 = static_cast<std::int32_t>(std::floor(p0.y));
    if (p0.y < 0.0f) {
        x -= p0.y * dxdy; // advance to the top edge of the buffer
        y0 = 0;
    }
    const std::int32_t y1 = std::min(height, static_cast<std::int32_t>(std::ceil(p1.y)));
    for (std::int32_t y = y0; y < y1; ++y) {
        float* row = acc_.data() + static_cast<std::size_t>(y) * stride;
        const float yf = static_cast<float>(y);
        const float dy = std::min(yf + 1.0f, p1.y) - std::max(yf, p0.y);
        const float xnext = x + dxdy * dy;
        const float d = dy * dir;
        float xa = x;
        float xb = xnext;
        if (xa > xb) {
            std::swap(xa, xb);
        }
        // Segments are clipped to [0, width] before they get here.
        xa = std::clamp(xa, 0.0f, static_cast<float>(width));
        xb = std::clamp(xb, 0.0f, static_cast<float>(width));
        const float x0floor = std::floor(xa);
        const std::int32_t x0i = static_cast<std::int32_t>(x0floor);
        const float x1ceil = std::ceil(xb);
        const std::int32_t x1i = static_cast<std::int32_t>(x1ceil);
        KEEL_ASSERT(x0i >= 0 && x1i <= width + 1);
        Span& span = spans_[static_cast<std::size_t>(y)];
        const std::int32_t lastWritten = std::max(x1i, x0i + 1);
        span.first = std::min(span.first, x0i);
        span.last = std::max(span.last, lastWritten);
        {
            // Every cell from x0i to lastWritten is written below: mark the range.
            std::uint64_t* bits = touched_.data() + static_cast<std::size_t>(y) * touchedWords_;
            const std::int32_t w0 = x0i >> 6;
            const std::int32_t w1 = lastWritten >> 6;
            const std::uint64_t lowMask = ~std::uint64_t{0} << (x0i & 63);
            const std::uint64_t highMask = ~std::uint64_t{0} >> (63 - (lastWritten & 63));
            if (w0 == w1) {
                bits[w0] |= lowMask & highMask;
            } else {
                bits[w0] |= lowMask;
                for (std::int32_t w = w0 + 1; w < w1; ++w) {
                    bits[w] = ~std::uint64_t{0};
                }
                bits[w1] |= highMask;
            }
        }
        if (x1i <= x0i + 1) {
            // The sweep stays inside one pixel column.
            const float xmf = 0.5f * (xa + xb) - x0floor;
            row[x0i] += d - d * xmf;
            row[x0i + 1] += d * xmf;
        } else {
            const float s = 1.0f / (xb - xa);
            const float x0f = xa - x0floor;
            const float a0 = 0.5f * s * (1.0f - x0f) * (1.0f - x0f);
            const float x1f = xb - x1ceil + 1.0f;
            const float am = 0.5f * s * x1f * x1f;
            row[x0i] += d * a0;
            if (x1i == x0i + 2) {
                row[x0i + 1] += d * (1.0f - a0 - am);
            } else {
                const float a1 = s * (1.5f - x0f);
                row[x0i + 1] += d * (a1 - a0);
                for (std::int32_t xi = x0i + 2; xi < x1i - 1; ++xi) {
                    row[xi] += d * s;
                }
                const float a2 = a1 + static_cast<float>(x1i - x0i - 3) * s;
                row[x1i - 1] += d * (1.0f - a2 - am);
            }
            row[x1i] += d * am;
        }
        x = xnext;
    }
}

bool Rasterizer::accumulate(const FlatPath& flat, const IntRect& clip) {
    bounds_ = {};
    if (flat.empty() || clip.isEmpty()) {
        return false;
    }
    const Rect fb = flat.bounds();
    if (fb.isEmpty()) {
        return false;
    }
    const IntRect bounds = IntRect::enclosing(fb).intersection(clip);
    if (bounds.isEmpty()) {
        return false;
    }
    const std::int32_t width = bounds.width;
    const std::int32_t height = bounds.height;
    const std::size_t stride = static_cast<std::size_t>(width) + 2;
    const std::size_t cells = stride * static_cast<std::size_t>(height) + 2;
    if (acc_.size() < cells) {
        acc_.resize(cells, 0.0f); // new cells are zero; existing ones are zero by invariant
    }
    spans_.assign(static_cast<std::size_t>(height), Span{width + 2, -1});
    touchedWords_ = (stride + 63) / 64;
    if (const std::size_t words = touchedWords_ * static_cast<std::size_t>(height); touched_.size() < words) {
        touched_.resize(words, 0); // new words are zero; existing ones are zero by invariant
    }

    const float ox = static_cast<float>(bounds.x);
    const float oy = static_cast<float>(bounds.y);
    const float w = static_cast<float>(width);
    const float h = static_cast<float>(height);

    // Every edge is clipped to the buffer: rows outside are skipped by the accumulator, and
    // parts left of x = 0 or right of x = width become vertical edges on those lines, which keeps
    // their winding contribution for the pixels in between.
    const auto edge = [&](Point a, Point b) {
        a.x -= ox;
        a.y -= oy;
        b.x -= ox;
        b.y -= oy;
        if ((a.y <= 0.0f && b.y <= 0.0f) || (a.y >= h && b.y >= h)) {
            return;
        }
        // Split at x = 0 and x = w so that clamping does not bend the visible part.
        Point pts[4];
        std::size_t count = 0;
        pts[count++] = a;
        for (const float boundary : {0.0f, w}) {
            if ((a.x < boundary && b.x > boundary) || (a.x > boundary && b.x < boundary)) {
                const float t = (boundary - a.x) / (b.x - a.x);
                pts[count++] = {boundary, a.y + (b.y - a.y) * t};
            }
        }
        pts[count++] = b;
        if (count == 4 && ((pts[1].x < pts[2].x) != (a.x < b.x))) {
            std::swap(pts[1], pts[2]);
        }
        for (std::size_t i = 0; i + 1 < count; ++i) {
            Point p = pts[i];
            Point q = pts[i + 1];
            p.x = std::clamp(p.x, 0.0f, w);
            q.x = std::clamp(q.x, 0.0f, w);
            accumulateLine(p, q, width, height);
        }
    };

    for (const FlatContour& contour : flat.contours) {
        if (contour.count < 2) {
            continue;
        }
        // A point that is not finite is left out and its neighbours are joined, so the contour stays
        // closed: a filled curve with one sample that is not a number draws without that sample.
        // Until 2026-11-12 nothing refused such a point. Every test on the way is a comparison, which
        // a NaN passes as false, and accumulateLine then took its first row from a cast of NaN: the
        // loop ran from INT_MIN and wrote through spans_, touched_ and the accumulation buffer far
        // below them, with an assertion as the only guard (found by reading, in the review's second
        // pass).
        const Point* pts = flat.points.data() + contour.begin;
        bool any = false;
        Point first{};
        Point previous{};
        for (std::uint32_t i = 0; i < contour.count; ++i) {
            const Point p = pts[i];
            if (!(std::isfinite(p.x) && std::isfinite(p.y))) {
                continue;
            }
            if (any) {
                edge(previous, p);
            } else {
                first = p;
                any = true;
            }
            previous = p;
        }
        if (any) {
            edge(previous, first); // closing edge, explicit or implied
        }
    }
    bounds_ = bounds;
    return true;
}

namespace {

/// The coverage byte of a running sum under a fill rule.
[[nodiscard]] std::uint8_t resolveCoverage(float acc, FillRule rule) noexcept {
    float c = std::abs(acc);
    if (rule == FillRule::NonZero) {
        c = std::min(c, 1.0f);
    } else {
        c = std::fmod(c, 2.0f);
        if (c > 1.0f) {
            c = 2.0f - c;
        }
    }
    return static_cast<std::uint8_t>(c * 255.0f + 0.5f);
}

} // namespace

bool Rasterizer::rasterize(const FlatPath& flat, FillRule rule, const IntRect& clip, CoverageMask& out) {
    out.clear();
    if (!accumulate(flat, clip)) {
        return false;
    }
    const IntRect bounds = bounds_;
    const std::int32_t width = bounds.width;
    const std::int32_t height = bounds.height;
    const std::size_t stride = static_cast<std::size_t>(width) + 2;
    out.bounds = bounds;
    out.coverage.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    bool any = false;
    const auto resolve = [rule](float acc) noexcept { return resolveCoverage(acc, rule); };
    for (std::int32_t y = 0; y < height; ++y) {
        float* row = acc_.data() + static_cast<std::size_t>(y) * stride;
        std::uint8_t* dst = out.coverage.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        const Span span = spans_[static_cast<std::size_t>(y)];
        if (span.last < span.first) {
            std::memset(dst, 0, static_cast<std::size_t>(width));
            continue;
        }
        const std::int32_t first = std::max(span.first, 0);
        const std::int32_t lastCell = std::min(span.last, width + 1); // inclusive
        if (first > 0) {
            std::memset(dst, 0, static_cast<std::size_t>(first));
        }
        // Walk the written cells in order; the running sum is constant between them, so each
        // run of unwritten cells is one memset of the coverage it carries. Cells at x = width
        // and width + 1 (the spill columns) are cleared but never add to a pixel.
        std::uint64_t* bits = touched_.data() + static_cast<std::size_t>(y) * touchedWords_;
        float acc = 0.0f;
        std::int32_t x = first;
        for (std::int32_t wi = first >> 6, lastWord = lastCell >> 6; wi <= lastWord; ++wi) {
            std::uint64_t word = bits[wi];
            bits[wi] = 0;
            while (word != 0) {
                const std::int32_t b = (wi << 6) + std::countr_zero(word);
                word &= word - 1;
                if (b < width) {
                    if (b > x) {
                        const std::uint8_t run = resolve(acc);
                        std::memset(dst + x, run, static_cast<std::size_t>(b - x));
                        any = any || run != 0;
                    }
                    acc += row[b];
                    const std::uint8_t v = resolve(acc);
                    dst[b] = v;
                    any = any || v != 0;
                    x = b + 1;
                }
                row[b] = 0.0f;
            }
        }
        if (x < width) {
            // Beyond the last written cell the running sum is constant (zero for closed contours).
            const std::uint8_t v = resolve(acc);
            std::memset(dst + x, v, static_cast<std::size_t>(width - x));
            any = any || v != 0;
        }
    }
    if (!any) {
        out.clear();
    }
    return any;
}

// Tiles (M33). Each band of `tileHeight` rows is resolved in one walk over its written cells, in order,
// as the dense resolve walks them, and only the pixels of the columns a cell lies in are written,
// into a band buffer: the cell's own byte and the runs between cells inside the column, a run's
// byte being the byte of the cell before it, exactly as the dense mask has them (one resolve per
// cell). The byte at every column's start is recorded per row; a column no cell lies in is
// uniform when its rows all carry one byte, and its pixels are never written. The segments then
// take the mixed columns' pixels from the band buffer, or the recorded byte for a row that
// touched no cell there, and the uniform columns' value; adjacent columns of one kind (and, for
// the uniform ones, one value) merge into a segment.
bool Rasterizer::rasterizeTiles(const FlatPath& flat, FillRule rule, const IntRect& clip, std::int32_t tileWidth, std::int32_t tileHeight,
                                CoverageTiles& out) {
    out.clear();
    tileWidth = std::max(tileWidth, 8);
    tileHeight = std::max(tileHeight, 8);
    if (!accumulate(flat, clip)) {
        return false;
    }
    const IntRect bounds = bounds_;
    const std::int32_t width = bounds.width;
    const std::int32_t height = bounds.height;
    const std::size_t stride = static_cast<std::size_t>(width) + 2;
    const std::int32_t columns = (width + tileWidth - 1) / tileWidth;
    const auto columnCount = static_cast<std::size_t>(columns);
    const std::size_t columnWords = (columnCount + 63) / 64;
    out.bounds = bounds;
    out.tileWidth = tileWidth;
    out.tileHeight = tileHeight;
    rowStart_.resize(static_cast<std::size_t>(tileHeight) * columnCount);
    band_.resize(static_cast<std::size_t>(tileHeight) * static_cast<std::size_t>(width));
    rowTouched_.resize(static_cast<std::size_t>(tileHeight) * columnWords);
    columnMixed_.assign(columnCount, 0);
    columnValue_.assign(columnCount, 0);
    const auto touchedIn = [&](std::int32_t r, std::int32_t c) noexcept {
        return (rowTouched_[static_cast<std::size_t>(r) * columnWords + static_cast<std::size_t>(c >> 6)] >> (c & 63)) & 1u;
    };
    bool any = false;
    for (std::int32_t y0 = 0; y0 < height; y0 += tileHeight) {
        const std::int32_t bandRows = std::min(tileHeight, height - y0);
        std::fill(columnMixed_.begin(), columnMixed_.end(), std::uint8_t{0});
        std::fill(rowTouched_.begin(), rowTouched_.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(bandRows) * columnWords), std::uint64_t{0});
        // The walk: the pixels of the touched columns into the band buffer, the sums at every
        // column start, the touched columns per row and per band.
        for (std::int32_t r = 0; r < bandRows; ++r) {
            const std::int32_t y = y0 + r;
            std::uint8_t* starts = rowStart_.data() + static_cast<std::size_t>(r) * columnCount;
            std::uint8_t* bandRow = band_.data() + static_cast<std::size_t>(r) * static_cast<std::size_t>(width);
            std::uint64_t* rowBits = rowTouched_.data() + static_cast<std::size_t>(r) * columnWords;
            const Span span = spans_[static_cast<std::size_t>(y)];
            float acc = 0.0f;
            std::uint8_t runByte = 0; // the byte of the run after the last cell: resolve(acc)
            std::int32_t c = 0;
            if (span.last >= span.first) {
                float* row = acc_.data() + static_cast<std::size_t>(y) * stride;
                std::uint64_t* bits = touched_.data() + static_cast<std::size_t>(y) * touchedWords_;
                const std::int32_t first = std::max(span.first, 0);
                const std::int32_t lastCell = std::min(span.last, width + 1);
                std::int32_t column = -1;   // the column of the previous cell
                std::int32_t columnEnd = 0; // one past that column's last pixel
                std::int32_t nextStart = 0; // the start of column c, the next one to record
                std::int32_t x = 0;         // the next pixel to write in the column
                for (std::int32_t wi = first >> 6, lastWord = lastCell >> 6; wi <= lastWord; ++wi) {
                    std::uint64_t word = bits[wi];
                    bits[wi] = 0;
                    while (word != 0) {
                        const std::int32_t b = (wi << 6) + std::countr_zero(word);
                        word &= word - 1;
                        while (c < columns && nextStart <= b) {
                            starts[c++] = runByte;
                            nextStart += tileWidth;
                        }
                        if (b >= width) {
                            row[b] = 0.0f; // the spill columns never add to a pixel
                            continue;
                        }
                        if (b >= columnEnd) {
                            if (column >= 0) {
                                // The previous column's tail carries the run after its last cell.
                                const std::int32_t end = std::min(columnEnd, width);
                                if (x < end) {
                                    std::memset(bandRow + x, runByte, static_cast<std::size_t>(end - x));
                                    any = any || runByte != 0;
                                }
                            }
                            do {
                                ++column;
                                columnEnd += tileWidth;
                            } while (b >= columnEnd);
                            x = columnEnd - tileWidth;
                            rowBits[column >> 6] |= std::uint64_t{1} << (column & 63);
                            columnMixed_[static_cast<std::size_t>(column)] = 1;
                        }
                        if (b > x) {
                            std::memset(bandRow + x, runByte, static_cast<std::size_t>(b - x));
                            any = any || runByte != 0;
                        }
                        acc += row[b];
                        row[b] = 0.0f;
                        runByte = resolveCoverage(acc, rule);
                        bandRow[b] = runByte;
                        any = any || runByte != 0;
                        x = b + 1;
                    }
                }
                if (column >= 0) {
                    const std::int32_t end = std::min(columnEnd, width);
                    if (x < end) {
                        std::memset(bandRow + x, runByte, static_cast<std::size_t>(end - x));
                        any = any || runByte != 0;
                    }
                }
            }
            while (c < columns) {
                starts[c++] = runByte;
            }
        }
        // A column no cell lies in is uniform when its rows all carry one byte.
        for (std::int32_t c = 0; c < columns; ++c) {
            const std::uint8_t v0 = rowStart_[static_cast<std::size_t>(c)];
            columnValue_[static_cast<std::size_t>(c)] = v0;
            if (columnMixed_[static_cast<std::size_t>(c)] != 0) {
                continue;
            }
            for (std::int32_t r = 1; r < bandRows; ++r) {
                if (rowStart_[static_cast<std::size_t>(r) * columnCount + static_cast<std::size_t>(c)] != v0) {
                    columnMixed_[static_cast<std::size_t>(c)] = 1;
                    break;
                }
            }
        }
        // Segments: runs of uniform columns of one value, runs of mixed columns.
        CoverageTiles::Row rowOut;
        rowOut.y = bounds.y + y0;
        rowOut.height = bandRows;
        rowOut.first = static_cast<std::uint32_t>(out.segments.size());
        std::int32_t c = 0;
        while (c < columns) {
            const bool mixed = columnMixed_[static_cast<std::size_t>(c)] != 0;
            const std::uint8_t value = columnValue_[static_cast<std::size_t>(c)];
            std::int32_t end = c + 1;
            while (end < columns && (columnMixed_[static_cast<std::size_t>(end)] != 0) == mixed &&
                   (mixed || columnValue_[static_cast<std::size_t>(end)] == value)) {
                ++end;
            }
            const std::int32_t x0 = c * tileWidth;
            const std::int32_t x1 = std::min(end * tileWidth, width);
            CoverageTiles::Segment seg;
            seg.x = bounds.x + x0;
            seg.width = x1 - x0;
            seg.value = value;
            seg.mixed = mixed;
            if (mixed) {
                // The segment's pixels: the band buffer where the row touched the column, the
                // recorded sum's byte where it did not.
                seg.pixels = static_cast<std::uint32_t>(out.pixels.size());
                out.pixels.resize(out.pixels.size() + static_cast<std::size_t>(seg.width) * static_cast<std::size_t>(bandRows));
                for (std::int32_t r = 0; r < bandRows; ++r) {
                    std::uint8_t* dst = out.pixels.data() + seg.pixels + static_cast<std::size_t>(r) * static_cast<std::size_t>(seg.width);
                    const std::uint8_t* bandRow = band_.data() + static_cast<std::size_t>(r) * static_cast<std::size_t>(width);
                    const std::uint8_t* starts = rowStart_.data() + static_cast<std::size_t>(r) * columnCount;
                    // Runs of touched columns copy as one; runs of untouched columns of one byte fill as one.
                    std::int32_t col = c;
                    while (col < end) {
                        std::int32_t run = col + 1;
                        const std::int32_t cx0 = col * tileWidth;
                        if (touchedIn(r, col) != 0) {
                            while (run < end && touchedIn(r, run) != 0) {
                                ++run;
                            }
                            const std::int32_t cx1 = std::min(run * tileWidth, width);
                            std::memcpy(dst + (cx0 - x0), bandRow + cx0, static_cast<std::size_t>(cx1 - cx0));
                        } else {
                            const std::uint8_t v = starts[col];
                            while (run < end && touchedIn(r, run) == 0 && starts[run] == v) {
                                ++run;
                            }
                            const std::int32_t cx1 = std::min(run * tileWidth, width);
                            std::memset(dst + (cx0 - x0), v, static_cast<std::size_t>(cx1 - cx0));
                            any = any || v != 0;
                        }
                        col = run;
                    }
                }
            } else {
                any = any || value != 0;
            }
            out.segments.push_back(seg);
            ++rowOut.count;
            c = end;
        }
        out.rows.push_back(rowOut);
    }
    if (!any) {
        out.clear();
    }
    return any;
}

std::uint8_t CoverageTiles::at(std::int32_t px, std::int32_t py) const noexcept {
    if (!bounds.contains(px, py) || tileHeight <= 0) {
        return 0;
    }
    const std::size_t rowIndex = static_cast<std::size_t>((py - bounds.y) / tileHeight);
    if (rowIndex >= rows.size()) {
        return 0;
    }
    const Row& row = rows[rowIndex];
    for (std::uint32_t i = row.first; i < row.first + row.count; ++i) {
        const Segment& seg = segments[i];
        if (px >= seg.x && px < seg.x + seg.width) {
            if (!seg.mixed) {
                return seg.value;
            }
            return pixels[seg.pixels + static_cast<std::size_t>(py - row.y) * static_cast<std::size_t>(seg.width) + static_cast<std::size_t>(px - seg.x)];
        }
    }
    return 0;
}

void CoverageTiles::expand(CoverageMask& out) const {
    out.clear();
    if (bounds.isEmpty()) {
        return;
    }
    out.bounds = bounds;
    out.coverage.assign(static_cast<std::size_t>(bounds.width) * static_cast<std::size_t>(bounds.height), 0);
    for (const Row& row : rows) {
        for (std::uint32_t i = row.first; i < row.first + row.count; ++i) {
            const Segment& seg = segments[i];
            for (std::int32_t r = 0; r < row.height; ++r) {
                std::uint8_t* dst = out.coverage.data() + static_cast<std::size_t>(row.y + r - bounds.y) * static_cast<std::size_t>(bounds.width) +
                                    static_cast<std::size_t>(seg.x - bounds.x);
                if (seg.mixed) {
                    std::memcpy(dst, pixels.data() + seg.pixels + static_cast<std::size_t>(r) * static_cast<std::size_t>(seg.width), static_cast<std::size_t>(seg.width));
                } else {
                    std::memset(dst, seg.value, static_cast<std::size_t>(seg.width));
                }
            }
        }
    }
}

} // namespace keel::ui
