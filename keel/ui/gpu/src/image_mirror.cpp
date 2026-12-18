#include "image_mirror.hpp"

#include <algorithm>
#include <span>

namespace keel::ui::gpu::detail {

namespace {

const ImageStore::Entry* entryOf(std::span<const ImageStore::Entry> entries, ImageId id) noexcept {
    const auto it = std::lower_bound(entries.begin(), entries.end(), id,
                                     [](const ImageStore::Entry& e, ImageId wanted) { return e.id < wanted; });
    return it != entries.end() && it->id == id ? &*it : nullptr;
}

} // namespace

ImageMirror::Synced ImageMirror::sync(const std::shared_ptr<ImageStore>& store, ImageAtlas& atlas) {
    Synced synced;
    // A store that has gone - its scene closed while this renderer lives on - takes its images out
    // of the atlas, so the space is there for whatever is drawn next.
    for (std::size_t i = mirrors_.size(); i-- > 0;) {
        if (mirrors_[i].store.expired()) {
            for (const Held& h : mirrors_[i].images) {
                if (h.placed) {
                    atlas.remove(h.id);
                }
            }
            mirrors_.erase(mirrors_.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
    current_ = mirrors_.size();
    if (store == nullptr) {
        return synced;
    }
    std::size_t index = 0;
    while (index < mirrors_.size() && mirrors_[index].serial != store->serial()) {
        ++index;
    }
    if (index == mirrors_.size()) {
        // First sight of this store, from a renderer made after the images were: every one of them
        // is uploaded below from the store's copies.
        Mirror fresh;
        fresh.serial = store->serial();
        fresh.store = store;
        mirrors_.push_back(std::move(fresh));
    }
    current_ = index;
    Mirror& m = mirrors_[index];
    // The common frame: nothing in the store changed, and nothing it was refused can fit now.
    if (m.seen && m.version == store->version() && (m.refused == 0 || m.freed == atlas.freed())) {
        return synced;
    }

    const std::span<const ImageStore::Entry> entries = store->entries();
    // Space first. Released images, and images whose size changed, leave the atlas before anything is
    // placed, so a release and a create in the same update find the room the release left.
    for (Held& h : m.images) {
        const ImageStore::Entry* e = entryOf(entries, h.id);
        const bool resized = e != nullptr && (e->pixels.width() != h.width || e->pixels.height() != h.height);
        if (h.placed && (e == nullptr || resized)) {
            atlas.remove(h.id);
            h.placed = false;
            h.generation = 0; // none of it is in the atlas now: whatever the store holds is written
        }
    }
    // Then every image the store holds, in its order. One refused before is tried again only when it
    // changed or the atlas has freed space since: a full atlas does not pack itself again every frame.
    const bool roomMayHaveGrown = m.freed != atlas.freed();
    next_.clear();
    std::size_t j = 0;
    for (const ImageStore::Entry& e : entries) {
        while (j < m.images.size() && m.images[j].id < e.id) {
            ++j;
        }
        const Held* was = j < m.images.size() && m.images[j].id == e.id ? &m.images[j] : nullptr;
        Held now;
        now.id = e.id;
        now.generation = e.generation;
        now.width = e.pixels.width();
        now.height = e.pixels.height();
        const std::uint8_t* rgba = e.pixels.pixels().data();
        bool tried = true;
        if (was != nullptr && was->placed && was->generation == e.generation) {
            now.placed = true; // unchanged
            tried = false;
        } else if (was != nullptr && was->placed) {
            // New pixels at the old size (a new size left the atlas above): written in place.
            now.placed = atlas.update(e.id, now.width, now.height, rgba, e.pixels.stride()) ||
                         atlas.place(e.id, now.width, now.height, rgba, e.pixels.stride());
        } else if (was != nullptr && was->generation == e.generation && !roomMayHaveGrown) {
            now.placed = false; // refused, unchanged, and nothing has left the atlas since
            tried = false;
        } else {
            now.placed = atlas.place(e.id, now.width, now.height, rgba, e.pixels.stride());
        }
        if (tried && now.placed) {
            ++synced.uploads;
        }
        if (!now.placed) {
            ++synced.refusals;
        }
        if (tried) {
            store->reportPlacement(e.id, now.placed);
        }
        next_.push_back(now);
    }
    std::swap(m.images, next_);
    m.refused = synced.refusals;
    m.version = store->version();
    m.seen = true;
    m.freed = atlas.freed();
    return synced;
}

const ImageMirror::Held* ImageMirror::lookup(ImageId id) const noexcept {
    if (current_ >= mirrors_.size()) {
        return nullptr;
    }
    const std::vector<Held>& images = mirrors_[current_].images;
    const auto it = std::lower_bound(images.begin(), images.end(), id, [](const Held& h, ImageId wanted) { return h.id < wanted; });
    return it != images.end() && it->id == id ? &*it : nullptr;
}

ImageMirror::Presence ImageMirror::presence(ImageId id) const noexcept {
    const Held* held = lookup(id);
    if (held == nullptr) {
        return Presence::Absent;
    }
    return held->placed ? Presence::Held : Presence::Refused;
}

} // namespace keel::ui::gpu::detail
