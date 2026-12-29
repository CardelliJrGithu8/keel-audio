#pragma once

#include <keel/ui/paint/path.hpp>

#include <cstdint>
#include <vector>

// Coverage rasterisation (docs/UI_DESIGN.md §3): an exact-area scanline accumulator turns a
// flattened path in device pixels into 8-bit coverage. Pixel (i, j) is the square
// [i, i + 1) x [j, j + 1). The result is identical on every platform because no GPU is
// involved; the renderer composites these masks. Resolving walks only the cells a sweep wrote
// (a bitmap per row) and fills the runs between them, where the coverage is constant, with
// memset, so a wide filled band costs its edges plus a memset per row (M24). A large mask can be
// resolved as tiles instead (M33): the tiles no edge crosses are uniform and never written, the
// tiles an edge crosses are resolved as the dense mask is, so the renderer draws the interior as
// rectangles and stores the edges alone. Threads: any; an instance is not shared.

namespace keel::ui {

struct CoverageMask {
    IntRect bounds;                     ///< device pixels the coverage covers
    std::vector<std::uint8_t> coverage; ///< bounds.width * bounds.height, row-major, 0..255

    void clear() noexcept {
        bounds = {};
        coverage.clear();
    }
    [[nodiscard]] std::uint8_t at(std::int32_t px, std::int32_t py) const noexcept {
        if (!bounds.contains(px, py)) {
            return 0;
        }
        return coverage[static_cast<std::size_t>(py - bounds.y) * static_cast<std::size_t>(bounds.width) +
                        static_cast<std::size_t>(px - bounds.x)];
    }
    /// Sum of coverage in pixel units (the area for a non-overlapping path).
    [[nodiscard]] double area() const noexcept;
};

/// A large mask as tiles (M33, docs/UI_DESIGN.md §3): the mask's bounds cut into rows of
/// `tileHeight` pixels and columns of `tileWidth`, each row a list of horizontal segments of
/// whole tiles that are uniform (one coverage
/// value over the segment, most often 0 or 255) or mixed (their pixels stored row-major with the
/// segment's width as the stride). Byte for byte the dense mask: a mixed segment's pixels are
/// the same resolve, a uniform segment's value the run value the dense mask would memset. A
/// renderer draws uniform segments as rectangles and stores mixed ones alone.
struct CoverageTiles {
    struct Segment {
        std::int32_t x = 0;       ///< device pixels: the segment's left edge
        std::int32_t width = 0;   ///< device pixels
        std::uint32_t pixels = 0; ///< offset of the pixels in `pixels` when mixed
        std::uint8_t value = 0;   ///< the coverage when uniform
        bool mixed = false;
    };
    struct Row {
        std::int32_t y = 0;      ///< device pixels: the row's top
        std::int32_t height = 0; ///< pixels; the last row may be shorter than the tile
        std::uint32_t first = 0; ///< index of the row's first segment
        std::uint32_t count = 0;
    };
    IntRect bounds; ///< device pixels the tiles cover
    std::int32_t tileWidth = 0;
    std::int32_t tileHeight = 0;
    std::vector<Row> rows;
    std::vector<Segment> segments;
    std::vector<std::uint8_t> pixels; ///< the mixed segments' coverage
    void clear() noexcept {
        bounds = {};
        tileWidth = 0;
        tileHeight = 0;
        rows.clear();
        segments.clear();
        pixels.clear();
    }
    /// The coverage at a device pixel (0 outside the bounds).
    [[nodiscard]] std::uint8_t at(std::int32_t px, std::int32_t py) const noexcept;
    /// The tiles as a dense mask (tests and tools).
    void expand(CoverageMask& out) const;
    /// Pixels the mixed segments hold: what a renderer would store.
    [[nodiscard]] std::size_t mixedPixels() const noexcept { return pixels.size(); }
};

class Rasterizer {
public:
    /// Rasterises `flat` within `clip`. `out.bounds` is the flat bounds rounded out and clipped;
    /// returns false (and clears `out`) when nothing is covered. Open contours are closed
    /// implicitly, as every fill rule requires. Overlapping contours are exact in the interior
    /// and approximate on shared edge pixels (the accumulated area is clamped or folded).
    bool rasterize(const FlatPath& flat, FillRule rule, const IntRect& clip, CoverageMask& out);
    /// Rasterises `flat` within `clip` as tiles `tileWidth` pixels wide and `tileHeight` tall (8 at
    /// least each): the same coverage as rasterize(), with the pixels of the tiles no edge crosses
    /// never written. Returns false (and clears `out`) when nothing is covered.
    bool rasterizeTiles(const FlatPath& flat, FillRule rule, const IntRect& clip, std::int32_t tileWidth, std::int32_t tileHeight,
                        CoverageTiles& out);

private:
    /// Accumulates the edges of `flat` within `clip` into the buffers and sets bounds_; false
    /// when nothing can be covered.
    bool accumulate(const FlatPath& flat, const IntRect& clip);
    struct Span {
        std::int32_t first; ///< first touched column
        std::int32_t last;  ///< last touched column (inclusive); below first when untouched
    };
    void accumulateLine(Point p0, Point p1, std::int32_t width, std::int32_t height) noexcept;
    std::vector<float> acc_; ///< zero between calls
    std::vector<Span> spans_;
    std::vector<std::uint64_t> touched_; ///< one bit per accumulation cell, set where a sweep wrote; zero between calls
    std::size_t touchedWords_ = 0;       ///< words of touched_ per row
    IntRect bounds_;                     ///< the last accumulation's bounds
    std::vector<std::uint8_t> rowStart_; ///< tiles: the coverage byte at each tile column's start, per row of a band
    std::vector<std::uint8_t> band_;     ///< tiles: a band's pixels, written for the columns a cell lies in alone
    std::vector<std::uint64_t> rowTouched_; ///< tiles: per row of a band, a bit per column a cell lies in
    std::vector<std::uint8_t> columnMixed_; ///< tiles: per column of a band, whether an edge touched it or its rows differ
    std::vector<std::uint8_t> columnValue_; ///< tiles: per column of a band, the uniform coverage
};

} // namespace keel::ui
