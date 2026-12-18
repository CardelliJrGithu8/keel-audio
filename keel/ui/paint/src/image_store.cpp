#include <keel/ui/paint/image_store.hpp>

#include <algorithm>
#include <atomic>

namespace keel::ui {

namespace {

// Ids and serials are drawn from the whole process, not from each store, so an id carried to the
// wrong scene names nothing there instead of that scene's image of the same number. Atomic because
// two editors can live on two threads, each on its own.
std::atomic<std::uint64_t> gNextImage{1};
std::atomic<std::uint64_t> gNextStore{1};

base::Status checkPixels(const image::Image& pixels) noexcept {
    if (pixels.empty() || pixels.format() != image::PixelFormat::Rgba8) {
        return base::baseError(base::BaseError::InvalidArgument, "an editor's image must be non-empty Rgba8");
    }
    if (pixels.width() > ImageStore::kMaxSide || pixels.height() > ImageStore::kMaxSide) {
        return base::baseError(base::BaseError::Capacity, "an image side above ImageStore::kMaxSide fits no editor's image atlas");
    }
    return {};
}

} // namespace

ImageStore::ImageStore() : serial_(gNextStore.fetch_add(1, std::memory_order_relaxed)) {}

base::Result<ImageId> ImageStore::create(image::Image pixels) {
    KEEL_TRY(checkPixels(pixels));
    const std::uint64_t next = gNextImage.fetch_add(1, std::memory_order_relaxed);
    if (next >= kStoreImageBit) {
        return base::baseError(base::BaseError::Capacity, "the process has used every image id");
    }
    Entry entry;
    entry.id = static_cast<ImageId>(next) | kStoreImageBit;
    entry.pixels = std::move(pixels);
    const ImageId id = entry.id;
    entries_.push_back(std::move(entry));
    ++version_;
    return id;
}

base::Status ImageStore::update(ImageId id, const image::Image& pixels) {
    Entry* entry = find(id);
    if (entry == nullptr) {
        return base::baseError(base::BaseError::InvalidArgument, "no such image in this store");
    }
    KEEL_TRY(checkPixels(pixels));
    // Copy assignment keeps the vector's storage when it is large enough: a bitmap refilled at the
    // same size costs a copy and no allocation.
    entry->pixels = pixels;
    ++entry->generation;
    ++version_;
    changed(id);
    return {};
}

void ImageStore::release(ImageId id) {
    const auto it = std::lower_bound(entries_.begin(), entries_.end(), id,
                                     [](const Entry& e, ImageId wanted) { return e.id < wanted; });
    if (it == entries_.end() || it->id != id) {
        return;
    }
    entries_.erase(it);
    ++version_;
    changed(id);
}

const image::Image* ImageStore::pixels(ImageId id) const noexcept {
    const Entry* entry = find(id);
    return entry != nullptr ? &entry->pixels : nullptr;
}

base::Status ImageStore::status(ImageId id) const noexcept {
    const Entry* entry = find(id);
    if (entry == nullptr) {
        return base::baseError(base::BaseError::InvalidArgument, "no such image in this store");
    }
    if (entry->refused) {
        return base::baseError(base::BaseError::Capacity, "the image atlas of the renderer that last drew this image had no room for it");
    }
    return {};
}

std::size_t ImageStore::bytes() const noexcept {
    std::size_t total = 0;
    for (const Entry& e : entries_) {
        total += e.pixels.sizeBytes();
    }
    return total;
}

void ImageStore::reportPlacement(ImageId id, bool placed) {
    Entry* entry = find(id);
    if (entry == nullptr || entry->refused == !placed) {
        return;
    }
    entry->refused = !placed;
    changed(id);
}

ImageStore::Entry* ImageStore::find(ImageId id) noexcept {
    return const_cast<Entry*>(static_cast<const ImageStore&>(*this).find(id));
}

const ImageStore::Entry* ImageStore::find(ImageId id) const noexcept {
    const auto it = std::lower_bound(entries_.begin(), entries_.end(), id,
                                     [](const Entry& e, ImageId wanted) { return e.id < wanted; });
    return it != entries_.end() && it->id == id ? &*it : nullptr;
}

void ImageStore::changed(ImageId id) const {
    if (changed_) {
        changed_(id);
    }
}

} // namespace keel::ui
