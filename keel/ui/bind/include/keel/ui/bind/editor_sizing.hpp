#pragma once

#include <keel/ui/paint/geometry.hpp>

#include <cstdint>

// How an editor may be resized, and the arithmetic every host of an editor shares (docs/UI_DESIGN.md
// §12, docs/adr/0047-resizable-editors.md). A product states a SizePolicy in its editor; the CLAP and
// VST3 adapters and the standalone shell turn what a host proposes - device pixels at the monitor's
// scale - into the closest size the policy allows, and keep what the person chose as an
// EditorGeometry, which the instance saves with the project. Plain arithmetic: no window, no host, no
// allocation. Threads: any.

namespace keel::ui {

/// What resizing an editor does.
enum class Resizing : std::uint8_t {
    Fixed,  ///< one size, the preferred one: what every editor had before resizing existed
    Reflow, ///< any size within the limits; the layout uses the room it is given
    Zoom,   ///< the preferred layout, magnified as a whole within the zoom range
};

/// How a product's editor may be resized; set with Editor::setSizePolicy in build().
struct SizePolicy {
    Resizing resizing = Resizing::Fixed;
    /// Reflow: the smallest layout, in device-independent pixels, below which a layout of
    /// fixed-size controls starts to overlap.
    ///
    /// **An axis left at zero takes the preferred size, which gives a host exactly ONE legal size.**
    /// That reads like a harmless default and is a cliff: a screen smaller than the preferred size
    /// then has no size this editor will accept, and the host can only refuse it, clip it or scroll
    /// it. Lowering the preferred size instead moves the day it happens rather than removing it, and
    /// it returns the first time the layout grows - which is what the poly synth example did when it
    /// asked for 803 points of height on an 800-point screen.
    ///
    /// Three editors were written against this comment and all three left it at zero, two of them
    /// reading it as a description of a default rather than as a warning (A Moment In Time and High
    /// Wired Nerves, 2026-09-21). Declare the floor by LOOKING at the layout there rather than
    /// choosing a round number: theirs is 640x400 against 752x420 preferred, found by laying the
    /// scene out until the title collided with the preset bar and "Save" disappeared behind
    /// "Browse"; the poly synth's is 640x420 against 796x544.
    Size minimum{};
    /// Reflow: the largest layout; an axis left at zero is limited only by what a window can be.
    Size maximum{};
    /// Reflow: keep the preferred size's proportions.
    bool keepAspectRatio = false;
    /// Zoom: the magnification range, 1 being the preferred size.
    float minimumZoom = 0.5f;
    float maximumZoom = 2.0f;
};

/// A size in device pixels, the unit plug-in hosts negotiate in on Windows.
struct PixelSize {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    friend constexpr bool operator==(const PixelSize&, const PixelSize&) noexcept = default;
};

/// What a person made of an editor's size, in terms that survive a move to a monitor with another
/// scale: the size of its layout and its magnification. Device pixels are layout × zoom × scale.
struct EditorGeometry {
    Size layout;       ///< device-independent pixels
    float zoom = 1.0f; ///< Zoom's magnification; 1 for the other policies
    friend constexpr bool operator==(const EditorGeometry&, const EditorGeometry&) noexcept = default;
};

class EditorSizing {
public:
    /// The longest edge an editor window takes: a Direct3D 11 texture's limit.
    static constexpr std::uint32_t kMaximumPixels = 16384;
    /// What a host's window around an embedded editor may take of a monitor's work area, in
    /// device-independent pixels. Windows' sizable caption frame adds 16 x 39 at 96 dpi, and less in
    /// device-independent pixels at higher scales (13 x 35.5 at 192 dpi, AdjustWindowRectExForDpi on
    /// Windows 11, measured 2026-10-21); the other 41 of the height are for a strip of the host's own
    /// above or below the editor - a preset bar, a device header. No host's own chrome has been
    /// measured, so the strip is a judgement.
    static constexpr Size kHostFrame{16.0f, 80.0f};

    EditorSizing() noexcept;
    /// A policy over an editor whose tree prefers `preferred`. Limits that contradict each other
    /// resolve towards the larger size, so there is always at least one allowed size.
    EditorSizing(const SizePolicy& policy, Size preferred) noexcept;

    [[nodiscard]] const SizePolicy& policy() const noexcept { return policy_; }
    [[nodiscard]] Resizing resizing() const noexcept { return policy_.resizing; }
    [[nodiscard]] Size preferred() const noexcept { return preferred_; }
    [[nodiscard]] bool resizable() const noexcept { return policy_.resizing != Resizing::Fixed; }

    /// The smallest and largest client area in device-independent pixels, magnification included.
    /// An axis of the maximum at zero is unlimited.
    [[nodiscard]] Size minimumClient() const noexcept;
    [[nodiscard]] Size maximumClient() const noexcept;
    /// Whether resizing holds the preferred size's proportions.
    [[nodiscard]] bool keepsAspectRatio() const noexcept;
    /// The preferred width-to-height ratio as whole numbers in lowest terms, for hosts that take one.
    [[nodiscard]] PixelSize aspectRatio() const noexcept;

    /// The geometry an editor opens with: `stored` held to the policy, or the preferred size when
    /// `stored` is empty or not a number. Reflow restores what the person saw, the stored layout
    /// times the stored zoom, so a project saved while the product used Zoom reopens at the size it
    /// had rather than at the unzoomed layout.
    [[nodiscard]] EditorGeometry restore(const EditorGeometry& stored) const noexcept;
    /// The geometry an editor opens with when the host's window around it has `room` device pixels
    /// at `scale` (room()). A Fixed editor, and one with a size recorded, open as restore() says,
    /// whatever the room: a size someone chose is theirs. A resizable editor with nothing recorded
    /// opens at its preferred size when that fits, and otherwise at the largest size its policy
    /// allows within the room, but never below its smallest. The room only ever shrinks what a person
    /// would first see; it never enlarges it. An empty room is one nobody could measure, and changes
    /// nothing. Nothing here is a choice, so nothing it gives should be recorded.
    [[nodiscard]] EditorGeometry opening(const EditorGeometry& stored, PixelSize room, float scale) const noexcept;
    /// Whether `stored` records a size: a layout with a width and a height. What an instance holds
    /// while nobody has chosen one has neither (processor::Instance::EditorState).
    [[nodiscard]] static bool recorded(const EditorGeometry& stored) noexcept;
    /// The device pixels an embedded editor has on a monitor whose work area - the desk less the
    /// taskbar - is `workArea` at `scale`: the work area less kHostFrame, and at least one pixel. An
    /// empty work area, one the platform could not say, is an empty room.
    [[nodiscard]] static PixelSize room(PixelSize workArea, float scale) noexcept;
    /// The allowed size closest to `proposal` at `scale` device pixels per device-independent pixel.
    /// A size this returns comes back unchanged, so a host that asks twice gets one answer, and within
    /// the limits the result exceeds the proposal on neither axis.
    [[nodiscard]] PixelSize fit(PixelSize proposal, float scale) const noexcept;
    /// The device-pixel size of `geometry` at `scale`; always a size fit() would return.
    [[nodiscard]] PixelSize pixels(const EditorGeometry& geometry, float scale) const noexcept;
    /// The geometry a size from fit() stands for at `scale`.
    [[nodiscard]] EditorGeometry geometry(PixelSize fitted, float scale) const noexcept;
    /// The client area of `geometry` in device-independent pixels: its layout magnified.
    [[nodiscard]] static Size client(const EditorGeometry& geometry) noexcept;

private:
    struct WidthRange {
        std::uint32_t lowest;
        std::uint32_t highest;
    };
    /// The widths a proportional policy (Zoom, or Reflow holding its proportions) allows at `scale`.
    [[nodiscard]] WidthRange widths(double scale) const noexcept;
    /// The height that goes with `width` at the preferred proportions.
    [[nodiscard]] std::uint32_t heightFor(std::uint32_t width) const noexcept;
    [[nodiscard]] PixelSize proportional(std::uint32_t width, WidthRange range) const noexcept;
    [[nodiscard]] bool proportionalPolicy() const noexcept;

    SizePolicy policy_;
    Size preferred_{1.0f, 1.0f};
    Size minimum_{1.0f, 1.0f}; ///< Reflow's resolved layout limits
    Size maximum_{};           ///< an axis at zero is unlimited
    float minimumZoom_ = 1.0f;
    float maximumZoom_ = 1.0f;
};

} // namespace keel::ui
