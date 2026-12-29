#pragma once

#include <keel/ui/core/animation.hpp>
#include <keel/ui/core/element.hpp>
#include <keel/ui/core/look.hpp>
#include <keel/ui/widgets/label.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>

// Interactive controls (docs/UI_DESIGN.md §11): Panel, Button, Toggle and the range controls
// Knob and Slider. Range controls hold a normalized value in 0..1 and report user edits through
// callbacks with gesture brackets, which is what a parameter binding needs; the value text
// comes from a pluggable formatter so a binding can use the parameter table's own. Callbacks
// run on the UI thread, where std::function is acceptable (never on realtime paths).
// Threads: Control (UI thread).

namespace keel::ui {

using Callback = std::function<void()>;
using ValueCallback = std::function<void(float)>;
using ValueFormatter = std::function<std::string(float normalized)>;

/// A styled container: background, border and corner radius from theme tokens.
class Panel : public Element {
public:
    Panel();
    void setBackground(ThemeKey token) {
        background_ = token;
        requestPaint();
    }
    void setBorder(bool border) {
        border_ = border;
        requestPaint();
    }
    /// Negative restores the theme's radius.
    void setRadius(float radius) {
        radius_ = radius;
        requestPaint();
    }
    /// The frame a popup opens in (Popup's own panel): drawn by the look that draws popups
    /// (LookPart::Popup), or, where none does, as any other panel.
    void setPopupFrame(bool frame) {
        popupFrame_ = frame;
        requestPaint();
    }
    [[nodiscard]] bool popupFrame() const noexcept { return popupFrame_; }
    /// The editor's ground: the panel under everything else, filling the window (docs/VISUAL_SYSTEM.md
    /// §16). Where its theme names a look for grounds ("look.ground"), that look paints it - every
    /// visual system's scenery, veiled so that words read on it - and elsewhere it is painted as any
    /// other panel. A product marks the root panel it builds its editor in.
    void setGround(bool ground) {
        ground_ = ground;
        requestPaint();
    }
    [[nodiscard]] bool ground() const noexcept { return ground_; }
    void paint(Painter& painter) override;
    void describe(SemanticNode& node) const override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "Panel"; }

private:
    ThemeKey background_ = theme::kColorSurface;
    bool border_ = true;
    bool popupFrame_ = false;
    bool ground_ = false;
    float radius_ = -1.0f;
    Path surfaceScratch_;
    LookScratch lookScratch_;
};

class Button : public Element {
public:
    explicit Button(std::string text = {});
    void setText(std::string_view text) { label_->setText(text); }
    [[nodiscard]] const std::string& text() const noexcept { return label_->text(); }
    void setOnClick(Callback callback) { onClick_ = std::move(callback); }
    /// Fires the click as a press would.
    void activate();

    void paint(Painter& painter) override;
    void paintOverlay(Painter& painter) override;
    bool onPointer(const PointerEvent& event) override;
    bool onKey(const KeyEvent& event) override;
    void onHoverChanged(bool hovered) override;
    void onEnabledChanged(bool enabled) override;
    void onThemeChanged() override;
    void onAttached() override;
    void describe(SemanticNode& node) const override;
    base::Status perform(const SemanticRequest& request) override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "Button"; }

private:
    void applyTheme();
    Label* label_;
    Callback onClick_;
    Path surfaceScratch_;
    LookScratch lookScratch_;
};

class Toggle : public Element {
public:
    explicit Toggle(std::string text = {}, bool checked = false);
    [[nodiscard]] bool checked() const noexcept { return checked_; }
    /// Sets the state without firing the callback.
    void setChecked(bool checked);
    void setOnChange(std::function<void(bool)> callback) { onChange_ = std::move(callback); }
    void setText(std::string_view text) { label_->setText(text); }
    [[nodiscard]] const std::string& text() const noexcept { return label_->text(); }
    /// Flips the state as a click would (fires the callback).
    void activate();

    void paint(Painter& painter) override;
    void paintOverlay(Painter& painter) override;
    bool onPointer(const PointerEvent& event) override;
    bool onKey(const KeyEvent& event) override;
    void onHoverChanged(bool hovered) override;
    void onEnabledChanged(bool enabled) override;
    void onThemeChanged() override;
    void onAttached() override;
    void tick(double now, double dt) override;
    void describe(SemanticNode& node) const override;
    base::Status perform(const SemanticRequest& request) override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "Toggle"; }

    static constexpr float kSwitchWidth = 36.0f;
    static constexpr float kSwitchHeight = 20.0f;

private:
    void applyTheme();
    Label* label_;
    bool checked_;
    Tween thumb_;
    std::function<void(bool)> onChange_;
    LookScratch lookScratch_;
};

/// A control over a normalized value with gestures: the base of Knob and Slider.
class RangeControl : public Element {
public:
    [[nodiscard]] float value() const noexcept { return value_; }
    /// Sets the value without firing callbacks (bindings and presets).
    void setValue(float normalized);
    /// Sets the value as a user edit: fires onChange (inside a gesture when one is active). The product's
    /// onChange is the last thing that touches the control: it may remove the control, and then this returns
    /// false and nothing of the control is read or written again (the scene's rule since 2026-11-11, which
    /// the buttons kept and this did not: the review of 2026-11-12, widgets F2). True otherwise.
    bool setValueFromUser(float normalized);
    [[nodiscard]] float defaultValue() const noexcept { return default_; }
    void setDefaultValue(float normalized) { default_ = std::clamp(normalized, 0.0f, 1.0f); }
    /// Where the value arc or fill starts, normalized: 0 (the default) fills from the bottom of the
    /// range, 0.5 from the middle for a bipolar value such as a modulation depth, so zero shows as
    /// nothing rather than as half. It changes only the drawing: the pointer or thumb, the value
    /// mapping, the default and every edit are the same whatever it is.
    void setOrigin(float normalized) {
        origin_ = std::clamp(normalized, 0.0f, 1.0f);
        requestPaint();
    }
    [[nodiscard]] float origin() const noexcept { return origin_; }
    /// Keyboard and wheel step; 0 uses 1/100.
    void setStep(float normalized) { step_ = normalized; }
    [[nodiscard]] float step() const noexcept { return step_ > 0.0f ? step_ : 0.01f; }
    /// Snaps values to `count` positions (stepped parameters); 0 or 1 for continuous.
    void setSteps(std::uint32_t count) {
        steps_ = count;
        wheelRemainder_ = 0.0f;
    }
    [[nodiscard]] std::uint32_t steps() const noexcept { return steps_; }
    [[nodiscard]] bool gestureActive() const noexcept { return gesture_; }
    /// The range an assistive technology is told about, in the parameter's own units, with the
    /// conversions between those and the normalized position the control works in. Without one a
    /// node advertises 0..1, which is true and says nothing: a screen reader would announce "0.5"
    /// for a filter at three kilohertz while the text beside it reads "3000 Hz". The binder fills
    /// this in from the parameter's mapping, which is the only thing that knows the curve.
    struct PlainRange {
        float minimum = 0.0f;
        float maximum = 1.0f;
        std::function<float(float)> toPlain;      ///< normalized to the parameter's own units
        std::function<float(float)> toNormalized; ///< and back
    };
    void setPlainRange(PlainRange range);
    [[nodiscard]] bool hasPlainRange() const noexcept { return static_cast<bool>(plain_.toPlain); }

    /// One Increment or Decrement, in the normalized units the semantic node advertises: a stepped
    /// control moves by one position, which is what the arrow keys already do. Reported as
    /// SemanticNode::step, so a bridge never has to guess it.
    [[nodiscard]] float effectiveStep() const noexcept {
        return steps_ > 1 ? 1.0f / static_cast<float>(steps_ - 1) : step();
    }
    /// One Page Up or Page Down, in normalized units: ten steps, and on a stepped control that many
    /// whole positions but never fewer than one, so a control with a handful of positions still
    /// pages. Reported as SemanticNode::largeStep, so what a platform advertises as the large
    /// change is what the key does.
    [[nodiscard]] float pageStep() const noexcept {
        if (steps_ > 1) {
            const float n = static_cast<float>(steps_ - 1);
            return std::max(1.0f, std::round(step() * 10.0f * n)) / n;
        }
        return step() * 10.0f;
    }

    void setOnChange(ValueCallback callback) { onChange_ = std::move(callback); }
    void setOnGestureBegin(Callback callback) { onGestureBegin_ = std::move(callback); }
    void setOnGestureEnd(Callback callback) { onGestureEnd_ = std::move(callback); }
    void setFormatter(ValueFormatter formatter);
    [[nodiscard]] std::string formattedValue() const;
    virtual void setTitle(std::string_view title);
    [[nodiscard]] const std::string& title() const noexcept { return title_; }
    /// What seeds the control's generated look: its id() when it has one, its title otherwise. A product
    /// that renames a control - High Wired Nerves' macros take a new name with every patch - gives it an id,
    /// and its face stays the same whatever its name (asked 2026-10-03; until then the title alone seeded it,
    /// and under a parametric look a new name was a new face).
    [[nodiscard]] std::string_view lookKey() const noexcept { return id().empty() ? std::string_view(title_) : id(); }

    bool onPointer(const PointerEvent& event) override;
    bool onKey(const KeyEvent& event) override;
    void onHoverChanged(bool hovered) override;
    /// Ends a gesture that is open. A control that is removed or destroyed while it is held gets
    /// neither the Up nor the Cancel that end a drag (the scene forgets a detached element that held
    /// the capture), so until 2026-11-12 its onGestureEnd never ran: a bound control left its host
    /// with a begin-edit that had no end for the rest of the session, and a control that was only
    /// taken out and kept stayed "held", refusing edits and no longer following its host. onGestureEnd
    /// may therefore run while an editor is being taken down; what it captures must still be there.
    void onDetached() override;
    void describe(SemanticNode& node) const override;
    /// SetValue, Increment and Decrement, each inside a gesture bracket. Final on purpose: a
    /// subclass cannot route a value edit around the bracket, so an assistive technology's edit
    /// produces the same begin, change and end a host records for a mouse drag. A subclass adds
    /// verbs in onSemanticAction instead, which costs it nothing.
    base::Status perform(const SemanticRequest& request) final;

protected:
    /// A gesture for the length of a scope, unless a drag already owns one. It cannot simply open
    /// and close: a pointer drag brackets across two events, and ending its gesture from here would
    /// leave the host with an unbalanced automation record.
    class Gesture {
    public:
        explicit Gesture(RangeControl& control) noexcept : control_(&control), owned_(!control.gestureActive()) {
            if (owned_) {
                control_->beginGesture();
            }
        }
        ~Gesture() {
            if (owned_) {
                control_->endGesture();
            }
        }
        Gesture(const Gesture&) = delete;
        Gesture& operator=(const Gesture&) = delete;

    private:
        RangeControl* control_;
        bool owned_;
    };

    /// Verbs a range control does not own itself; the default refuses.
    virtual base::Status onSemanticAction(const SemanticRequest& request);

    RangeControl();
    [[nodiscard]] float snap(float normalized) const noexcept;
    /// Pixels of pointer travel along the control's axis since the drag began; positive
    /// increases the value.
    [[nodiscard]] virtual float dragDelta(const PointerEvent& event, Point dragStart) const noexcept = 0;
    /// Pixels of travel for a full sweep of the value.
    [[nodiscard]] virtual float dragExtent() const noexcept = 0;
    /// Called after the value changed by any route; subclasses refresh their value text.
    virtual void onValueChanged() {}
    void beginGesture();
    void endGesture();
    [[nodiscard]] bool dragging() const noexcept { return dragging_; }

private:
    float value_ = 0.0f;
    float default_ = 0.0f;
    float origin_ = 0.0f;
    float step_ = 0.0f;
    std::uint32_t steps_ = 0;
    PlainRange plain_;
    bool gesture_ = false;
    bool dragging_ = false;
    Point dragStart_;
    float dragStartValue_ = 0.0f;
    /// Where the last Move of the drag was, and whether it was fine (Shift): a change of Shift
    /// re-anchors the drag there, so only travel after the change takes the new factor.
    Point dragLast_;
    bool dragFine_ = false;
    /// Wheel notches a stepped control has received but not yet turned into a whole position (a
    /// precision touchpad sends fractions). Kept across wheel events, each of which is its own
    /// gesture; cleared when the wheel turns the other way and when anything else changes the value.
    float wheelRemainder_ = 0.0f;
    std::string title_;
    ValueCallback onChange_;
    Callback onGestureBegin_;
    Callback onGestureEnd_;
    ValueFormatter formatter_;
};

/// A rotary control: title above, value arc with an indicator, value text below.
class Knob : public RangeControl {
public:
    explicit Knob(std::string title = {});
    void setDiameter(float dips);
    [[nodiscard]] float diameter() const noexcept { return diameter_; }
    /// The title's width in device-independent pixels, so that a long name reads whole under a small face
    /// (High Wired Nerves' ask, 2026-10-03: 124 dip under a 28 dip knob). 0, the default, is the diameter
    /// and 16 more, as it always was. The value text keeps that default width either way.
    void setTitleWidth(float dips);
    [[nodiscard]] float titleWidth() const noexcept { return titleWidth_; }
    /// With no width set: the title takes the diameter and 16 more, or its own width where its words
    /// are wider, so that a visual system's capitals, tracked wide, do not run into the next knob
    /// (Virtual Theremin, 2026-10-07; docs/VISUAL_SYSTEM.md §16). Off by default, since it moves a
    /// layout wherever a title is wider than that, and a product turns it on for the knobs it lays out
    /// to take it. A title is not a value, so a turning knob still relayouts nothing.
    void setTitleFits(bool fits);
    [[nodiscard]] bool titleFits() const noexcept { return titleFits_; }
    void setTitle(std::string_view title) override;
    void paint(Painter& painter) override;
    void paintOverlay(Painter& painter) override;
    void describe(SemanticNode& node) const override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "Knob"; }

protected:
    float dragDelta(const PointerEvent& event, Point dragStart) const noexcept override;
    float dragExtent() const noexcept override { return 160.0f; }
    void onValueChanged() override;

private:
    [[nodiscard]] Rect faceRect() const noexcept;
    void applyDiameter();
    float diameter_ = 48.0f;
    float titleWidth_ = 0.0f; ///< 0: the diameter and 16 more
    bool titleFits_ = false;
    Label* titleLabel_;
    Element* face_;
    Label* valueLabel_;
    Path arcScratch_;
    LookScratch lookScratch_;
};

/// A linear control, horizontal or vertical.
class Slider : public RangeControl {
public:
    explicit Slider(bool vertical = false);
    [[nodiscard]] bool vertical() const noexcept { return vertical_; }
    Size measure(const BoxConstraints& constraints) override;
    void paint(Painter& painter) override;
    void paintOverlay(Painter& painter) override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "Slider"; }

    static constexpr float kThumbRadius = 7.0f;
    static constexpr float kTrackThickness = 6.0f;

protected:
    float dragDelta(const PointerEvent& event, Point dragStart) const noexcept override;
    float dragExtent() const noexcept override;
    bool onPointer(const PointerEvent& event) override;

private:
    [[nodiscard]] Rect trackRect() const noexcept;
    [[nodiscard]] float valueAt(Point local) const noexcept;
    bool vertical_;
    LookScratch lookScratch_;
};

} // namespace keel::ui
