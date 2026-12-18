#pragma once

#include <keel/ui/core/events.hpp>
#include <keel/ui/core/semantics.hpp>
#include <keel/ui/core/theme.hpp>
#include <keel/ui/paint/painter.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The retained element tree (docs/UI_DESIGN.md §9, R-UI-02). An Element owns its children, has
// bounds in its parent's coordinates and a LayoutStyle the flex layout reads, paints itself in
// local coordinates through a Painter, and receives input from the Scene. Widgets derive from
// it; products compose trees. Threads: Control (UI thread).

namespace keel::ui {

class Scene;
namespace text {
class FontLibrary;
}

enum class FlexDirection : std::uint8_t { Row, Column };
enum class Justify : std::uint8_t { Start, Center, End, SpaceBetween, SpaceAround, SpaceEvenly };
enum class Align : std::uint8_t { Start, Center, End, Stretch };
enum class Positioning : std::uint8_t {
    Flow,     ///< placed by the parent's flex layout
    Absolute, ///< placed at `offset` inside the parent's content box, sized by its own style
};

struct Edges {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;

    constexpr Edges() noexcept = default;
    constexpr Edges(float l, float t, float r, float b) noexcept : left(l), top(t), right(r), bottom(b) {}
    [[nodiscard]] static constexpr Edges uniform(float v) noexcept { return {v, v, v, v}; }
    [[nodiscard]] static constexpr Edges symmetric(float horizontal, float vertical) noexcept {
        return {horizontal, vertical, horizontal, vertical};
    }
    [[nodiscard]] constexpr float horizontal() const noexcept { return left + right; }
    [[nodiscard]] constexpr float vertical() const noexcept { return top + bottom; }
    friend constexpr bool operator==(const Edges&, const Edges&) noexcept = default;
};

/// How an element sizes itself and lays out its children: a single-line flex model.
struct LayoutStyle {
    // As a container.
    FlexDirection direction = FlexDirection::Row;
    Justify justify = Justify::Start;
    Align alignItems = Align::Start;
    float gap = 0.0f;
    Edges padding;
    // As an item.
    Positioning position = Positioning::Flow;
    Point offset;                   ///< Absolute: position in the parent's content box
    std::optional<float> width;     ///< fixed size in device-independent pixels
    std::optional<float> height;
    std::optional<float> minWidth;
    std::optional<float> maxWidth;
    std::optional<float> minHeight;
    std::optional<float> maxHeight;
    float grow = 0.0f;   ///< share of free main-axis space
    float shrink = 1.0f; ///< share of overflow removed
    std::optional<float> basis; ///< main size before growing; default: the fixed or measured size
    std::optional<Align> alignSelf;
    Edges margin;
};

/// Limits a parent gives a child while measuring.
struct BoxConstraints {
    float minWidth = 0.0f;
    float maxWidth = kUnbounded;
    float minHeight = 0.0f;
    float maxHeight = kUnbounded;

    static constexpr float kUnbounded = 1.0e9f;
    [[nodiscard]] static constexpr BoxConstraints loose(Size max) noexcept { return {0.0f, max.width, 0.0f, max.height}; }
    [[nodiscard]] static constexpr BoxConstraints tight(Size size) noexcept {
        return {size.width, size.width, size.height, size.height};
    }
    [[nodiscard]] constexpr Size constrain(Size s) const noexcept {
        return {std::clamp(s.width, minWidth, maxWidth), std::clamp(s.height, minHeight, maxHeight)};
    }
    [[nodiscard]] constexpr bool boundedWidth() const noexcept { return maxWidth < kUnbounded; }
    [[nodiscard]] constexpr bool boundedHeight() const noexcept { return maxHeight < kUnbounded; }
};

/// One of the things an element paints itself, as its tooltip sees it (Element::tooltipAt).
struct TooltipItem {
    /// Which thing it is. The scene compares ids and nothing else: the pointer moving onto another
    /// id is a new hover, and moving within one is not. Any value the element can give again for
    /// the same thing: an index, a note number, a packed (kind, node, port).
    std::uint64_t id = 0;
    /// What the thing's tooltip says; empty shows nothing.
    std::string text;
};

class Element {
public:
    Element();
    virtual ~Element();
    Element(const Element&) = delete;
    Element& operator=(const Element&) = delete;

    // ---- tree ----------------------------------------------------------------------------------
    [[nodiscard]] Element* parent() const noexcept { return parent_; }
    [[nodiscard]] std::span<const std::unique_ptr<Element>> children() const noexcept { return children_; }
    [[nodiscard]] std::size_t childCount() const noexcept { return children_.size(); }
    [[nodiscard]] Element& child(std::size_t index) const noexcept { return *children_[index]; }
    /// Appends a child and returns it.
    Element& add(std::unique_ptr<Element> child);
    template <class T, class... Args>
    T& emplace(Args&&... args) {
        auto owned = std::make_unique<T>(static_cast<Args&&>(args)...);
        T& ref = *owned;
        add(std::move(owned));
        return ref;
    }
    /// Detaches a child and hands it back; null when `child` is not a child of this element.
    std::unique_ptr<Element> remove(Element& child);
    void clearChildren();
    [[nodiscard]] Scene* scene() const noexcept { return scene_; }
    [[nodiscard]] bool isAncestorOf(const Element& other) const noexcept;
    /// Depth-first search by id below this element (inclusive).
    [[nodiscard]] Element* find(std::string_view id) noexcept;

    // ---- geometry ------------------------------------------------------------------------------
    /// Bounds in the parent's coordinates; the layout sets them, products may set them directly
    /// for absolutely positioned elements.
    [[nodiscard]] const Rect& bounds() const noexcept { return bounds_; }
    void setBounds(const Rect& bounds);
    [[nodiscard]] Size size() const noexcept { return bounds_.size(); }
    [[nodiscard]] Rect localBounds() const noexcept { return {0.0f, 0.0f, bounds_.width, bounds_.height}; }
    [[nodiscard]] Point toScene(Point local) const noexcept;
    [[nodiscard]] Point fromScene(Point scene) const noexcept;
    [[nodiscard]] Rect sceneBounds() const noexcept;
    /// The content box: local bounds minus padding.
    [[nodiscard]] Rect contentBounds() const noexcept;
    /// How far beyond its bounds this element paints, in device-independent pixels: a glow, a soft
    /// shadow, a halo (docs/VISUAL_SYSTEM.md §4). Every repaint, move and removal of the element
    /// damages its bounds grown by this much, so what it paints outside them is never left behind on
    /// screen. Input and layout still use the bounds alone. An element whose children paint beyond
    /// it covers them with its own outset.
    void setInkOutset(float dips);
    [[nodiscard]] float inkOutset() const noexcept { return inkOutset_; }
    /// sceneBounds() grown by inkOutset(): everything the element can paint, in scene coordinates.
    [[nodiscard]] Rect inkBounds() const noexcept;

    // ---- style ---------------------------------------------------------------------------------
    [[nodiscard]] const LayoutStyle& layout() const noexcept { return layout_; }
    /// Mutable access; call requestLayout() after changing it (setLayout does).
    [[nodiscard]] LayoutStyle& layoutStyle() noexcept { return layout_; }
    void setLayout(const LayoutStyle& style);
    [[nodiscard]] std::string_view id() const noexcept { return id_; }
    void setId(std::string_view id) { id_ = id; }
    /// Text the scene shows near the pointer after it rests on this element (Scene::kTooltipDelay);
    /// empty for none. It also names the element for semantics when describe() leaves no name. An
    /// element that paints many things of its own gives each one a tooltip through tooltipAt.
    void setTooltip(std::string_view text) { tooltip_ = text; }
    [[nodiscard]] const std::string& tooltip() const noexcept { return tooltip_; }
    /// The look this element is drawn with, named in place of whatever its theme names
    /// (keel/ui/core/look.hpp): one control drawn differently from its family. Empty restores the
    /// theme's. Only this element; a subtree takes a theme override instead (setThemeOverride).
    void setLook(std::string_view name);
    [[nodiscard]] const std::string& lookName() const noexcept { return look_; }
    [[nodiscard]] bool visible() const noexcept { return visible_; }
    void setVisible(bool visible);
    [[nodiscard]] bool enabled() const noexcept { return enabled_; }
    void setEnabled(bool enabled);
    [[nodiscard]] float opacity() const noexcept { return opacity_; }
    void setOpacity(float opacity);
    /// What happens to everything this element and its subtree paint as it composites, opacity
    /// included (Painter::saveLayer): LayerEffect::colorVision shows the subtree as someone with a
    /// dichromacy sees it (docs/VISUAL_SYSTEM.md §13), and typical eyes are no layer at all. None by
    /// default. The layer is the element's bounds: what the subtree paints beyond them is clipped, and
    /// an effect that paints beyond them needs an ink outset as wide as its reach (setInkOutset).
    [[nodiscard]] const LayerEffect& layerEffect() const noexcept { return layerEffect_; }
    void setLayerEffect(const LayerEffect& effect);
    [[nodiscard]] bool clipsChildren() const noexcept { return clips_; }
    void setClipsChildren(bool clips);
    /// Where clipsChildren() clips the children, in local coordinates: what of them paints, where
    /// the pointer can reach them, and what the semantic tree counts as on screen. The local bounds
    /// by default. A scroll container with gutters of its own narrows it to its viewport, so that
    /// nothing it scrolls shows or is hit under its bars and a press there is the container's.
    [[nodiscard]] virtual Rect childClip() const noexcept;
    /// Makes this element a scroll container for the scene's wheel latch (Scene::kWheelLatchSeconds).
    /// Once it takes a wheel notch, the next ones go to it, whatever the scroll has brought under a
    /// resting pointer, so a knob or a menu passing beneath does not start turning. Off by default,
    /// for every element including ScrollView: whoever scrolls opts in.
    void setLatchesWheel(bool latches) noexcept { latchesWheel_ = latches; }
    [[nodiscard]] bool latchesWheel() const noexcept { return latchesWheel_; }
    [[nodiscard]] bool focusable() const noexcept { return focusable_; }
    void setFocusable(bool focusable) { focusable_ = focusable; }
    [[nodiscard]] Cursor cursor() const noexcept { return cursor_; }
    void setCursor(Cursor cursor) { cursor_ = cursor; }
    /// True while the pointer is over this element (and no other element captures it).
    [[nodiscard]] bool hovered() const noexcept { return hovered_; }
    [[nodiscard]] bool focused() const noexcept { return focused_; }
    /// True while a primary-button press that started here is in progress.
    [[nodiscard]] bool pressed() const noexcept { return pressed_; }
    /// True while this element is the scene's drop target: a drag carrying files is over it and it
    /// took the drag. Widgets paint their invitation from this.
    [[nodiscard]] bool dropHovered() const noexcept { return dropHovered_; }
    [[nodiscard]] const Theme& theme() const noexcept;
    /// Owns a complete UI-thread theme for this subtree. Descendants inherit the nearest override.
    /// Copy a resolved theme and edit its tokens to style one component family. No borrowed lifetime.
    void setThemeOverride(const Theme& theme);
    void clearThemeOverride();
    [[nodiscard]] bool hasThemeOverride() const noexcept { return themeOverride_ != nullptr; }
    [[nodiscard]] text::FontLibrary* fonts() const noexcept;

    // ---- invalidation --------------------------------------------------------------------------
    /// Marks the whole element for repainting.
    void requestPaint();
    /// Marks a local rectangle for repainting.
    void requestPaint(const Rect& local);
    /// Marks the tree for a layout pass before the next paint.
    void requestLayout();
    /// Registers for tick() every frame while `animating`.
    ///
    /// **This is not a timer, and using it as one costs a repaint of the whole editor every frame
    /// for as long as the window is open.** A window re-invalidates itself at the end of every paint
    /// while anything in the scene is animating - that is what makes a tween move - so an element
    /// that animates permanently means a full repaint per frame whether or not a pixel changed. Two
    /// products invented the same workaround independently (a zero-sized element left animating, to
    /// get a periodic callback) and one of them shipped it to the owner, burning CPU in their DAW
    /// with nothing to show for it.
    ///
    /// What they wanted is `ui::Editor::onPoll()`: called at the end of every `poll()`, driven by the
    /// host's own timer, whether or not anything animates. Update a readout there and call
    /// `requestPaint()`.
    ///
    /// Animation that ENDS is exactly what this is for - a tween, a meter decaying to its floor. The
    /// test for the difference is that the scene must settle: drive frames until `Scene::animating()`
    /// is false and fail on a budget (examples/poly_synth/tests, A Moment In Time's shape).
    void setAnimating(bool animating);
    [[nodiscard]] bool animating() const noexcept { return animating_; }

    // ---- behaviour (override in widgets) --------------------------------------------------------
    /// The preferred size under `constraints`. The default measures children with the flex model
    /// and honours the fixed and min/max sizes of the style.
    [[nodiscard]] virtual Size measure(const BoxConstraints& constraints);
    /// Positions the children inside the content box. The default is the flex layout.
    virtual void layoutChildren();
    /// Paints this element in local coordinates, before the children.
    virtual void paint(Painter& painter);
    /// Paints after the children (focus rings, overlays).
    virtual void paintOverlay(Painter& painter);
    /// Whether `local` hits this element; the default tests the local bounds.
    [[nodiscard]] virtual bool hitTest(Point local) const noexcept;
    /// A tooltip for each of the things this element paints itself - a rack's jacks, dials and
    /// cables, a keyboard's keys - where one string for the whole element cannot tell them apart.
    /// Opt-in: the default returns false everywhere, and then the element's own tooltip() applies
    /// exactly as it always has.
    ///
    /// Return true to answer for the point `local`, in this element's coordinates: `out` arrives
    /// empty, and `out.id` names the thing under the point and `out.text` says what it is. An empty
    /// text shows nothing there, and the scene looks no further: not at this element's tooltip(),
    /// not at an ancestor's. Return false where none of your things is, and the scene carries on as
    /// if you had not opted in: this element's tooltip(), else the nearest one above it.
    ///
    /// The scene asks whenever the pointer moves over this element, or over a descendant without a
    /// tooltip of its own (the nearest tooltip at or above the pointer, as for tooltip()), and
    /// compares the ids:
    /// - another id is a new hover, as another element is: a tooltip showing hides at once, and the
    ///   new thing's waits the whole of Scene::kTooltipDelay from when the pointer reached it;
    /// - the same id is the same hover, however the pointer wanders inside the thing, onto a child
    ///   of yours that sits on it included: nothing hides, nothing moves, the delay goes on;
    /// - the text is read again when the tooltip shows, and not after, as a tooltip() is.
    /// Scene::setTooltipsEnabled, the wrapping and the placement inside the scene apply as they do to
    /// every tooltip. Children set pointer-transparent (ink the element owns) leave the pointer to it,
    /// so they change nothing. Nothing here reaches an assistive technology: the element's name is
    /// still its own, and things a reader must reach are semantic items (itemCount, describeItem).
    /// Called on every pointer move over the element, so it is a lookup: no layout, no shaping.
    [[nodiscard]] virtual bool tooltipAt(Point local, TooltipItem& out) const;
    /// Returns true when the event was consumed; unconsumed events bubble to the parent.
    virtual bool onPointer(const PointerEvent& event);
    virtual bool onKey(const KeyEvent& event);
    /// Files are being dragged over this element, have left it, or were dropped on it. Return true
    /// for an Over to take the drag: the element becomes the scene's drop target, is told when the
    /// drag leaves, and receives the Drop. An unconsumed Over bubbles to the parent. The default
    /// refuses everything, so an element takes files only by saying so. The paths live only for
    /// the call.
    virtual bool onDrop(const DropEvent& event);
    virtual void onFocusChanged(bool focused);
    /// A descendant took the focus: a scrolling container brings it into view (the scene calls
    /// every ancestor, nearest first). The default does nothing.
    virtual void revealDescendant(const Element& target);
    virtual void onHoverChanged(bool hovered);
    virtual void onEnabledChanged(bool enabled);
    virtual void onThemeChanged();
    virtual void onAttached();
    virtual void onDetached();
    /// Advances animations; `dt` is the time since the previous frame in seconds.
    virtual void tick(double now, double dt);
    /// Fills `node` with what an assistive technology reads, INCLUDING node.actions: exactly the
    /// verbs perform() will take, minus Focus and Reveal, which the scene adds and answers itself.
    /// The scene overwrites the state it is the authority on (identity, focus, enabled, bounds and
    /// the tree-shaped marks) afterwards, so setting those here is discarded.
    virtual void describe(SemanticNode& node) const;
    /// The identity a platform accessibility bridge addresses this element by, valid only while it
    /// belongs to a scene (keel/ui/core/semantic_surface.hpp). Invalid before it is attached and
    /// again after it leaves, and never reissued, so an identity a bridge kept can be asked about
    /// safely for the rest of the session.
    [[nodiscard]] SemanticId semanticId() const noexcept { return semanticId_; }
    /// What an assistive technology calls this element, when what it would otherwise say is wrong
    /// or missing. It wins over anything describe() sets, and over the tooltip: it is the product
    /// saying so. Set it on a panel to make it a named group, on a meter or a list to say what it
    /// holds. It is NOT Element::id(), which is a developer's lookup key and has no business being
    /// read aloud.
    void setAccessibleName(std::string name);
    [[nodiscard]] std::string_view accessibleName() const noexcept { return accessibleName_; }

    /// A control's own text (a Button's label, a Knob's value readout): still described, so the
    /// tree keeps its shape, but marked so a screen reader does not read the same word twice. Set
    /// it on the labels a widget owns, never on text a product placed itself.
    void setPresentational(bool presentational) noexcept { presentational_ = presentational; }
    [[nodiscard]] bool presentational() const noexcept { return presentational_; }
    /// Whether the pointer can land on this element. False makes it ink rather than a target: a hit
    /// test passes through it to whatever is behind - in practice its own parent - so the hover, the
    /// hover highlight, the cursor and the tooltip belong to the control instead of to the part
    /// under the pointer. Its children are still tested; this is not a barrier, only a statement
    /// about the element itself. Set it on what a widget owns and paints (a knob's face and its two
    /// readouts, a button's label), the same rule as setPresentational and for the same reason;
    /// never on something a product placed itself, which is the product's own target. Found by
    /// EARTHQUAKE (2026-09-20): every point of a `Knob` is covered by one of its three children, so
    /// no hover ever reached the knob - no tooltip, and a hover highlight that could not light.
    void setPointerTransparent(bool transparent) noexcept { pointerTransparent_ = transparent; }
    [[nodiscard]] bool pointerTransparent() const noexcept { return pointerTransparent_; }
    /// While this element is visible and enabled it takes the whole keyboard: Tab cycles inside it
    /// and nothing outside it answers a semantic verb (see FocusScope).
    void setFocusScope(FocusScope scope);
    [[nodiscard]] FocusScope focusScope() const noexcept { return scope_; }
    /// Moves whenever this element's items are replaced, so a bridge holding (id, index, epoch)
    /// knows its per-item providers are stale. A preset browser refilters on every keystroke.
    [[nodiscard]] std::uint32_t itemEpoch() const noexcept { return itemEpoch_; }

    /// Does what a person would have done with the pointer or the keyboard, with every bracket and
    /// callback that route has. Only SemanticSurface::perform calls it, and only after checking
    /// that this element is alive, effectively visible and enabled, and inside the open modal
    /// scope; Focus and Reveal on the element itself never arrive here. The default refuses
    /// everything. An override that changes a parameter must bracket it as a pointer gesture
    /// would, which is why this is a member and not something a bridge could do from outside.
    virtual base::Status perform(const SemanticRequest& request);

    /// Items this element owns as data rather than as children (a list's rows, a menu's entries).
    /// 0 for almost everything. Items never become elements and never carry an identity of their
    /// own: a bridge addresses one by (this element's identity, index).
    [[nodiscard]] virtual std::uint32_t itemCount() const noexcept;
    /// Fills `out` with item `index`, its bounds in THIS element's local coordinates. False past
    /// the end. Called from a bridge's read, so it must not shape text or lay anything out.
    [[nodiscard]] virtual bool describeItem(std::uint32_t index, SemanticItem& out) const;
    /// The item under a local point, or kNoSemanticItem.
    [[nodiscard]] virtual std::uint32_t itemAtPoint(Point local) const noexcept;
    [[nodiscard]] virtual std::string_view typeName() const noexcept { return "Element"; }

protected:
    /// Tells the scene that something an assistive technology reads about this element changed, so
    /// a bridge can raise the one property-changed event a platform wants instead of "something
    /// happened". Call it where requestPaint() is already called. It costs one increment and a
    /// branch when nothing is listening. ItemsChanged also moves itemEpoch().
    void semanticChanged(SemanticChange change, std::uint32_t item = kNoSemanticItem);
    /// Tells the scene that what tooltipAt answers may have changed under a pointer that has not
    /// moved: the things were replaced or moved (a new patch, the keyboard an octave up). The scene
    /// asks again at the pointer's last position, and a different id there is a new hover. Nothing
    /// happens unless the pointer is over this element or one of its descendants, or while a press
    /// holds the pointer (the release asks again anyway).
    void tooltipChanged();

private:
    friend class Scene;
    void attach(Scene* scene);
    void detach();

    Element* parent_ = nullptr;
    Scene* scene_ = nullptr;
    std::unique_ptr<Theme> themeOverride_;
    void notifyThemeChanged();
    SemanticId semanticId_;         ///< minted when this element joins a scene, retired when it leaves
    std::uint32_t scopeSerial_ = 0; ///< when this scope last opened; the innermost open one wins.
                                    ///< A serial rather than a stack on the scene: a dropdown
                                    ///< builds its popup once and afterwards only shows and hides
                                    ///< it, so tree order records first-open order, not open order
    std::uint32_t itemEpoch_ = 0;
    std::vector<std::unique_ptr<Element>> children_;
    Rect bounds_;
    float inkOutset_ = 0.0f;
    LayoutStyle layout_;
    std::string id_;
    std::string tooltip_;
    std::string look_;
    std::string accessibleName_;
    float opacity_ = 1.0f;
    LayerEffect layerEffect_;
    Cursor cursor_ = Cursor::Arrow;
    bool visible_ = true;
    bool enabled_ = true;
    bool clips_ = false;
    bool focusable_ = false;
    bool hovered_ = false;
    bool focused_ = false;
    bool pressed_ = false;
    bool dropHovered_ = false;
    bool animating_ = false;
    bool presentational_ = false;
    bool pointerTransparent_ = false;
    bool latchesWheel_ = false;
    FocusScope scope_ = FocusScope::None;
};

} // namespace keel::ui
