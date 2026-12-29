#pragma once

#include <keel/base/result.hpp>
#include <keel/image/image.hpp>
#include <keel/ui/paint/display_list.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

// Pictures an editor computes on the CPU - a spectrogram, a waveform bitmap - drawn with
// Painter::drawImage (docs/UI_DESIGN.md §4, "Images an editor computes"). The store keeps a copy of
// every image it is given, under an id nothing else in the process will ever carry. A display list
// names the store its ids belong to (DisplayList::setImageStore; Scene::paint names the scene's own),
// and every renderer brings its image atlas up to date from the copies at the start of
// Renderer::render: it places an image the first time it sees it, writes it again when its
// generation has moved, and frees its space once it has been released. So an id is good for as long
// as the store holds it, whichever renderer draws it: a window closed and opened again draws with a
// new renderer, which uploads from the copies, and so does an offscreen shot of the same scene,
// without the product doing anything or knowing which renderer it is.
//
// MEMORY. The copy is kept for as long as the image is: width x height x 4 bytes, because a renderer
// made later has nothing else to upload from. Every renderer that has drawn the store also holds a
// premultiplied copy in its atlas page, with a one-pixel border. A 256 x 96 picture is 96 KB here and
// 97 KB in each atlas. Release what is no longer drawn.
//
// WHEN THERE IS NO ROOM. create() and update() refuse, at once, what no editor window's renderer
// could ever hold: an image with a side above kMaxSide. What fits on its own can still find a
// renderer's atlas full of other images; that renderer then draws the image as nothing - never as
// other pixels - and says so through status(), which answers Capacity until a renderer places it
// (it tries again when the image changes or when its atlas frees space). The change is reported like
// an update, so whatever draws the image is repainted and can draw something else in its place.
//
// Threads: Control (UI thread). The store, the lists that name it and the renderers that draw them
// belong to one thread.

namespace keel::ui {

class ImageStore {
public:
    /// The largest side an image may have: the default image atlas (2 048,
    /// gpu::RendererOptions::imageAtlasSize) less the one-pixel border kept around every image. An
    /// editor's window renders with the default, so anything larger could never be drawn there.
    static constexpr std::uint32_t kMaxSide = 2046;

    ImageStore();
    ImageStore(const ImageStore&) = delete;
    ImageStore& operator=(const ImageStore&) = delete;

    // ---- what an editor calls ------------------------------------------------------------------
    /// Keeps `pixels` - image::PixelFormat::Rgba8, straight alpha, rows top-down, which is how
    /// keel::image holds a bitmap - and returns the id Painter::drawImage draws it by. An lvalue is
    /// copied and an rvalue taken. InvalidArgument for an empty image or another format; Capacity for
    /// a side above kMaxSide, or once the process has handed out 2^31 image ids.
    [[nodiscard]] base::Result<ImageId> create(image::Image pixels);
    /// Replaces the pixels of `id`, which stays the id: the copy's storage is reused when the size is
    /// unchanged, so an editor that refills one bitmap allocates nothing here. The size may change.
    /// Every renderer writes the new pixels before it next draws, and what drew the image in the last
    /// paint is repainted. The errors of create(), and InvalidArgument for an id this store does not
    /// hold; on any error the old pixels stay.
    [[nodiscard]] base::Status update(ImageId id, const image::Image& pixels);
    /// Forgets `id`: from the next render on it draws nothing, and every renderer that held it frees
    /// its space. What drew it in the last paint is repainted. An id the store does not hold is
    /// ignored.
    void release(ImageId id);

    [[nodiscard]] bool contains(ImageId id) const noexcept { return find(id) != nullptr; }
    /// The kept copy, or null.
    [[nodiscard]] const image::Image* pixels(ImageId id) const noexcept;
    /// Whether `id` draws: ok until a renderer finds no room for it, then Capacity until one places
    /// it; the answer is the last renderer's that tried. InvalidArgument for an id this store does not
    /// hold.
    [[nodiscard]] base::Status status(ImageId id) const noexcept;
    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
    /// The bytes of pixels the store keeps.
    [[nodiscard]] std::size_t bytes() const noexcept;

    // ---- what renderers and the owning scene read -----------------------------------------------
    struct Entry {
        ImageId id = kNoImage;
        image::Image pixels;          ///< Rgba8, straight alpha
        std::uint64_t generation = 1; ///< moves every time the pixels are replaced
        bool refused = false;         ///< the last renderer that tried to place it had no room
    };
    /// Unique in the process and never reused: what a renderer knows this store by.
    [[nodiscard]] std::uint64_t serial() const noexcept { return serial_; }
    /// Moves on every create, update and release: a renderer that has seen this version has nothing
    /// to bring up to date.
    [[nodiscard]] std::uint64_t version() const noexcept { return version_; }
    /// Every image, in ascending id order.
    [[nodiscard]] std::span<const Entry> entries() const noexcept { return entries_; }
    /// A renderer's report: it has placed `id`, or found no room for it. A change either way is
    /// passed to the change handler, as an update is.
    void reportPlacement(ImageId id, bool placed);
    /// Called with the id after every update, release and change of placement: the scene that owns
    /// the store installs it to repaint where the image was drawn. Nothing else should.
    void setChangeHandler(std::function<void(ImageId)> handler) { changed_ = std::move(handler); }

private:
    [[nodiscard]] Entry* find(ImageId id) noexcept;
    [[nodiscard]] const Entry* find(ImageId id) const noexcept;
    void changed(ImageId id) const;

    std::vector<Entry> entries_; ///< ascending ids: ids only grow, so create() appends
    std::function<void(ImageId)> changed_;
    std::uint64_t serial_;
    std::uint64_t version_ = 0;
};

} // namespace keel::ui
