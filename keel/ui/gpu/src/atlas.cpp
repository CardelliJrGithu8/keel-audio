#include "atlas.hpp"

#include <algorithm>
#include <cstring>

namespace keel::ui::gpu::detail {

// ---- ShelfPacker -----------------------------------------------------------------------------

void ShelfPacker::reset(std::uint32_t width, std::uint32_t height, std::uint32_t top) {
    width_ = width;
    height_ = height;
    top_ = top;
    nextShelfY_ = top;
    shelves_.clear();
}

bool ShelfPacker::allocate(std::uint32_t width, std::uint32_t height, std::uint32_t& x, std::uint32_t& y) {
    if (width == 0 || height == 0 || width > width_ || height > height_) {
        return false;
    }
    // Best fit: the shelf whose height wastes the least.
    Shelf* best = nullptr;
    for (Shelf& shelf : shelves_) {
        if (shelf.height >= height && shelf.nextX + width <= width_ && (best == nullptr || shelf.height < best->height)) {
            best = &shelf;
        }
    }
    if (best != nullptr && best->height <= height + height / 2 + 2) {
        x = best->nextX;
        y = best->y;
        best->nextX += width;
        return true;
    }
    // Open a new shelf, rounding heights to reduce fragmentation.
    const std::uint32_t shelfHeight = height <= 8 ? height : (height + 7) & ~7u;
    if (nextShelfY_ + shelfHeight <= top_ + height_) {
        shelves_.push_back(Shelf{nextShelfY_, shelfHeight, width});
        x = 0;
        y = nextShelfY_;
        nextShelfY_ += shelfHeight;
        return true;
    }
    if (best != nullptr) {
        x = best->nextX;
        y = best->y;
        best->nextX += width;
        return true;
    }
    return false;
}

// ---- CoverageAtlas ---------------------------------------------------------------------------

CoverageAtlas::CoverageAtlas(std::uint32_t size)
    : size_(size), persistent_(size, size / 2, 0), transient_(size, size - size / 2, size / 2) {
    pixels_.assign(static_cast<std::size_t>(size) * size, 0);
}

void CoverageAtlas::beginFrame() noexcept {
    transient_.reset(size_, size_ - size_ / 2, size_ / 2);
    spills_ = 0;
}

void CoverageAtlas::resize(std::uint32_t size) {
    size_ = size;
    pixels_.assign(static_cast<std::size_t>(size) * size, 0);
    persistent_.reset(size, size / 2, 0);
    transient_.reset(size, size - size / 2, size / 2);
    entries_.clear();
    ++generation_;
    dirty_ = IntRect{0, 0, static_cast<std::int32_t>(size), static_cast<std::int32_t>(size)};
}

std::uint32_t coverageAtlasSizeFor(std::uint32_t targetWidth, std::uint32_t targetHeight, std::uint32_t minimum,
                                   std::uint32_t maximum) noexcept {
    const std::uint64_t pixels = static_cast<std::uint64_t>(targetWidth) * targetHeight;
    std::uint32_t side = std::max<std::uint32_t>(minimum, 256u);
    while (side < maximum && static_cast<std::uint64_t>(side) * side / 2u < pixels) {
        side = std::min(side * 2u, maximum);
    }
    return std::min(side, maximum);
}

bool CoverageAtlas::find(std::uint64_t key, std::uint64_t frame, AtlasEntry& out) noexcept {
    const auto it = entries_.find(key);
    if (it == entries_.end()) {
        return false;
    }
    it->second.lastUsedFrame = frame;
    out = it->second;
    return true;
}

void CoverageAtlas::clearPersistent() {
    persistent_.reset(size_, size_ / 2, 0);
    entries_.clear();
    ++generation_;
}

void CoverageAtlas::write(std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height,
                          const std::uint8_t* coverage) {
    for (std::uint32_t row = 0; row < height; ++row) {
        std::memcpy(pixels_.data() + static_cast<std::size_t>(y + row) * size_ + x,
                    coverage + static_cast<std::size_t>(row) * width, width);
    }
    dirty_ = dirty_.unionWith(IntRect{static_cast<std::int32_t>(x), static_cast<std::int32_t>(y),
                                      static_cast<std::int32_t>(width), static_cast<std::int32_t>(height)});
}

bool CoverageAtlas::insert(std::uint64_t key, std::uint32_t width, std::uint32_t height, const std::uint8_t* coverage,
                           std::int32_t offsetX, std::int32_t offsetY, std::uint64_t frame, bool& reset,
                           AtlasEntry& out) {
    reset = false;
    if (width + 2 > size_ || height + 2 > size_ / 2) {
        return false; // can never fit: do not throw the cache away for it
    }
    // One pixel of padding between masks; the shader never reads outside a mask, so the padding
    // is never cleared.
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    if (!persistent_.allocate(width + 2, height + 2, x, y)) {
        if (!resetAllowed_) {
            return false;
        }
        clearPersistent();
        reset = true;
        if (!persistent_.allocate(width + 2, height + 2, x, y)) {
            return false;
        }
    }
    write(x + 1, y + 1, width, height, coverage);
    AtlasEntry entry;
    entry.rect = IntRect{static_cast<std::int32_t>(x + 1), static_cast<std::int32_t>(y + 1), static_cast<std::int32_t>(width),
                         static_cast<std::int32_t>(height)};
    entry.offsetX = offsetX;
    entry.offsetY = offsetY;
    entry.lastUsedFrame = frame;
    entries_.insert_or_assign(key, entry);
    out = entry;
    return true;
}

bool CoverageAtlas::insertTransient(std::uint32_t width, std::uint32_t height, const std::uint8_t* coverage,
                                    std::int32_t offsetX, std::int32_t offsetY, std::uint64_t frame, bool& reset,
                                    AtlasEntry& out) {
    reset = false;
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    if (transient_.allocate(width + 2, height + 2, x, y)) {
        write(x + 1, y + 1, width, height, coverage);
        out.rect = IntRect{static_cast<std::int32_t>(x + 1), static_cast<std::int32_t>(y + 1), static_cast<std::int32_t>(width),
                           static_cast<std::int32_t>(height)};
        out.offsetX = offsetX;
        out.offsetY = offsetY;
        out.lastUsedFrame = frame;
        return true;
    }
    // Fall back to the persistent region under a key nothing will look up again; the renderer
    // reads the count and grows the atlas for the next frame.
    ++spills_;
    const std::uint64_t key = 0x7a11u ^ (frame << 20) ^ (static_cast<std::uint64_t>(x) << 8) ^ static_cast<std::uint64_t>(entries_.size());
    return insert(key, width, height, coverage, offsetX, offsetY, frame, reset, out);
}

// ---- ImageAtlas ------------------------------------------------------------------------------

ImageAtlas::ImageAtlas(std::uint32_t size) : packer_(size, size) {
    pixels_.assign(static_cast<std::size_t>(size) * size * 4, 0);
}

void ImageAtlas::write(const IntRect& rect, const std::uint8_t* rgba, std::size_t stride) {
    const std::size_t page = packer_.width();
    // Rows -1 .. height and columns -1 .. width: the border replicates the nearest edge pixel.
    for (std::int32_t row = -1; row <= rect.height; ++row) {
        const std::int32_t srcRow = std::clamp(row, 0, rect.height - 1);
        const std::uint8_t* src = rgba + static_cast<std::size_t>(srcRow) * stride;
        std::uint8_t* dst = pixels_.data() +
                            (static_cast<std::size_t>(rect.y + row) * page + static_cast<std::size_t>(rect.x - 1)) * 4;
        for (std::int32_t col = -1; col <= rect.width; ++col) {
            const std::int32_t srcCol = std::clamp(col, 0, rect.width - 1);
            const std::uint8_t* s = src + static_cast<std::size_t>(srcCol) * 4;
            std::uint8_t* d = dst + static_cast<std::size_t>(col + 1) * 4;
            const std::uint32_t a = s[3];
            d[0] = static_cast<std::uint8_t>((s[0] * a + 127) / 255);
            d[1] = static_cast<std::uint8_t>((s[1] * a + 127) / 255);
            d[2] = static_cast<std::uint8_t>((s[2] * a + 127) / 255);
            d[3] = static_cast<std::uint8_t>(a);
        }
    }
    dirty_ = dirty_.unionWith(rect.outsetBy(1));
}

bool ImageAtlas::allocate(std::uint32_t id, std::uint32_t width, std::uint32_t height, IntRect& out) {
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    if (packer_.allocate(width + 2, height + 2, x, y)) {
        out = IntRect{static_cast<std::int32_t>(x + 1), static_cast<std::int32_t>(y + 1), static_cast<std::int32_t>(width),
                      static_cast<std::int32_t>(height)};
        return true;
    }
    return reclaimable_ && repack(id, width, height, out);
}

bool ImageAtlas::repack(std::uint32_t id, std::uint32_t width, std::uint32_t height, IntRect& out) {
    // Every image the page holds and the new one, tallest first - the order a shelf packer wastes
    // least in - into an empty packing. The order is total (height, width, id), so the same images
    // always land in the same places whatever order the map hands them out in.
    struct Item {
        std::uint32_t id = 0;
        IntRect from; ///< where it is now; for the new image only its size means anything
        IntRect to;
        bool arriving = false;
    };
    std::vector<Item> items;
    items.reserve(entries_.size() + 1);
    for (const auto& [key, rect] : entries_) {
        items.push_back(Item{key, rect, {}, false});
    }
    items.push_back(Item{id, IntRect{0, 0, static_cast<std::int32_t>(width), static_cast<std::int32_t>(height)}, {}, true});
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        if (a.from.height != b.from.height) {
            return a.from.height > b.from.height;
        }
        if (a.from.width != b.from.width) {
            return a.from.width > b.from.width;
        }
        return a.id < b.id;
    });
    ShelfPacker packer(packer_.width(), packer_.height());
    for (Item& item : items) {
        std::uint32_t x = 0;
        std::uint32_t y = 0;
        if (!packer.allocate(static_cast<std::uint32_t>(item.from.width) + 2, static_cast<std::uint32_t>(item.from.height) + 2, x, y)) {
            return false; // nothing has moved
        }
        item.to = IntRect{static_cast<std::int32_t>(x + 1), static_cast<std::int32_t>(y + 1), item.from.width, item.from.height};
    }
    // Everything fits: move the blocks, each with its border. An old place can overlap a new one, so
    // every block is copied out before any is written back.
    const std::size_t page = packer_.width();
    const auto blockBytes = [](const IntRect& r) {
        return static_cast<std::size_t>(r.width + 2) * static_cast<std::size_t>(r.height + 2) * 4;
    };
    std::size_t total = 0;
    for (const Item& item : items) {
        total += item.arriving ? 0 : blockBytes(item.from);
    }
    std::vector<std::uint8_t> moving(total);
    std::size_t offset = 0;
    for (const Item& item : items) {
        if (item.arriving) {
            continue;
        }
        const std::size_t rowBytes = static_cast<std::size_t>(item.from.width + 2) * 4;
        for (std::int32_t row = 0; row < item.from.height + 2; ++row) {
            const std::uint8_t* src = pixels_.data() + (static_cast<std::size_t>(item.from.y - 1 + row) * page +
                                                        static_cast<std::size_t>(item.from.x - 1)) * 4;
            std::memcpy(moving.data() + offset + static_cast<std::size_t>(row) * rowBytes, src, rowBytes);
        }
        offset += blockBytes(item.from);
    }
    offset = 0;
    for (const Item& item : items) {
        if (item.arriving) {
            out = item.to;
        } else {
            const std::size_t rowBytes = static_cast<std::size_t>(item.to.width + 2) * 4;
            for (std::int32_t row = 0; row < item.to.height + 2; ++row) {
                std::uint8_t* dst = pixels_.data() + (static_cast<std::size_t>(item.to.y - 1 + row) * page +
                                                      static_cast<std::size_t>(item.to.x - 1)) * 4;
                std::memcpy(dst, moving.data() + offset + static_cast<std::size_t>(row) * rowBytes, rowBytes);
            }
            offset += blockBytes(item.to);
            entries_[item.id] = item.to;
        }
        dirty_ = dirty_.unionWith(item.to.outsetBy(1));
    }
    packer_ = std::move(packer);
    reclaimable_ = false;
    ++repacks_;
    return true;
}

std::uint32_t ImageAtlas::add(std::uint32_t width, std::uint32_t height, const std::uint8_t* rgba, std::size_t stride) {
    if (width == 0 || height == 0 || nextId_ >= kStoreImageBit) {
        return 0;
    }
    IntRect rect;
    if (!allocate(nextId_, width, height, rect)) {
        return 0;
    }
    write(rect, rgba, stride);
    const std::uint32_t id = nextId_++;
    entries_.emplace(id, rect);
    return id;
}

bool ImageAtlas::place(std::uint32_t id, std::uint32_t width, std::uint32_t height, const std::uint8_t* rgba, std::size_t stride) {
    if (width == 0 || height == 0 || entries_.contains(id)) {
        return false;
    }
    IntRect rect;
    if (!allocate(id, width, height, rect)) {
        return false;
    }
    write(rect, rgba, stride);
    entries_.emplace(id, rect);
    return true;
}

bool ImageAtlas::update(std::uint32_t id, std::uint32_t width, std::uint32_t height, const std::uint8_t* rgba,
                        std::size_t stride) {
    const auto it = entries_.find(id);
    if (it == entries_.end() || it->second.width != static_cast<std::int32_t>(width) ||
        it->second.height != static_cast<std::int32_t>(height)) {
        return false;
    }
    write(it->second, rgba, stride);
    return true;
}

void ImageAtlas::remove(std::uint32_t id) {
    // The packer keeps the space for now; the next image that does not fit packs the page again.
    if (entries_.erase(id) == 0) {
        return;
    }
    ++freed_;
    reclaimable_ = true;
    if (entries_.empty()) {
        packer_.reset(packer_.width(), packer_.height());
        reclaimable_ = false;
    }
}

const IntRect* ImageAtlas::find(std::uint32_t id) const noexcept {
    const auto it = entries_.find(id);
    return it == entries_.end() ? nullptr : &it->second;
}

} // namespace keel::ui::gpu::detail
