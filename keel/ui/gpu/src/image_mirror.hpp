#pragma once

#include "atlas.hpp"

#include <keel/ui/paint/image_store.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

// A renderer's copy of the image stores it has drawn (keel/ui/paint/image_store.hpp,
// docs/UI_DESIGN.md §4): which of each store's images its atlas holds, at which generation, and which
// it found no room for. sync() is the one place a renderer brings its atlas up to date with a store,
// and FrameBuilder::build calls it before anything else, so no backend and no caller of
// Renderer::render - a window, a test, an editor-shot tool - can draw a list without it.
// Threads: Control (UI thread).

namespace keel::ui::gpu::detail {

class ImageMirror {
public:
    struct Synced {
        std::uint32_t uploads = 0;  ///< images written into the atlas: placed, or rewritten in place
        std::uint32_t refusals = 0; ///< images the atlas had no room for
    };
    /// Brings `atlas` up to date with `store` - null for a list that names none - and makes it the
    /// store presence() answers for until the next sync: images the atlas has not seen are placed,
    /// images whose generation moved are written again, released ones are removed. An image refused
    /// before is tried again when it changes or when the atlas has freed space since. Stores that
    /// have been destroyed since the last sync take their images out of the atlas first.
    Synced sync(const std::shared_ptr<ImageStore>& store, ImageAtlas& atlas);

    enum class Presence : std::uint8_t {
        Absent,  ///< not an image of the store the last sync was given
        Held,    ///< in the atlas, at the store's current generation
        Refused, ///< the store's, but the atlas had no room for it
    };
    [[nodiscard]] Presence presence(ImageId id) const noexcept;
    /// Stores this renderer is keeping images for.
    [[nodiscard]] std::size_t storeCount() const noexcept { return mirrors_.size(); }

private:
    struct Held {
        ImageId id = kNoImage;
        std::uint64_t generation = 0;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        bool placed = false;
    };
    struct Mirror {
        std::uint64_t serial = 0;
        std::weak_ptr<ImageStore> store;
        std::uint64_t version = 0;
        bool seen = false;       ///< version means something
        std::uint64_t freed = 0; ///< ImageAtlas::freed() when this mirror last synced
        std::size_t refused = 0;
        std::vector<Held> images; ///< ascending ids, as the store keeps them
    };
    [[nodiscard]] const Held* lookup(ImageId id) const noexcept;

    std::vector<Mirror> mirrors_;
    std::size_t current_ = 0; ///< index into mirrors_, or mirrors_.size() for none
    std::vector<Held> next_;  ///< scratch for a sync, kept for its capacity
};

} // namespace keel::ui::gpu::detail
