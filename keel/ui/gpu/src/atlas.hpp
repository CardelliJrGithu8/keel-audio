#pragma once

#include <keel/ui/paint/display_list.hpp>
#include <keel/ui/paint/geometry.hpp>

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

// Texture atlases shared by the backends (docs/UI_DESIGN.md §4): a shelf packer, an 8-bit
// coverage atlas (paths, strokes, glyphs) and an RGBA image atlas. CPU pages are the source of
// truth; a backend uploads the dirty region each frame. Threads: Control (UI thread).

namespace keel::ui::gpu::detail {

/// Packs rectangles into horizontal shelves; simple, fast, and good enough for UI-sized shapes.
class ShelfPacker {
public:
    ShelfPacker() = default;
    ShelfPacker(std::uint32_t width, std::uint32_t height, std::uint32_t top = 0) { reset(width, height, top); }

    /// Packs into the rows [top, top + height) of a page `width` wide.
    void reset(std::uint32_t width, std::uint32_t height, std::uint32_t top = 0);
    /// Allocates a width x height rectangle; returns false when it does not fit.
    [[nodiscard]] bool allocate(std::uint32_t width, std::uint32_t height, std::uint32_t& x, std::uint32_t& y);
    [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
    [[nodiscard]] std::uint32_t height() const noexcept { return height_; }
    /// Fraction of the region's height committed to shelves.
    [[nodiscard]] float usage() const noexcept {
        return height_ == 0 ? 0.0f : static_cast<float>(nextShelfY_ - top_) / static_cast<float>(height_);
    }

private:
    struct Shelf {
        std::uint32_t y = 0;
        std::uint32_t height = 0;
        std::uint32_t nextX = 0;
    };
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    std::uint32_t top_ = 0;
    std::uint32_t nextShelfY_ = 0;
    std::vector<Shelf> shelves_;
};

/// The coverage atlas side for a target: the smallest doubling of `minimum` (at most `maximum`)
/// whose transient half, side² / 2, holds the target's pixels, so a single full-target mask fits
/// and the persistent half is as large again for the cache. 1080p keeps 2 048, 1440p and 4K take
/// 4 096, a 5K target 8 192 when the maximum allows.
[[nodiscard]] std::uint32_t coverageAtlasSizeFor(std::uint32_t targetWidth, std::uint32_t targetHeight, std::uint32_t minimum,
                                                 std::uint32_t maximum) noexcept;

struct AtlasEntry {
    IntRect rect;               ///< pixels within the page
    std::int32_t offsetX = 0;   ///< placement offset the caller stored with the entry
    std::int32_t offsetY = 0;
    std::uint64_t lastUsedFrame = 0;
};

/// 8-bit coverage page. The upper half holds masks keyed by content hash across frames; when it
/// is full it is reset and masks re-rasterise on demand. The lower half is transient: reused
/// every frame for large masks that would churn the cache.
class CoverageAtlas {
public:
    explicit CoverageAtlas(std::uint32_t size);

    [[nodiscard]] std::uint32_t size() const noexcept { return size_; }
    [[nodiscard]] const std::vector<std::uint8_t>& pixels() const noexcept { return pixels_; }

    void beginFrame() noexcept;
    /// Re-creates the page at `size`: a persistent reset (entries and generation move on) with
    /// every pixel dirty. The renderer grows the atlas with its target (docs/UI_DESIGN.md §4).
    void resize(std::uint32_t size);
    /// Whether insert() may reset the persistent region to make room; refused, a mask that does
    /// not fit is not stored (the frame builder refuses resets while it rebuilds a frame).
    void setResetAllowed(bool allowed) noexcept { resetAllowed_ = allowed; }
    [[nodiscard]] bool find(std::uint64_t key, std::uint64_t frame, AtlasEntry& out) noexcept;
    /// Stores a width x height mask under `key`; `reset` reports that the persistent region was
    /// reset to make room. False when the mask cannot fit even then.
    [[nodiscard]] bool insert(std::uint64_t key, std::uint32_t width, std::uint32_t height, const std::uint8_t* coverage,
                              std::int32_t offsetX, std::int32_t offsetY, std::uint64_t frame, bool& reset,
                              AtlasEntry& out);
    /// Stores a mask for this frame only; falls back to the persistent region when the transient
    /// one is full.
    [[nodiscard]] bool insertTransient(std::uint32_t width, std::uint32_t height, const std::uint8_t* coverage,
                                       std::int32_t offsetX, std::int32_t offsetY, std::uint64_t frame, bool& reset,
                                       AtlasEntry& out);
    /// Region written since the last call; empty when nothing changed.
    [[nodiscard]] IntRect takeDirty() noexcept {
        const IntRect d = dirty_;
        dirty_ = {};
        return d;
    }
    [[nodiscard]] std::uint64_t generation() const noexcept { return generation_; }
    [[nodiscard]] std::size_t entryCount() const noexcept { return entries_.size(); }
    [[nodiscard]] float usage() const noexcept { return persistent_.usage(); }
    /// Transient masks this frame that did not fit the transient half and took persistent space.
    [[nodiscard]] std::uint32_t spills() const noexcept { return spills_; }

private:
    void clearPersistent();
    void write(std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height, const std::uint8_t* coverage);
    std::uint32_t size_;
    ShelfPacker persistent_;
    ShelfPacker transient_;
    std::vector<std::uint8_t> pixels_;
    std::unordered_map<std::uint64_t, AtlasEntry> entries_;
    IntRect dirty_;
    std::uint64_t generation_ = 0; ///< incremented on every persistent reset
    bool resetAllowed_ = true;
    std::uint32_t spills_ = 0;
};

/// RGBA8 premultiplied page holding images by id, each with a replicated 1-pixel border so that
/// bilinear sampling never bleeds neighbours. A renderer's own images take ids of the page's own,
/// below kStoreImageBit (add); an image store's keep the store's id (place). The space an image
/// leaves is reclaimed: when one does not fit and something has been removed since the page was last
/// packed, every image is packed again, tallest first, and moved only if all of them and the new one
/// fit. A page that empties starts over at once.
class ImageAtlas {
public:
    explicit ImageAtlas(std::uint32_t size);

    [[nodiscard]] std::uint32_t size() const noexcept { return packer_.width(); }
    [[nodiscard]] const std::vector<std::uint8_t>& pixels() const noexcept { return pixels_; }
    /// Adds an image (straight-alpha RGBA rows, `stride` bytes apart) under a new id of the page's
    /// own; 0 when it does not fit.
    [[nodiscard]] std::uint32_t add(std::uint32_t width, std::uint32_t height, const std::uint8_t* rgba,
                                    std::size_t stride);
    /// Adds an image under `id`, which the page must not hold yet; false when it does not fit, and
    /// then nothing has changed.
    [[nodiscard]] bool place(std::uint32_t id, std::uint32_t width, std::uint32_t height, const std::uint8_t* rgba,
                             std::size_t stride);
    /// Replaces the pixels of an image of the same size.
    [[nodiscard]] bool update(std::uint32_t id, std::uint32_t width, std::uint32_t height, const std::uint8_t* rgba,
                              std::size_t stride);
    void remove(std::uint32_t id);
    [[nodiscard]] const IntRect* find(std::uint32_t id) const noexcept;
    [[nodiscard]] std::size_t count() const noexcept { return entries_.size(); }
    /// Moves on every remove: space may have come free since a value read earlier.
    [[nodiscard]] std::uint64_t freed() const noexcept { return freed_; }
    /// Times the page was packed again to reuse space that images had left.
    [[nodiscard]] std::uint32_t repacks() const noexcept { return repacks_; }
    [[nodiscard]] IntRect takeDirty() noexcept {
        const IntRect d = dirty_;
        dirty_ = {};
        return d;
    }

private:
    /// A place for a width x height image, packing the page again when that finds one.
    [[nodiscard]] bool allocate(std::uint32_t id, std::uint32_t width, std::uint32_t height, IntRect& out);
    [[nodiscard]] bool repack(std::uint32_t id, std::uint32_t width, std::uint32_t height, IntRect& out);
    void write(const IntRect& rect, const std::uint8_t* rgba, std::size_t stride);
    ShelfPacker packer_;
    std::vector<std::uint8_t> pixels_;
    std::unordered_map<std::uint32_t, IntRect> entries_;
    std::uint32_t nextId_ = 1;
    std::uint64_t freed_ = 0;
    std::uint32_t repacks_ = 0;
    bool reclaimable_ = false; ///< an image was removed since the page was last packed
    IntRect dirty_;
};

} // namespace keel::ui::gpu::detail
