#pragma once

#include <keel/ui/core/element.hpp>
#include <keel/ui/core/files.hpp>
#include <keel/ui/core/look.hpp>
#include <keel/ui/core/semantic_surface.hpp>
#include <keel/ui/text/font.hpp>
#include <keel/ui/core/theme.hpp>
#include <keel/ui/paint/display_list.hpp>
#include <keel/ui/paint/image_store.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// The Scene (docs/UI_DESIGN.md §9) owns a tree's root and everything that is not an element's
// own business: the theme, the font library, layout and paint invalidation with damage
// tracking, pointer routing with hover and capture, keyboard focus and traversal, the animation
// clock and the semantic tree. A platform window drives it: resize, deliver input, ask for a
// frame, paint into a display list, hand that to a renderer. Threads: Control (UI thread).

namespace keel::ui {

namespace text {
class FontLibrary;
}

/// What a scene asks of whoever hosts it (a window, a host-embedded view, a test).
class SceneHost {
public:
    virtual ~SceneHost() = default;
    /// The scene wants to paint (damage exists or an animation runs); paint on the next frame.
    virtual void requestFrame() = 0;
    virtual void cursorChanged(Cursor cursor) = 0;
    /// Puts text on the platform clipboard; false when the host has none (the scene keeps a copy).
    virtual bool writeClipboardText(std::string_view text) {
        static_cast<void>(text);
        return false;
    }
    /// Reads the platform clipboard's text (empty when it holds none); false when the host has no
    /// clipboard at all.
    virtual bool readClipboardText(std::string& out) {
        static_cast<void>(out);
        return false;
    }
    /// Whether this host can show native file dialogs at all; a product hides or disables what it
    /// cannot offer instead of opening a dialog that never appears.
    [[nodiscard]] virtual bool supportsFileDialogs() const { return false; }
    /// Shows a native file dialog and calls `done` with what the user chose. False when the host
    /// has none, and then `done` never runs. The host must not run the dialog inside this call:
    /// it defers to a later turn of its event loop, so a dialog opened from a button's callback
    /// never re-enters the scene that is still routing the press. A host that is torn down before
    /// the user answers drops the request without calling back.
    virtual bool requestFileDialog(const FileDialogRequest& request, FileDialogCallback done) {
        static_cast<void>(request);
        static_cast<void>(done);
        return false;
    }
    /// Whether this host can drag files out of its window to another application.
    [[nodiscard]] virtual bool supportsFileDrags() const { return false; }
    /// Starts a drag of `paths`, offered as a copy, from the press in progress, and calls `done`
    /// when it ends. False when the host cannot, or a path names nothing that exists, and then
    /// `done` never runs. The drag runs the platform's own modal loop, so like a dialog it starts on
    /// a later turn of the host's event loop, never inside this call. By then the press may be over
    /// (a quick flick), and then no drag starts and `done` hears Cancelled. Either way the host
    /// cancels the scene's pointer before it calls `done`, so the element's press has ended and a
    /// release still to come is no click. A host torn down before the drag starts drops the request
    /// without calling back.
    virtual bool requestFileDrag(std::vector<std::string> paths, FileDragCallback done) {
        static_cast<void>(paths);
        static_cast<void>(done);
        return false;
    }
};

/// What a person has asked of every application through their operating system
/// (docs/VISUAL_SYSTEM.md §15). Only a host reads it: a window, at its creation and whenever it
/// changes, and the side that opens an editor for a person, before it sizes the editor. A scene in a
/// test or an offscreen render is asked nothing, so what it draws does not depend on the machine.
struct SystemPreferences {
    /// A contrast theme is on: Windows' high contrast. A product that offers an appearance for it
    /// puts that one on while this holds (Appearance::followSystem).
    bool highContrast = false;
    friend bool operator==(const SystemPreferences&, const SystemPreferences&) = default;
};

class Scene {
public:
    explicit Scene(text::FontLibrary* fonts = nullptr, SceneHost* host = nullptr);
    ~Scene();
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

    [[nodiscard]] Element& root() noexcept { return *root_; }
    /// A drag of files out that the old host never reported the end of is forgotten with it: no new
    /// host can finish it, and while one is pending the scene takes no drops.
    void setHost(SceneHost* host) noexcept {
        host_ = host;
        pendingDrags_.clear();
    }
    [[nodiscard]] text::FontLibrary* fonts() const noexcept { return fonts_; }
    void setFonts(text::FontLibrary* fonts) noexcept;
    /// Maps a role's family name to a face already owned by this scene's FontLibrary.
    /// UI thread; unknown names fall back to the embedded default. Does not load or ship font files.
    void setFontFamily(std::string_view family, text::FontId face);
    [[nodiscard]] text::FontSpec resolveFont(const ThemeFont& role) const;

    // ---- size and theme ------------------------------------------------------------------------
    void setSize(Size size);
    [[nodiscard]] Size size() const noexcept { return size_; }
    [[nodiscard]] Rect bounds() const noexcept { return {0.0f, 0.0f, size_.width, size_.height}; }
    void setTheme(const Theme& theme);
    [[nodiscard]] const Theme& theme() const noexcept { return theme_; }

    // ---- the person's system preferences -------------------------------------------------------
    /// What the person asks of every application through their operating system, as this scene's
    /// host last read it. Setting what is already there tells nobody.
    void setSystemPreferences(const SystemPreferences& preferences);
    [[nodiscard]] const SystemPreferences& systemPreferences() const noexcept { return systemPreferences_; }
    /// Called after the preferences change: an editor's appearance follows them this way. An
    /// observer may add or remove observers, and one removed before its turn is not called.
    using SystemObserver = std::uint64_t;
    SystemObserver addSystemObserver(std::function<void()> callback);
    void removeSystemObserver(SystemObserver token) noexcept;

    // ---- frames --------------------------------------------------------------------------------
    /// The most an animation is advanced by one frame, in seconds, however long it has been since
    /// the last one. A scene with nothing animating is not painted, and a host can throttle an
    /// embedded editor's paints, so the elapsed time between frames is not a measure of how long
    /// anything has been animating. Without this cap a meter fed after silence decayed by the whole
    /// silence and painted its floor. An animation therefore runs slow through a stall rather than
    /// jumping past it, which is what a frame loop should do.
    static constexpr double kMaxFrameStep = 0.1;
    /// Advances animations to `now` (seconds); returns true when a paint is needed afterwards.
    /// Each animating element is ticked with the elapsed time capped at `kMaxFrameStep`.
    bool frame(double now);
    [[nodiscard]] bool needsLayout() const noexcept { return layoutDirty_; }
    [[nodiscard]] bool needsPaint() const noexcept { return !damage_.isEmpty() || layoutDirty_; }
    [[nodiscard]] bool animating() const noexcept { return !animating_.empty() || tooltipPending_; }
    /// The time of the last frame() in seconds: what an animation started between frames sees.
    [[nodiscard]] double time() const noexcept { return lastFrame_; }
    /// The scene-space rectangle that changed since the last paint (whole scene after layout).
    [[nodiscard]] const Rect& damage() const noexcept { return damage_; }
    /// Device-independent pixels added around every damaged rectangle, so that ink an element
    /// paints just outside its bounds (a focus ring, a glyph's overhang) is repainted with it:
    /// the theme's focus ring plus two, at least four. Elements keep their ink within it.
    [[nodiscard]] float damageSlack() const noexcept { return damageSlack_; }
    void layoutIfNeeded();
    /// Lays out if needed, records the whole tree into `list` and clears the damage. Returns the
    /// damage that was outstanding, for partial presentation. The list names this scene's image
    /// store, so whichever renderer renders it draws the scene's images.
    Rect paint(DisplayList& list);
    /// Paints one element subtree into `list` at its scene position (tests, snapshots).
    void paintElement(Painter& painter, Element& element);

    // ---- images --------------------------------------------------------------------------------
    /// Pictures this scene's elements compute on the CPU and draw with Painter::drawImage
    /// (keel/ui/paint/image_store.hpp, docs/UI_DESIGN.md §4): `images().create(bitmap)` gives the id
    /// to draw, `images().update(id, bitmap)` replaces the pixels at the product's own pace, and
    /// `images().release(id)` lets them go. An element reaches it through scene() once attached. The
    /// ids are good for the scene's life, or until released, whichever renderer draws the scene: a
    /// window's, a reopened window's new one, an offscreen shot's. An update, a release, or a renderer
    /// finding no room for an image repaints where the image was drawn in the last paint. The store
    /// keeps a CPU copy of every image for as long as it holds it. Control thread.
    [[nodiscard]] ImageStore& images() noexcept { return *images_; }
    [[nodiscard]] const ImageStore& images() const noexcept { return *images_; }
    /// The looks this scene's product registers by name (keel/ui/core/look.hpp, docs/VISUAL_SYSTEM.md
    /// §5), found before Keel's own of the same name. Adding or replacing one repaints the scene.
    /// Control thread.
    [[nodiscard]] const LookLibrary& looks() const noexcept { return looks_; }
    void addLook(std::string_view name, std::shared_ptr<const Look> look);

    // ---- input ---------------------------------------------------------------------------------
    /// `event.scenePosition` must be set; `position` is filled per receiver.
    void pointer(PointerEvent event);
    void key(const KeyEvent& event);
    bool dispatchKey(const KeyEvent& event);
    [[nodiscard]] Element* hitTest(Point scene) const noexcept;
    [[nodiscard]] Element* hovered() const noexcept { return hovered_; }
    [[nodiscard]] Element* captured() const noexcept { return captured_; }
    [[nodiscard]] Element* focused() const noexcept { return focused_; }
    void setFocus(Element* element);
    /// Moves focus to the next (or previous) focusable element in tree order; wraps around.
    bool focusNext(bool reverse = false);
    /// Keys that no element consumed come here, before Tab moves the focus. An editor's own
    /// shortcuts (undo, redo) belong here rather than to whichever element happens to be focused;
    /// return true to consume one. There is one handler, and setting another replaces it.
    void setShortcutHandler(std::function<bool(const KeyEvent&)> handler) { shortcut_ = std::move(handler); }
    [[nodiscard]] Cursor cursor() const noexcept;
    /// Releases capture and hover (the pointer left the window or the window lost activation).
    void cancelPointer();

    // ---- the wheel latch -----------------------------------------------------------------------
    /// A scroll keeps the wheel (docs/UI_DESIGN.md §9). A notch goes to the element under the
    /// pointer and bubbles until one takes it; when the one that takes it is a scroll container
    /// (Element::setLatchesWheel), the wheel latches to it, and the notches that follow are offered
    /// to it first, then to its ancestors, whatever the scroll has brought under the pointer. So a
    /// knob or a menu that a scroll carries under a resting pointer does not take the next notch.
    /// The latch holds while all of these do:
    /// - each notch comes within kWheelLatchSeconds of the last one the container took;
    /// - the pointer stays within kWheelLatchSlop of where the scroll began, by any Move or notch;
    /// - no press, no leave and no cancel comes between;
    /// - the container is still in the scene, visible, enabled, under the pointer, and inside the
    ///   open modal scope if there is one.
    /// While it holds, a notch that neither the container nor its ancestors take goes nowhere. An
    /// ancestor that takes one and latches too takes the latch over; one that does not latch ends
    /// it. After it lets go, a notch goes to whatever is under the pointer, as always. A notch
    /// during a press goes to the element holding the press and neither uses nor sets the latch.
    static constexpr double kWheelLatchSeconds = 0.5;
    /// How far, in device-independent pixels, the pointer may drift from where a scroll began
    /// before the latch lets go: a hand on a mouse moves it a little while it turns the wheel.
    static constexpr float kWheelLatchSlop = 4.0f;
    /// The scroll container holding the wheel, or null. It says what the last notch did; whether
    /// the latch still holds is decided when the next notch arrives.
    [[nodiscard]] Element* wheelLatch() const noexcept { return wheelLatch_; }

    // ---- tooltips ------------------------------------------------------------------------------
    /// The hovered element's tooltip (Element::setTooltip) shows near the pointer once it has rested
    /// there for kTooltipDelay seconds of frames, and hides when the hover changes or on any press,
    /// wheel or key; a scene with a tooltip pending reports animating() so the host keeps framing.
    /// Long text wraps at theme::kMetricTooltipWidth, or at what the scene can hold when that is
    /// narrower, so the box is always inside the scene: a product writes the sentence that says what
    /// a control is FOR without it running off the window.
    ///
    /// The tooltip is the nearest one at or above the pointer. An element that paints many things
    /// of its own (Element::tooltipAt) is asked on every pointer move over it, and there a hover is
    /// the thing under the pointer, not the element: moving onto another thing hides the tooltip at
    /// once and waits the whole delay for the new one, moving within one thing changes nothing, and
    /// a thing with no text shows nothing and asks for no frames. Elements that do not answer it are
    /// untouched by this: moving inside one is still the same hover.
    static constexpr double kTooltipDelay = 0.6;
    /// Turns tooltips off for the whole scene - a product's help-layer switch. Nothing pending is
    /// shown and anything visible hides at once; the elements keep their strings, so turning them
    /// back on restores the lot. On by default. Asked for by Bad Memory (2026-09-19), which had been
    /// setting and clearing every element's tooltip text to get the same effect.
    void setTooltipsEnabled(bool enabled) {
        tooltipsEnabled_ = enabled;
        if (!enabled) {
            hideTooltip();
            tooltipPending_ = false;
        }
    }
    [[nodiscard]] bool tooltipsEnabled() const noexcept { return tooltipsEnabled_; }
    [[nodiscard]] bool tooltipVisible() const noexcept { return tooltipShown_; }
    [[nodiscard]] const Rect& tooltipRect() const noexcept { return tooltipRect_; }
    [[nodiscard]] const std::string& tooltipText() const noexcept { return tooltipText_; }
    /// How many lines the visible tooltip wrapped to (0 when none is shown). A scene without a font
    /// library counts the lines its nominal box would need, so a headless test sees the wrapping
    /// too.
    [[nodiscard]] std::size_t tooltipLineCount() const noexcept { return tooltipShown_ ? tooltipLines_ : 0; }

    // ---- clipboard -----------------------------------------------------------------------------
    /// Text for the host's clipboard; the scene keeps its own copy for hosts without one (tests,
    /// headless scenes), so copy and paste inside one scene always work.
    void setClipboardText(std::string_view text);
    /// The host's clipboard text, or the scene's copy when the host has no clipboard.
    [[nodiscard]] std::string clipboardText() const;

    // ---- files ---------------------------------------------------------------------------------
    /// Whether the host can show native file dialogs (docs/UI_DESIGN.md §10).
    [[nodiscard]] bool fileDialogsAvailable() const noexcept;
    /// Asks the host for a native file dialog. `done` runs on the UI thread on a later turn of the
    /// event loop, never inside this call, so a dialog may be opened straight from a button. False
    /// when the host has none, and then `done` never runs.
    bool chooseFiles(const FileDialogRequest& request, FileDialogCallback done);
    /// The same, on behalf of an element: the callback is dropped when `asker` leaves the scene
    /// before the user has answered, so a widget may capture itself without outliving its request.
    /// A scene that is destroyed first drops every pending callback too.
    bool chooseFiles(Element& asker, const FileDialogRequest& request, FileDialogCallback done);
    /// Dialogs asked for whose user has not answered yet.
    [[nodiscard]] std::size_t pendingFileDialogs() const noexcept { return pendingDialogs_.size(); }
    /// Whether the host can drag files out of the window (docs/UI_DESIGN.md §10).
    [[nodiscard]] bool fileDragsAvailable() const noexcept;
    /// Drags files out of the window - a render into a DAW's track, a sample into a folder - on
    /// behalf of `asker`, which must hold the pointer: its own press is in progress, and it has
    /// decided the press has travelled far enough to be a drag. The press is over before `done`
    /// runs, whether the drag started or the press had already let go - the element is sent
    /// PointerKind::Cancel - so it treats no later release as a click. `done` runs on a later turn
    /// of the event loop and is dropped when `asker` leaves the scene first. False when the host cannot drag files,
    /// `paths` is empty, `asker` does not hold the pointer or a drag is already under way; then
    /// `done` never runs.
    bool dragFiles(Element& asker, std::vector<std::string> paths, FileDragCallback done = {});
    /// Drags started whose end has not been reported yet.
    [[nodiscard]] std::size_t pendingFileDrags() const noexcept { return pendingDrags_.size(); }
    /// Routes a drag carrying files from outside the application. An Over goes to the element under
    /// the pointer and bubbles until one takes it, which makes it the drop target; moving to
    /// another element leaves the old target first. Leave and Drop go to the target alone. Returns
    /// true while a target has the drag, which is what the platform reports back to the desktop.
    /// While the scene is dragging files out itself it takes no drop: those files are almost
    /// certainly its own, released over the window they came from.
    bool drop(const DropEvent& event);
    [[nodiscard]] Element* dropTarget() const noexcept { return dropTarget_; }

    // ---- lookup and semantics ------------------------------------------------------------------
    [[nodiscard]] Element* find(std::string_view id) noexcept { return root_->find(id); }
    void semantics(SemanticTree& out) const;
    /// What an accessibility bridge holds instead of this scene. Shared, and deliberately able to
    /// outlive the scene: the bridge's identities go dead rather than dangling, which is what makes
    /// a screen reader that kept a reference across an editor teardown harmless.
    [[nodiscard]] const std::shared_ptr<SemanticSurface>& semanticSurface() const noexcept { return semantics_; }
    /// The root element's identity: what a bridge anchors its tree on.
    [[nodiscard]] SemanticId rootId() const noexcept;
    [[nodiscard]] std::uint64_t semanticVersion() const noexcept { return semantics_->version(); }
    /// Delivers the queued semantic events to whoever is listening. frame() does this at the end of
    /// every frame; a scene that is never framed (a headless test) calls it directly.
    void flushSemanticEvents();

    /// The innermost open modal scope, or null: the visible, enabled scope element with the highest
    /// open serial, found by a walk that PRUNES at any invisible or disabled ancestor. Recomputed
    /// on every call and never cached, so hiding a scope - or an ancestor of one - simply stops it
    /// confining, and no stale entry can trap the keyboard inside an invisible subtree.
    [[nodiscard]] Element* modalScope() const noexcept;
    /// Bind a live root-attached modal to its outside opener for the current presentation.
    /// Only that opener's itemless ComboBox Collapse can dismiss this modal when it is active.
    /// A null or invalid opener clears the binding. Reopening the scope also clears it.
    void setModalCollapseOpener(Element& modal, const Element* opener) noexcept;
    /// Asks every ancestor to bring `element` into view, nearest first: what taking the focus
    /// already does, factored out so a bridge's Reveal takes the same path.
    void reveal(Element& element);
    /// Whether `element` and every ancestor are visible and enabled: what the pointer already
    /// requires, and therefore what a semantic verb requires too.
    [[nodiscard]] bool isOperable(const Element& element) const noexcept;

    // ---- statistics ----------------------------------------------------------------------------
    [[nodiscard]] std::uint64_t paintCount() const noexcept { return paints_; }
    [[nodiscard]] std::uint64_t layoutCount() const noexcept { return layouts_; }

private:
    friend class Element;
    friend class SemanticSurface;
    void elementAttached(Element& element);
    void elementDetached(Element& element);
    void addDamage(const Rect& scene);
    void updateDamageSlack() noexcept;
    void markLayoutDirty();
    void setAnimating(Element& element, bool animating);
    void layoutTree(Element& element);
    void setHovered(Element* element, const PointerEvent& event);
    void setDropTarget(Element* element, const DropEvent& event);
    /// One dialog the host is showing: which element asked (null for the scene itself) and whether
    /// that element is still here. The scene holds the only owning reference, so a callback whose
    /// weak reference has expired belongs to a scene that no longer exists.
    struct PendingDialog {
        Element* asker = nullptr;
        bool live = true;
    };
    bool askForFiles(Element* asker, const FileDialogRequest& request, FileDialogCallback done);
    void forgetDialog(const PendingDialog* pending) noexcept;
    void forgetDrag(const PendingDialog* pending) noexcept; ///< a drag is waited for as a dialog is
    /// What a hover's tooltip is about beyond the element hovered: the element that answered
    /// Element::tooltipAt and the id it gave, or neither - the nearest tooltip(), as always.
    struct TooltipAnchor {
        const Element* source = nullptr; ///< compared, never dereferenced; cleared when it leaves
        std::uint64_t item = 0;
        friend bool operator==(const TooltipAnchor&, const TooltipAnchor&) = default;
    };
    /// The element whose tooltip a pointer at `scene` over `element` shows: the first of it and its
    /// ancestors that answers Element::tooltipAt there (`perItem`; the answer is in tooltipItem_) or
    /// has a tooltip() of its own. Null when there is none.
    const Element* findTooltip(const Element* element, Point scene, bool& perItem);
    /// hitTest() with disabled elements and what they hold kept in: what a tooltip is looked for from.
    [[nodiscard]] Element* tooltipHitTest(Point scene) const noexcept;
    /// Starts the hover's tooltip afresh for what findTooltip found: whatever shows hides, and the
    /// new one waits its delay when it has anything to say.
    void armTooltip(const Element* source, bool perItem);
    /// The pointer is still over the hovered element: another thing inside it is a new hover.
    void followTooltip(Point scene);
    /// Element::tooltipChanged: asks again where the pointer rests, if the element is under it.
    void tooltipChanged(const Element& element);
    void showTooltip();
    void hideTooltip();
    /// The widest line of tooltip ink this scene allows: the theme's width, or what is left of the
    /// scene once the box's padding and its margins are taken off, whichever is smaller.
    [[nodiscard]] float tooltipWrapWidth() const noexcept;
    /// Offers `event` to `target` and then to its ancestors until one takes it; returns that one.
    Element* dispatchPointer(Element* target, PointerEvent event);
    /// The latched container when the latch still holds for `notch`; otherwise it lets go.
    Element* heldWheel(const PointerEvent& notch) noexcept;
    [[nodiscard]] bool nearWheelLatch(Point scene) const noexcept;
    /// What the semantic walk carries down the tree.
    struct SemanticWalk {
        std::uint32_t parent = SemanticNode::kNoParent;
        SemanticId parentId;
        std::uint32_t depth = 0;
        Rect clip;                      ///< scene space, intersected at every clipsChildren()
        const Element* modal = nullptr; ///< the innermost open scope, or null
        bool insideModal = false;       ///< within that scope's subtree
        bool onModalPath = false;       ///< an ancestor of it: neither modal nor inert
    };
    void collectSemantics(const Element& element, const SemanticWalk& walk, SemanticTree& out) const;
    void notifySemantics(const Element& element, SemanticChange change, std::uint32_t item);
    /// Asks the host for a frame so a queued event is delivered even when nothing was damaged: a
    /// detach during paint damages nothing, because the bookkeeping is suppressed there.
    void requestSemanticFlush();
    void scopeOpened(Element& element);
    void focusScopeChanged(Element& element, FocusScope was);
    /// The store says `id` changed: repaint where the last paint drew it.
    void imageChanged(ImageId id);
    struct DrawnImage {
        ImageId id = kNoImage;
        Rect bounds; ///< scene space, clipped
    };

    std::unique_ptr<Element> root_;
    /// Shared with every list this scene paints, so a list that outlives the scene still renders.
    std::shared_ptr<ImageStore> images_;
    LookLibrary looks_;
    std::vector<DrawnImage> drawnImages_; ///< where the last paint drew each of the store's images
    std::shared_ptr<SemanticSurface> semantics_;
    std::uint32_t nextScopeSerial_ = 1;
    std::uint32_t scopeCount_ = 0; ///< attached elements declaring a scope; zero short-circuits
                                   ///< modalScope() to one load in the overwhelmingly common case
    text::FontLibrary* fonts_;
    SceneHost* host_;
    std::string clipboard_;
    Theme theme_;
    SystemPreferences systemPreferences_;
    std::vector<std::pair<SystemObserver, std::function<void()>>> systemObservers_;
    SystemObserver nextSystemObserver_ = 1;
    std::vector<std::pair<std::string, text::FontId>> fontFamilies_;
    Size size_;
    Rect damage_;
    float damageSlack_ = 4.0f;
    bool layoutDirty_ = true;
    bool inPaint_ = false;
    Element* hovered_ = nullptr;
    /// The element under the pointer for the tooltip's purposes, disabled ones included (backlog row
    /// 136): input and hover skip a disabled control, but a person can still ask it what it needs.
    Element* tooltipHovered_ = nullptr;
    Element* captured_ = nullptr;
    Element* focused_ = nullptr;
    Element* dropTarget_ = nullptr;
    Element* wheelLatch_ = nullptr;
    double wheelLatchTime_ = 0.0; ///< the last notch the latched container took
    Point wheelLatchAt_;          ///< where the scroll began
    std::vector<std::shared_ptr<PendingDialog>> pendingDialogs_;
    std::vector<std::shared_ptr<PendingDialog>> pendingDrags_;
    std::function<bool(const KeyEvent&)> shortcut_;
    PointerButton captureButton_ = PointerButton::None;
    std::vector<Element*> animating_;
    std::vector<Element*> ticking_;
    double lastFrame_ = 0.0;
    bool hasFrame_ = false;
    Point pointerScene_;
    double hoverSince_ = 0.0;
    bool tooltipsEnabled_ = true;
    bool tooltipPending_ = false;
    bool tooltipShown_ = false;
    TooltipAnchor tooltipAnchor_;
    TooltipItem tooltipItem_; ///< the last answer to tooltipAt; its text's storage is reused
    Rect tooltipRect_;
    std::string tooltipText_;
    std::vector<GlyphRun> tooltipRuns_; ///< one per wrapped line, glyphs relative to its own origin
    std::size_t tooltipLines_ = 0;
    float tooltipLineHeight_ = 0.0f; ///< baseline to baseline
    text::FontMetrics tooltipMetrics_;
    std::vector<text::ShapedGlyph> tooltipScratch_;
    LookScratch tooltipLook_;    ///< the paths a tooltip's look records into
    float tooltipReach_ = 0.0f;  ///< how far that look paints beyond the box, damaged with it
    std::uint64_t paints_ = 0;
    std::uint64_t layouts_ = 0;
};

} // namespace keel::ui
