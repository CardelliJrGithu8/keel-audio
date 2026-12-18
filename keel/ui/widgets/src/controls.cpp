#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/surface_paint.hpp>

#include "widget_paint.hpp"

#include <keel/ui/core/layout.hpp>
#include <keel/ui/core/scene.hpp>

#include <cmath>
#include <cstdio>
#include <numbers>

namespace keel::ui {

namespace {

constexpr float kPi = std::numbers::pi_v<float>;
constexpr float kKnobStart = kPi * 0.75f;  ///< 7:30 on the dial
constexpr float kKnobSweep = kPi * 1.5f;   ///< to 4:30

double sceneTime(const Element& e) noexcept { return e.scene() != nullptr ? e.scene()->time() : 0.0; }

} // namespace

namespace detail {

void focusRing(Painter& painter, const Element& e, const RoundedRect& shape) {
    if (!e.focused()) {
        return;
    }
    StrokeStyle ring;
    ring.width = e.theme().metric(theme::kMetricFocusRing, 2.0f);
    const Rect r = shape.rect.outset(ring.width * 0.5f + 1.0f, ring.width * 0.5f + 1.0f);
    Corners c = shape.radii;
    c.topLeft += ring.width;
    c.topRight += ring.width;
    c.bottomRight += ring.width;
    c.bottomLeft += ring.width;
    painter.strokeRoundedRect({r, c}, ring, e.theme().color(theme::kColorFocus));
}

void dropShadow(Painter& painter, const Theme& t, Point center, float radius, float depth) {
    if (depth <= 0.0f || radius <= 0.0f) {
        return;
    }
    const Color shadow = t.color(theme::kColorShadow, Color(0.0f, 0.0f, 0.0f, 0.5f));
    // The body sits a little proud of the surface: the shadow falls below it and fades outward.
    const Point at{center.x - kLightDirection.x * radius * 0.10f * depth, center.y - kLightDirection.y * radius * 0.10f * depth};
    const float outer = radius * (1.0f + 0.24f * depth);
    const float edge = radius / outer;
    painter.fillCircle(at, outer,
                       Paint::radial(at, outer,
                                     {{0.0f, shadow.scaledAlpha(depth)},
                                      {edge * 0.85f, shadow.scaledAlpha(depth * 0.7f)},
                                      {1.0f, shadow.withAlpha(0.0f)}}));
}

void bevelRing(Painter& painter, const Theme& t, Point center, float radius, float width, float depth) {
    if (depth <= 0.0f || radius <= width) {
        return;
    }
    const Color light = t.color(theme::kColorBevelLight, Color(1.0f, 1.0f, 1.0f, 0.22f)).scaledAlpha(depth);
    const Color dark = t.color(theme::kColorBevelDark, Color(0.0f, 0.0f, 0.0f, 0.4f)).scaledAlpha(depth);
    const Point lit{center.x + kLightDirection.x * radius, center.y + kLightDirection.y * radius};
    const Point away{center.x - kLightDirection.x * radius, center.y - kLightDirection.y * radius};
    StrokeStyle stroke;
    stroke.width = width;
    painter.strokeCircle(center, radius - width * 0.5f, stroke,
                         Paint::linear(lit, away,
                                       {{0.0f, light},
                                        {0.42f, light.withAlpha(0.0f)},
                                        {0.58f, dark.withAlpha(0.0f)},
                                        {1.0f, dark}}));
}

void specular(Painter& painter, const Theme& t, Point center, float radius, float depth) {
    if (depth <= 0.0f || radius <= 0.0f) {
        return;
    }
    const Color bloom = t.color(theme::kColorSpecular, Color(1.0f, 1.0f, 1.0f, 0.14f)).scaledAlpha(depth);
    const Point at{center.x + kLightDirection.x * radius * 0.42f, center.y + kLightDirection.y * radius * 0.42f};
    const float size = radius * 0.66f;
    painter.fillCircle(at, size, Paint::radial(at, size, {{0.0f, bloom}, {0.42f, bloom.scaledAlpha(0.62f)}, {1.0f, bloom.withAlpha(0.0f)}}));
}

void insetShading(Painter& painter, const Theme& t, const Rect& rect, const Corners& radii, float depth) {
    if (depth <= 0.0f || rect.isEmpty()) {
        return;
    }
    // Cut in, so the shading is the other way round from a raised body: dark where a raised thing
    // would be lit.
    const Color dark = t.color(theme::kColorBevelDark, Color(0.0f, 0.0f, 0.0f, 0.4f)).scaledAlpha(depth);
    const Color light = t.color(theme::kColorBevelLight, Color(1.0f, 1.0f, 1.0f, 0.22f)).scaledAlpha(depth * 0.7f);
    StrokeStyle stroke;
    stroke.width = 1.0f;
    const Point lit{rect.center().x + kLightDirection.x * rect.height, rect.center().y + kLightDirection.y * rect.height};
    const Point away{rect.center().x - kLightDirection.x * rect.height, rect.center().y - kLightDirection.y * rect.height};
    painter.strokeRoundedRect({rect.inset(stroke.width * 0.5f, stroke.width * 0.5f), radii}, stroke,
                              Paint::linear(lit, away,
                                            {{0.0f, dark},
                                             {0.45f, dark.withAlpha(0.0f)},
                                             {0.6f, light.withAlpha(0.0f)},
                                             {1.0f, light}}));
}

} // namespace detail

using detail::focusRing;

// ---- Panel -------------------------------------------------------------------------------------

Panel::Panel() { layoutStyle().padding = Edges::uniform(8.0f); }

void Panel::paint(Painter& painter) {
    LookState look;
    look.tone = background_;
    look.border = border_;
    look.radius = radius_;
    look.enabled = enabled();
    look.seed = detail::lookSeed(id(), size());
    if (ground_ && detail::paintLook(*this, painter, LookPart::Ground, localBounds(), look, lookScratch_)) {
        return;
    }
    if (popupFrame_ && detail::paintLook(*this, painter, LookPart::Popup, localBounds(), look, lookScratch_)) {
        return;
    }
    if (detail::paintLook(*this, painter, LookPart::Panel, localBounds(), look, lookScratch_)) {
        return;
    }
    if (visual::active(theme())) {
        visual::paintSurface(painter, localBounds(), theme(), theme().color(background_), surfaceScratch_,
                             false, false, enabled(), radius_, border_);
        return;
    }
    const float radius = radius_ < 0.0f ? theme().metric(theme::kMetricRadius, 6.0f) : radius_;
    painter.fillRoundedRect({localBounds(), radius}, theme().color(background_));
    if (border_) {
        StrokeStyle stroke;
        stroke.width = theme().metric(theme::kMetricBorder, 1.0f);
        painter.strokeRoundedRect({localBounds().inset(stroke.width * 0.5f, stroke.width * 0.5f), radius}, stroke,
                                  theme().color(theme::kColorBorder));
    }
}

void Panel::describe(SemanticNode& node) const {
    // A panel earns a place in the tree by being called something: a named panel is the group its
    // heading names, and an unnamed one is a box that only the layout cares about. Its id() is a
    // developer's lookup key, and reading "matrix-sources" aloud helps nobody.
    if (!accessibleName().empty()) {
        node.role = SemanticRole::Panel;
    }
}

// ---- Button ------------------------------------------------------------------------------------

Button::Button(std::string text) {
    setFocusable(true);
    setCursor(Cursor::Hand);
    LayoutStyle s;
    s.justify = Justify::Center;
    s.alignItems = Align::Center;
    s.padding = Edges::symmetric(14.0f, 4.0f);
    setLayout(s);
    label_ = &emplace<Label>(std::move(text), theme::kFontLabel, theme::kColorText);
    // The control already reports this text as its own name; marked so a reader says it once, and
    // so a pointer over the word reaches the button rather than stopping on the text.
    label_->setPresentational(true);
    label_->setPointerTransparent(true);
    applyTheme();
}

void Button::applyTheme() { layoutStyle().minHeight = theme().metric(theme::kMetricControlHeight, 24.0f); }

void Button::onThemeChanged() {
    applyTheme();
    requestLayout();
}

void Button::onAttached() {
    Element::onAttached();
    applyTheme();
}

void Button::activate() {
    if (!enabled()) {
        return;
    }
    if (onClick_) {
        onClick_();
    }
}

void Button::paint(Painter& painter) {
    const Theme& t = theme();
    LookState look;
    look.hovered = hovered();
    look.pressed = pressed();
    look.focused = focused();
    look.enabled = enabled();
    look.seed = detail::lookSeed(text(), size());
    if (detail::paintLook(*this, painter, LookPart::Button, localBounds(), look, lookScratch_)) {
        return;
    }
    if (visual::active(t)) {
        visual::paintSurface(painter, localBounds(), t, t.color(theme::kColorSurfaceRaised), surfaceScratch_,
                             true, hovered() || pressed(), enabled());
        return;
    }
    const float radius = t.metric(theme::kMetricRadius, 6.0f);
    const RoundedRect shape{localBounds(), radius};
    Color fill = t.color(theme::kColorSurfaceRaised);
    if (!enabled()) {
        fill = fill.scaledAlpha(0.5f);
    }
    painter.fillRoundedRect(shape, fill);
    if (pressed()) {
        painter.fillRoundedRect(shape, t.color(theme::kColorPressed));
    } else if (hovered()) {
        painter.fillRoundedRect(shape, t.color(theme::kColorHover));
    }
    StrokeStyle stroke;
    stroke.width = t.metric(theme::kMetricBorder, 1.0f);
    painter.strokeRoundedRect({localBounds().inset(stroke.width * 0.5f, stroke.width * 0.5f), radius}, stroke,
                              t.color(theme::kColorBorder));
}

void Button::paintOverlay(Painter& painter) {
    focusRing(painter, *this, RoundedRect{localBounds(), theme().metric(theme::kMetricRadius, 6.0f)});
}

bool Button::onPointer(const PointerEvent& event) {
    switch (event.kind) {
    case PointerKind::Down:
        return event.button == PointerButton::Primary;
    case PointerKind::Move:
        return pressed();
    case PointerKind::Up:
        if (event.button == PointerButton::Primary && pressed()) {
            if (localBounds().contains(event.position)) {
                activate();
            }
            return true;
        }
        return false;
    default:
        return false;
    }
}

bool Button::onKey(const KeyEvent& event) {
    if (event.kind == KeyKind::Down && !event.repeat && (event.key == Key::Space || event.key == Key::Enter)) {
        activate();
        return true;
    }
    return false;
}

void Button::onHoverChanged(bool hovered) {
    static_cast<void>(hovered);
    requestPaint();
}

void Button::onEnabledChanged(bool enabled) {
    // The text says so too, as a dropdown's does: a dimmed fill under full-strength text reads as
    // pressable on the dark theme, and then does nothing (Bad Memory, 2026-09-23).
    label_->setColor(enabled ? theme::kColorText : theme::kColorTextMuted);
    requestPaint();
}

void Button::describe(SemanticNode& node) const {
    node.role = SemanticRole::Button;
    node.name = label_->text();
    if (enabled()) {
        node.actions.add(SemanticAction::Invoke);
    }
}

base::Status Button::perform(const SemanticRequest& request) {
    if (request.action != SemanticAction::Invoke) {
        return Element::perform(request);
    }
    // The same call the pointer and the keyboard make, so a click from an assistive technology runs
    // the product's handler and nothing else.
    activate();
    return base::Status::success();
}

// ---- Toggle ------------------------------------------------------------------------------------

Toggle::Toggle(std::string text, bool checked) : checked_(checked) {
    setFocusable(true);
    setCursor(Cursor::Hand);
    LayoutStyle s;
    s.alignItems = Align::Center;
    s.padding = Edges{kSwitchWidth + 8.0f, 2.0f, 4.0f, 2.0f};
    setLayout(s);
    label_ = &emplace<Label>(std::move(text), theme::kFontLabel, theme::kColorText);
    // The control already reports this text as its own name; marked so a reader says it once, and
    // so a pointer over the word reaches the switch rather than stopping on the text.
    label_->setPresentational(true);
    label_->setPointerTransparent(true);
    thumb_.jump(checked ? 1.0f : 0.0f);
    applyTheme();
}

void Toggle::applyTheme() { layoutStyle().minHeight = theme().metric(theme::kMetricControlHeight, 24.0f); }

void Toggle::onThemeChanged() {
    applyTheme();
    if (visual::boundedMetric(theme(), visual::token::reducedMotion, 0, 0, 1) > 0.5f) {
        thumb_.jump(checked_ ? 1.0f : 0.0f);
        setAnimating(false);
        requestPaint();
    }
    requestLayout();
}

void Toggle::onAttached() {
    Element::onAttached();
    applyTheme();
}

void Toggle::setChecked(bool checked) {
    if (checked == checked_) {
        return;
    }
    checked_ = checked;
    semanticChanged(SemanticChange::StateChanged);
    const double now = sceneTime(*this);
    const bool reduced = visual::boundedMetric(theme(), visual::token::reducedMotion, 0, 0, 1) > 0.5f;
    const double duration = visual::boundedMetric(theme(), visual::token::toggleSeconds, 0.15f, 0, 0.5f);
    if (reduced || duration == 0) {
        thumb_.jump(checked ? 1.0f : 0.0f);
        setAnimating(false);
    } else {
        thumb_.start(thumb_.value(now), checked ? 1.0f : 0.0f, duration, Easing::EaseOut, now);
        setAnimating(true);
    }
    requestPaint();
}

void Toggle::activate() {
    if (!enabled()) {
        return;
    }
    setChecked(!checked_);
    if (onChange_) {
        const std::function<void(bool)> callback = onChange_; // the toggle's last act; a copy, as a removed toggle frees its member
        callback(checked_);
    }
}

void Toggle::tick(double now, double dt) {
    static_cast<void>(dt);
    thumb_.settle(now);
    requestPaint();
    if (!thumb_.running()) {
        setAnimating(false);
    }
}

void Toggle::paint(Painter& painter) {
    const Theme& t = theme();
    const Rect box = localBounds();
    const Rect track{0.0f, (box.height - kSwitchHeight) * 0.5f, kSwitchWidth, kSwitchHeight};
    const float position = thumb_.value(sceneTime(*this));
    LookState look;
    look.value = position;
    look.checked = checked_;
    look.hovered = hovered();
    look.pressed = pressed();
    look.focused = focused();
    look.enabled = enabled();
    look.seed = detail::lookSeed(text(), size());
    if (detail::paintLook(*this, painter, LookPart::Toggle, track, look, lookScratch_)) {
        return;
    }
    const Color off = t.color(theme::kColorTrack);
    const Color on = t.color(theme::kColorAccent);
    Color fill = Color::lerp(off, on, position);
    if (!enabled()) {
        fill = fill.scaledAlpha(0.5f);
    }
    const float depth = detail::depthOf(t);
    painter.fillRoundedRect({track, kSwitchHeight * 0.5f}, fill);
    StrokeStyle stroke;
    stroke.width = t.metric(theme::kMetricBorder, 1.0f);
    if (depth > 0.0f) {
        // The track is cut in and the thumb sits proud of it, which is what a switch does.
        detail::insetShading(painter, t, track, Corners::uniform(kSwitchHeight * 0.5f), depth);
    } else {
        painter.strokeRoundedRect({track.inset(stroke.width * 0.5f, stroke.width * 0.5f), kSwitchHeight * 0.5f}, stroke,
                                  t.color(theme::kColorBorder));
    }
    const float radius = kSwitchHeight * 0.5f - 3.0f;
    const float x = track.x + 3.0f + radius + position * (kSwitchWidth - 6.0f - 2.0f * radius);
    const Point thumbCenter{x, track.center().y};
    const Color thumb = hovered() ? Color::white() : t.color(theme::kColorText);
    if (depth > 0.0f) {
        detail::dropShadow(painter, t, thumbCenter, radius, depth);
        painter.fillCircle(thumbCenter, radius,
                           Paint::radial({thumbCenter.x + detail::kLightDirection.x * radius * 0.4f, thumbCenter.y + detail::kLightDirection.y * radius * 0.4f},
                                         radius * 1.7f,
                                         {{0.0f, Color::lerp(thumb, Color::white(), 0.35f * depth)},
                                          {1.0f, Color::lerp(thumb, t.color(theme::kColorBevelDark, Color::black()).withAlpha(1.0f), 0.30f * depth)}}));
        detail::bevelRing(painter, t, thumbCenter, radius, 1.2f, depth);
    } else {
        painter.fillCircle(thumbCenter, radius, thumb);
    }
}

void Toggle::paintOverlay(Painter& painter) {
    const Rect box = localBounds();
    const Rect track{0.0f, (box.height - kSwitchHeight) * 0.5f, kSwitchWidth, kSwitchHeight};
    focusRing(painter, *this, RoundedRect{track, kSwitchHeight * 0.5f});
}

bool Toggle::onPointer(const PointerEvent& event) {
    switch (event.kind) {
    case PointerKind::Down:
        return event.button == PointerButton::Primary;
    case PointerKind::Move:
        return pressed();
    case PointerKind::Up:
        if (event.button == PointerButton::Primary && pressed()) {
            if (localBounds().contains(event.position)) {
                activate();
            }
            return true;
        }
        return false;
    default:
        return false;
    }
}

bool Toggle::onKey(const KeyEvent& event) {
    if (event.kind == KeyKind::Down && !event.repeat && (event.key == Key::Space || event.key == Key::Enter)) {
        activate();
        return true;
    }
    return false;
}

void Toggle::onHoverChanged(bool hovered) {
    static_cast<void>(hovered);
    requestPaint();
}

void Toggle::onEnabledChanged(bool enabled) {
    label_->setColor(enabled ? theme::kColorText : theme::kColorTextMuted); // as Button does
    requestPaint();
}

void Toggle::describe(SemanticNode& node) const {
    node.role = SemanticRole::Toggle;
    node.name = label_->text();
    node.checked = checked_;
    if (enabled()) {
        node.actions.add(SemanticAction::Toggle).add(SemanticAction::Invoke);
    }
}

base::Status Toggle::perform(const SemanticRequest& request) {
    // Invoke and Toggle are the same act on a two-state control, and platforms differ over which
    // one they send.
    if (request.action != SemanticAction::Toggle && request.action != SemanticAction::Invoke) {
        return Element::perform(request);
    }
    activate();
    return base::Status::success();
}

// ---- RangeControl ------------------------------------------------------------------------------

RangeControl::RangeControl() { setFocusable(true); }

float RangeControl::snap(float normalized) const noexcept {
    normalized = std::clamp(normalized, 0.0f, 1.0f);
    if (steps_ > 1) {
        const float n = static_cast<float>(steps_ - 1);
        return std::round(normalized * n) / n;
    }
    return normalized;
}

void RangeControl::setValue(float normalized) {
    const float v = snap(normalized);
    if (v == value_) {
        return;
    }
    value_ = v;
    wheelRemainder_ = 0.0f;
    onValueChanged();
    // Here rather than in onValueChanged(), which Knob overrides without calling the base: a knob
    // would otherwise be the one control that never reports a value.
    semanticChanged(SemanticChange::ValueChanged);
    requestPaint();
}

bool RangeControl::setValueFromUser(float normalized) {
    const float v = snap(normalized);
    if (v == value_) {
        return true;
    }
    value_ = v;
    wheelRemainder_ = 0.0f; // the wheel's own edits put it back (onPointer)
    onValueChanged();
    semanticChanged(SemanticChange::ValueChanged);
    requestPaint();
    if (!onChange_) {
        return true;
    }
    // Whether the control outlives the product's callback is asked of the scene, which outlives every
    // element: the identity taken now, the answer read after. A copy of the callback is called, so that the
    // closure is not the member a removed control frees while it runs.
    const std::shared_ptr<SemanticSurface> surface = scene() != nullptr ? scene()->semanticSurface() : nullptr;
    const SemanticId id = semanticId();
    const ValueCallback callback = onChange_;
    callback(v);
    return surface == nullptr || !id.valid() || surface->alive(id);
}

void RangeControl::setFormatter(ValueFormatter formatter) {
    formatter_ = std::move(formatter);
    onValueChanged();
    requestPaint();
}

std::string RangeControl::formattedValue() const {
    if (formatter_) {
        return formatter_(value_);
    }
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.2f", static_cast<double>(value_));
    return buffer;
}

void RangeControl::setTitle(std::string_view title) { title_ = title; }

void RangeControl::beginGesture() {
    if (gesture_) {
        return;
    }
    gesture_ = true;
    if (onGestureBegin_) {
        onGestureBegin_();
    }
}

void RangeControl::endGesture() {
    if (!gesture_) {
        return;
    }
    gesture_ = false;
    if (onGestureEnd_) {
        onGestureEnd_();
    }
}

void RangeControl::onDetached() {
    dragging_ = false;
    endGesture();
    Element::onDetached();
}

bool RangeControl::onPointer(const PointerEvent& event) {
    switch (event.kind) {
    case PointerKind::Down: {
        if (event.button != PointerButton::Primary || !enabled()) {
            return false;
        }
        if (event.clickCount >= 2) {
            beginGesture();
            if (setValueFromUser(default_)) {
                endGesture();
            }
            return true;
        }
        dragging_ = true;
        dragStart_ = event.position;
        dragStartValue_ = value_;
        dragLast_ = event.position;
        dragFine_ = event.modifiers.shift;
        beginGesture();
        return true;
    }
    case PointerKind::Move: {
        if (!dragging_) {
            return false;
        }
        const auto factorOf = [](bool fine) { return fine ? 0.1f : 1.0f; };
        if (event.modifiers.shift != dragFine_) {
            // Shift changed mid-drag. The travel up to the previous Move keeps the factor it was made
            // with and becomes the new anchor; otherwise the new factor would rescale the whole drag
            // and the value would jump back toward where the press began (or on past the pointer).
            // Clamped, so travel past an end is not stored up as a dead zone, but not snapped: a
            // stepped control keeps the part of a position it has travelled.
            PointerEvent last = event;
            last.position = dragLast_;
            dragStartValue_ = std::clamp(dragStartValue_ + dragDelta(last, dragStart_) / dragExtent() * factorOf(dragFine_), 0.0f, 1.0f);
            dragStart_ = dragLast_;
            dragFine_ = event.modifiers.shift;
        }
        if (setValueFromUser(dragStartValue_ + dragDelta(event, dragStart_) / dragExtent() * factorOf(dragFine_))) {
            dragLast_ = event.position;
        }
        return true;
    }
    case PointerKind::Up: {
        if (event.button == PointerButton::Primary && dragging_) {
            dragging_ = false;
            endGesture();
            return true;
        }
        return false;
    }
    case PointerKind::Wheel: {
        if (!enabled()) {
            return false;
        }
        if (dragging_) {
            // A pointer drag owns this control's edits, as perform() says: a wheel edit would open
            // and close its own bracket, ending the drag's and leaving the rest of the drag's edits
            // outside any gesture. Consumed, so nothing behind the control scrolls mid-drag.
            return true;
        }
        if (steps_ > 1) {
            // A stepped control moves whole positions: as many per notch as its step is worth, and
            // never none, or a notch of the default step (1/100) would move nothing on anything with
            // up to 50 positions. Fractions of a notch add up across events. Shift has no effect:
            // there is nothing finer than one position.
            if (event.wheelY != 0.0f && wheelRemainder_ != 0.0f && (event.wheelY > 0.0f) != (wheelRemainder_ > 0.0f)) {
                wheelRemainder_ = 0.0f;
            }
            wheelRemainder_ += event.wheelY;
            const float notches = std::trunc(wheelRemainder_);
            const float remainder = wheelRemainder_ - notches;
            const float n = static_cast<float>(steps_ - 1);
            const float target = snap(value_ + notches * std::max(1.0f, std::round(step() * n)) / n);
            wheelRemainder_ = remainder;
            if (target == value_) {
                // Nothing moves, so nothing is bracketed: an empty touch and release would still be
                // written into the host's automation lane.
                return true;
            }
            beginGesture();
            if (setValueFromUser(target)) {
                endGesture();
                wheelRemainder_ = remainder;
            }
            return true;
        }
        const float target = snap(value_ + event.wheelY * step() * (event.modifiers.shift ? 0.1f : 1.0f));
        if (target == value_) {
            return true;
        }
        beginGesture();
        if (setValueFromUser(target)) {
            endGesture();
        }
        return true;
    }
    case PointerKind::Cancel: {
        dragging_ = false;
        endGesture();
        return true;
    }
    default:
        return false;
    }
}

bool RangeControl::onKey(const KeyEvent& event) {
    if (event.kind != KeyKind::Down || !enabled()) {
        return false;
    }
    const float fine = event.modifiers.shift ? 0.1f : 1.0f;
    float target = value_;
    switch (event.key) {
    case Key::Up:
    case Key::Right:
        target += step() * fine;
        break;
    case Key::Down:
    case Key::Left:
        target -= step() * fine;
        break;
    case Key::PageUp:
        target += pageStep();
        break;
    case Key::PageDown:
        target -= pageStep();
        break;
    case Key::Home:
        target = 0.0f;
        break;
    case Key::End:
        target = 1.0f;
        break;
    case Key::Delete:
    case Key::Backspace:
        target = default_;
        break;
    default:
        return false;
    }
    if (dragging_) {
        // A value key during a pointer drag is consumed and changes nothing, for the reason the
        // wheel gives above. Only here, after the switch: Tab, Escape and every other key that is not
        // a value key still bubbles to the scene.
        return true;
    }
    if (steps_ > 1 && (event.key == Key::Up || event.key == Key::Right || event.key == Key::Down || event.key == Key::Left)) {
        // Stepped controls move one step per key press.
        const float direction = (event.key == Key::Up || event.key == Key::Right) ? 1.0f : -1.0f;
        target = value_ + direction / static_cast<float>(steps_ - 1);
    }
    if (snap(target) == value_) {
        // Consumed, but nothing moves, so nothing is bracketed (as perform() does).
        return true;
    }
    beginGesture();
    if (setValueFromUser(target)) {
        endGesture();
    }
    return true;
}

void RangeControl::onHoverChanged(bool hovered) {
    static_cast<void>(hovered);
    requestPaint();
}

void RangeControl::setPlainRange(PlainRange range) {
    plain_ = std::move(range);
    semanticChanged(SemanticChange::ValueChanged);
}

void RangeControl::describe(SemanticNode& node) const {
    node.role = SemanticRole::Slider;
    node.name = title_;
    node.value = formattedValue();
    node.hasRange = true;
    if (hasPlainRange()) {
        // The units the person hears, so what the platform reports and what the text says are the
        // same number. The step is measured where the control is standing, because a parameter's
        // curve makes one position worth more hertz at one end than the other.
        node.minimum = plain_.minimum;
        node.maximum = plain_.maximum;
        node.current = plain_.toPlain(value_);
        const float next = plain_.toPlain(std::clamp(value_ + effectiveStep(), 0.0f, 1.0f));
        node.step = std::abs(next - node.current);
        const float page = plain_.toPlain(std::clamp(value_ + pageStep(), 0.0f, 1.0f));
        node.largeStep = std::abs(page - node.current);
    } else {
        node.minimum = 0.0f;
        node.maximum = 1.0f;
        node.current = value_;
        node.step = effectiveStep();
        node.largeStep = pageStep();
    }
    if (enabled()) {
        node.actions.add(SemanticAction::SetValue).add(SemanticAction::Increment).add(SemanticAction::Decrement);
    }
}

base::Status RangeControl::perform(const SemanticRequest& request) {
    switch (request.action) {
    case SemanticAction::SetValue:
    case SemanticAction::Increment:
    case SemanticAction::Decrement: {
        if (dragging()) {
            // A pointer drag and an assistive technology's edit would interleave into one
            // incoherent automation record; the caller is refused rather than corrupting it.
            return semanticError(SemanticError::Refused, "a pointer drag owns this control");
        }
        // In the range the node advertises, which is the parameter's own units when it has them.
        float target = hasPlainRange() ? plain_.toNormalized(request.value) : request.value;
        if (request.action == SemanticAction::Increment) {
            target = value_ + effectiveStep();
        } else if (request.action == SemanticAction::Decrement) {
            target = value_ - effectiveStep();
        }
        target = snap(std::clamp(target, 0.0f, 1.0f));
        if (target == value_) {
            // setValueFromUser would return early, so opening a bracket here would put an empty
            // touch and release into the host's automation lane for a value that never moved.
            return base::Status::success();
        }
        // Not the Gesture guard: its destructor would end the gesture on a control the callback removed.
        const bool opened = !gesture_;
        if (opened) {
            beginGesture();
        }
        if (setValueFromUser(target) && opened) {
            endGesture();
        }
        return base::Status::success();
    }
    default:
        return onSemanticAction(request);
    }
}

base::Status RangeControl::onSemanticAction(const SemanticRequest& request) { return Element::perform(request); }

// ---- Knob ---------------------------------------------------------------------------------------

Knob::Knob(std::string title) {
    LayoutStyle s;
    s.direction = FlexDirection::Column;
    s.alignItems = Align::Center;
    s.gap = 2.0f;
    setLayout(s);
    titleLabel_ = &emplace<Label>(title, theme::kFontSmall, theme::kColorTextMuted);
    titleLabel_->setAlign(TextAlign::Center);
    face_ = &emplace<Element>();
    valueLabel_ = &emplace<Label>(std::string(), theme::kFontValue, theme::kColorText);
    // The knob reports the same text as its value, so a reader announcing it twice would be
    // reading the number and then reading it again.
    valueLabel_->setPresentational(true);
    valueLabel_->setAlign(TextAlign::Center);
    // These three tile the whole knob, so without this nothing a pointer does ever reaches the knob
    // itself: measured 2026-09-20 after EARTHQUAKE reported it - a hover on the face landed on the
    // face, which has no tooltip and paints nothing, so the help text never showed and the hover
    // highlight at the foot of Knob::paint could not light.
    titleLabel_->setPointerTransparent(true);
    face_->setPointerTransparent(true);
    valueLabel_->setPointerTransparent(true);
    applyDiameter();
    RangeControl::setTitle(title);
    onValueChanged();
}

void Knob::applyDiameter() {
    // The labels take a fixed width around the face, so changing value text never relayouts.
    face_->layoutStyle().width = diameter_;
    face_->layoutStyle().height = diameter_;
    if (titleWidth_ <= 0.0f && titleFits_) {
        // At least the diameter and 16 more, and the title's own width where its words are wider.
        titleLabel_->layoutStyle().width.reset();
        titleLabel_->layoutStyle().minWidth = diameter_ + 16.0f;
    } else {
        titleLabel_->layoutStyle().width = titleWidth_ > 0.0f ? titleWidth_ : diameter_ + 16.0f;
        titleLabel_->layoutStyle().minWidth.reset();
    }
    valueLabel_->layoutStyle().width = diameter_ + 16.0f;
}

void Knob::setDiameter(float dips) {
    diameter_ = std::max(dips, 8.0f);
    applyDiameter();
    requestLayout();
}

void Knob::setTitleWidth(float dips) {
    titleWidth_ = std::max(dips, 0.0f);
    applyDiameter();
    requestLayout();
}

void Knob::setTitleFits(bool fits) {
    titleFits_ = fits;
    applyDiameter();
    requestLayout();
}

void Knob::setTitle(std::string_view title) {
    RangeControl::setTitle(title);
    titleLabel_->setText(title);
}

void Knob::onValueChanged() { valueLabel_->setText(formattedValue()); }

Rect Knob::faceRect() const noexcept { return face_->bounds(); }

float Knob::dragDelta(const PointerEvent& event, Point dragStart) const noexcept {
    return (dragStart.y - event.position.y) + (event.position.x - dragStart.x) * 0.5f;
}

void Knob::paint(Painter& painter) {
    const Theme& t = theme();
    const Rect face = faceRect();
    if (face.isEmpty()) {
        return;
    }
    LookState look;
    look.value = value();
    look.origin = origin();
    look.steps = steps();
    look.hovered = hovered();
    look.pressed = dragging();
    look.focused = focused();
    look.enabled = enabled();
    look.seed = detail::lookSeed(lookKey(), face.size());
    if (detail::paintLook(*this, painter, LookPart::Knob, face, look, lookScratch_)) {
        return;
    }
    if (visual::active(t)) {
        visual::paintDial(painter, face, t, value(), origin(), hovered(), enabled(), arcScratch_);
        return;
    }
    const Point center = face.center();
    const float radius = face.width * 0.5f;
    const float trackRadius = radius - 3.0f;
    const float bodyRadius = radius - 8.0f;
    const float depth = detail::depthOf(t);
    // Body with a soft highlight from the top left, and with depth a cast shadow, a bevelled rim
    // and a bloom on the lit side, all scaled by the theme's metric.
    detail::dropShadow(painter, t, center, bodyRadius, depth);
    const Color raised = t.color(theme::kColorSurfaceRaised);
    const Color surface = t.color(theme::kColorSurface);
    Color lit = hovered() ? Color::lerp(raised, Color::white(), 0.08f) : raised;
    Color shaded = surface;
    if (depth > 0.0f) {
        // A face turned toward the light is lighter, and away from it darker, than a flat one.
        lit = Color::lerp(lit, t.color(theme::kColorBevelLight, Color::white()).withAlpha(1.0f), 0.18f * depth);
        shaded = Color::lerp(shaded, t.color(theme::kColorBevelDark, Color::black()).withAlpha(1.0f), 0.30f * depth);
    }
    painter.fillCircle(center, bodyRadius,
                       Paint::radial({center.x + detail::kLightDirection.x * bodyRadius * 0.4f, center.y + detail::kLightDirection.y * bodyRadius * 0.4f},
                                     bodyRadius * 1.6f, {{0.0f, lit}, {1.0f, shaded}}));
    StrokeStyle border;
    border.width = t.metric(theme::kMetricBorder, 1.0f);
    if (depth > 0.0f) {
        detail::specular(painter, t, center, bodyRadius, depth);
        detail::bevelRing(painter, t, center, bodyRadius, std::max(border.width * 2.4f, 2.2f), depth);
    } else {
        painter.strokeCircle(center, bodyRadius - border.width * 0.5f, border, t.color(theme::kColorBorder));
    }
    // Track and value arcs; the track outlined first when the theme asks for it, so that the track
    // covers all but the outline's edges.
    StrokeStyle arc;
    arc.width = 3.0f;
    arc.cap = LineCap::Round;
    arcScratch_.clear();
    arcScratch_.addArc(center, trackRadius, kKnobStart, kKnobSweep);
    if (const float outline = t.metric(theme::kMetricTrackOutline, 0.0f); outline > 0.0f) {
        StrokeStyle edge = arc;
        edge.width = arc.width + 2.0f * outline;
        painter.strokePath(arcScratch_, edge, t.color(theme::kColorBorder));
    }
    painter.strokePath(arcScratch_, arc, t.color(theme::kColorTrack));
    if (value() != origin()) {
        // From the origin to the value, either way round. Not drawn at the origin itself: a
        // zero-length arc with round caps would still paint a dot there.
        arcScratch_.clear();
        arcScratch_.addArc(center, trackRadius, kKnobStart + kKnobSweep * origin(), kKnobSweep * (value() - origin()));
        painter.strokePath(arcScratch_, arc, enabled() ? t.color(theme::kColorAccent) : t.color(theme::kColorTextMuted));
    }
    // Indicator: a drawn line, or with depth a groove cut into the face - a lip catching the light
    // along its far edge. The line itself stays in the text colour at every depth: drawn darker, as
    // it first was, it measured as little as 1.29:1 against the lit face in the dark theme, around
    // where the pointer lines up with the light, under the 3:1 a graphical object needs to be seen.
    const float angle = kKnobStart + kKnobSweep * value();
    const Point direction{std::cos(angle), std::sin(angle)};
    const Point from = center + direction * (bodyRadius * 0.45f);
    const Point to = center + direction * (bodyRadius - 4.0f);
    StrokeStyle pointer;
    pointer.width = 2.5f;
    pointer.cap = LineCap::Round;
    if (depth > 0.0f) {
        const Point lip{-detail::kLightDirection.x * 1.2f * depth, -detail::kLightDirection.y * 1.2f * depth};
        StrokeStyle edge = pointer;
        edge.width = pointer.width * 0.85f;
        painter.strokeLine(from + lip, to + lip, edge,
                           t.color(theme::kColorBevelLight, Color(1.0f, 1.0f, 1.0f, 0.22f)).scaledAlpha(depth));
    }
    painter.strokeLine(from, to, pointer, t.color(theme::kColorText));
}

void Knob::paintOverlay(Painter& painter) {
    if (!focused()) {
        return;
    }
    const Rect face = faceRect();
    StrokeStyle ring;
    ring.width = theme().metric(theme::kMetricFocusRing, 2.0f);
    painter.strokeCircle(face.center(), face.width * 0.5f + 1.0f, ring, theme().color(theme::kColorFocus));
}

void Knob::describe(SemanticNode& node) const {
    RangeControl::describe(node);
    node.role = SemanticRole::Knob;
}

// ---- Slider -------------------------------------------------------------------------------------

Slider::Slider(bool vertical) : vertical_(vertical) {
    if (vertical) {
        layoutStyle().width = 24.0f;
        layoutStyle().height = 120.0f;
    } else {
        layoutStyle().width = 140.0f;
        layoutStyle().height = 24.0f;
    }
}

Size Slider::measure(const BoxConstraints& constraints) {
    return layout::applySizeStyle(layout(), vertical_ ? Size{24.0f, 120.0f} : Size{140.0f, 24.0f}, constraints);
}

Rect Slider::trackRect() const noexcept {
    const Rect box = localBounds();
    if (vertical_) {
        return {(box.width - kTrackThickness) * 0.5f, kThumbRadius, kTrackThickness, std::max(box.height - 2.0f * kThumbRadius, 1.0f)};
    }
    return {kThumbRadius, (box.height - kTrackThickness) * 0.5f, std::max(box.width - 2.0f * kThumbRadius, 1.0f), kTrackThickness};
}

float Slider::valueAt(Point local) const noexcept {
    const Rect track = trackRect();
    if (vertical_) {
        return 1.0f - (local.y - track.y) / track.height;
    }
    return (local.x - track.x) / track.width;
}

float Slider::dragDelta(const PointerEvent& event, Point dragStart) const noexcept {
    return vertical_ ? dragStart.y - event.position.y : event.position.x - dragStart.x;
}

float Slider::dragExtent() const noexcept {
    const Rect track = trackRect();
    return vertical_ ? track.height : track.width;
}

bool Slider::onPointer(const PointerEvent& event) {
    // A press jumps to the pointer, then drags relative to that point.
    if (event.kind == PointerKind::Down && event.button == PointerButton::Primary && enabled() && event.clickCount < 2) {
        beginGesture();
        if (!setValueFromUser(valueAt(event.position))) {
            return true; // the callback removed the slider: the press is spent, and nothing of it is touched
        }
    }
    return RangeControl::onPointer(event);
}

void Slider::paint(Painter& painter) {
    const Theme& t = theme();
    LookState look;
    look.value = value();
    look.origin = origin();
    look.steps = steps();
    look.vertical = vertical_;
    look.hovered = hovered();
    look.pressed = dragging();
    look.focused = focused();
    look.enabled = enabled();
    look.seed = detail::lookSeed(lookKey(), size());
    if (detail::paintLook(*this, painter, LookPart::Slider, localBounds(), look, lookScratch_)) {
        return;
    }
    const Rect track = trackRect();
    const float radius = kTrackThickness * 0.5f;
    painter.fillRoundedRect({track, radius}, t.color(theme::kColorTrack));
    if (const float outline = t.metric(theme::kMetricTrackOutline, 0.0f); outline > 0.0f) {
        // Around the track, outside it, so the fill below keeps its width.
        StrokeStyle edge;
        edge.width = outline;
        painter.strokeRoundedRect({track.inset(-outline * 0.5f, -outline * 0.5f), radius + outline * 0.5f}, edge, t.color(theme::kColorBorder));
    }
    // From the origin to the value, whichever is higher; empty, and so not drawn, at the origin.
    const float low = std::min(origin(), value());
    const float high = std::max(origin(), value());
    Rect filled = track;
    if (vertical_) {
        filled.y = track.bottom() - track.height * high;
        filled.height = track.height * (high - low);
    } else {
        filled.x = track.x + track.width * low;
        filled.width = track.width * (high - low);
    }
    if (!filled.isEmpty()) {
        painter.fillRoundedRect({filled, radius}, enabled() ? t.color(theme::kColorAccent) : t.color(theme::kColorTextMuted));
    }
    const Point thumb = vertical_ ? Point{track.center().x, track.bottom() - track.height * value()}
                                  : Point{track.x + track.width * value(), track.center().y};
    if (visual::active(t)) {
        visual::paintGlow(painter, thumb, kThumbRadius + 3, t.color(theme::kColorAccent),
                          enabled() ? visual::boundedMetric(t, visual::token::glow, 0, 0, 1) : 0);
    }
    painter.fillCircle(thumb, kThumbRadius, hovered() || dragging() ? Color::white() : t.color(theme::kColorText));
    StrokeStyle border;
    border.width = 1.0f;
    painter.strokeCircle(thumb, kThumbRadius - 0.5f, border, t.color(theme::kColorBorder));
}

void Slider::paintOverlay(Painter& painter) {
    if (!focused()) {
        return;
    }
    StrokeStyle ring;
    ring.width = theme().metric(theme::kMetricFocusRing, 2.0f);
    painter.strokeRoundedRect({localBounds().inset(1.0f, 1.0f), 4.0f}, ring, theme().color(theme::kColorFocus));
}

} // namespace keel::ui
