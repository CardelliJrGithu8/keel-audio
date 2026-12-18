#include <keel/ui/widgets/dropdown.hpp>

#include <keel/ui/core/layout.hpp>
#include <keel/ui/core/scene.hpp>

#include "widget_paint.hpp"

#include <algorithm>

namespace keel::ui {

namespace {

const std::string kNoText;

} // namespace

Dropdown::Dropdown(std::vector<std::string> options, std::size_t selected) : options_(std::move(options)) {
    setFocusable(true);
    setCursor(Cursor::Hand);
    title_ = &emplace<Label>(std::string(), theme::kFontSmall, theme::kColorTextMuted);
    title_->setAlign(TextAlign::Center);
    title_->setVisible(false);
    title_->setPointerTransparent(true); // the control's own caption, not a target of its own
    selected_ = options_.empty() ? 0 : std::min(selected, options_.size() - 1);
}

void Dropdown::setOptions(std::vector<std::string> options) {
    options_ = std::move(options);
    selected_ = options_.empty() ? 0 : std::min(selected_, options_.size() - 1);
    shapedIndex_ = static_cast<std::size_t>(-1);
    advances_.clear();
    requestLayout();
    requestPaint();
}

void Dropdown::setSelected(std::size_t index) {
    const std::size_t clamped = options_.empty() ? 0 : std::min(index, options_.size() - 1);
    if (clamped == selected_) {
        return;
    }
    selected_ = clamped;
    requestPaint();
}

void Dropdown::selectFromUser(std::size_t index) {
    const std::size_t before = selected_;
    setSelected(index);
    if (selected_ != before && onChange_) {
        // A copy is called, and it is the last thing done here. A product may destroy this dropdown
        // from inside its callback, and the callback is this dropdown's own member: called in place,
        // the product's closure was freed under its feet and whatever it captured was read from freed
        // memory for the rest of the call. The sanitizer leg found that on 2026-11-12, in the first
        // version of the fix that made the callback this function's last act; the four compiler legs
        // had passed it.
        const std::function<void(std::size_t)> callback = onChange_;
        callback(selected_);
    }
}

const std::string& Dropdown::selectedText() const noexcept { return selected_ < options_.size() ? options_[selected_] : kNoText; }

void Dropdown::setTitle(std::string_view title) {
    title_->setText(title);
    title_->setVisible(!title.empty());
    requestLayout();
}

// ---- the popup ---------------------------------------------------------------------------------

void Dropdown::open() {
    Scene* s = scene();
    if (s == nullptr || options_.empty() || !enabled()) {
        return;
    }
    if (popup_ == nullptr) {
        // Under the scene root so it covers the whole editor; created once, then shown and hidden
        // (an element is never destroyed from inside its own event).
        popup_ = &s->root().emplace<Popup>();
        popup_->content().layoutStyle().padding = Edges::uniform(4.0f);
        menu_ = &popup_->content().emplace<Menu>();
        menu_->layoutStyle().grow = 1.0f;
        // The list closes and the focus returns first; the product's onChange is the last thing
        // this does, because a product may rebuild the panel this dropdown sits in from inside it
        // (a dropdown that picks an algorithm or a page is the commonest reason a panel is
        // rebuilt). Until 2026-11-12 the order was the other way round, and close() then ran on a
        // dropdown that had been destroyed (found by reading, in the review's second pass).
        menu_->setOnActivate([this](std::size_t index) {
            close();
            selectFromUser(index);
        });
        menu_->setOnDismiss([this] { close(); });
        popup_->setOnClose([this] {
            if (Scene* sc = scene()) {
                sc->setFocus(this);
            }
        });
        popup_->setOnDetached([this] {
            popup_ = nullptr;
            menu_ = nullptr;
        });
    }
    // This popup is a scene-root sibling, so carry the initiating control's appearance across.
    popup_->setThemeOverride(theme());
    std::vector<MenuItem> items;
    items.reserve(options_.size());
    for (std::size_t i = 0; i < options_.size(); ++i) {
        MenuItem item;
        item.text = options_[i];
        item.checked = i == selected_;
        items.push_back(std::move(item));
    }
    menu_->setItems(std::move(items));
    menu_->setHighlighted(selected_);
    const Size menuSize = menu_->measure(BoxConstraints::loose(s->size()));
    popup_->setContentSize({std::max(menuSize.width + 8.0f, bounds().width), menuSize.height + 8.0f});
    const Rect box = boxRect();
    const Point origin = toScene({box.x, box.y});
    popup_->setAnchor({origin.x, origin.y, box.width, box.height});
    popup_->openFor(*this);
    s->setFocus(menu_);
}

void Dropdown::close() {
    if (popup_ != nullptr) {
        popup_->close();
    }
}

// ---- geometry and text -------------------------------------------------------------------------

float Dropdown::controlHeight() const noexcept { return theme().metric(theme::kMetricControlHeight, 24.0f); }

float Dropdown::titleHeight() const noexcept {
    if (!title_->visible()) {
        return 0.0f;
    }
    return title_->measure(BoxConstraints::loose({1.0e6f, 1.0e6f})).height + 2.0f;
}

Rect Dropdown::boxRect() const noexcept {
    const float top = titleHeight();
    return {0.0f, top, bounds().width, std::max(bounds().height - top, 1.0f)};
}

text::FontSpec Dropdown::fontSpec() const {
    const ThemeFont& font = theme().font(theme::kFontLabel);
    if (scene() != nullptr) return scene()->resolveFont(font);
    text::FontSpec spec;
    spec.sizePx = font.sizePx;
    spec.weight = font.weight;
    if (text::FontLibrary* library = fonts()) {
        const auto id = library->defaultFont();
        spec.font = id.ok() ? id.value() : text::kNoFont;
    }
    return spec;
}

void Dropdown::ensureShaped() {
    text::FontLibrary* library = fonts();
    if (library == nullptr) {
        return;
    }
    const text::FontSpec spec = fontSpec();
    if (spec.font == text::kNoFont) {
        return;
    }
    if (!metricsReady_) {
        metrics_ = library->metrics(spec);
        metricsReady_ = true;
    }
    if (shapedIndex_ != selected_) {
        advance_ = text::layoutLine(*library, spec, selectedText(), {0.0f, 0.0f}, run_, scratch_);
        shapedIndex_ = selected_;
    }
}

float Dropdown::maxAdvance() {
    text::FontLibrary* library = fonts();
    if (library == nullptr) {
        float widest = 0.0f;
        for (const std::string& option : options_) {
            widest = std::max(widest, static_cast<float>(option.size()) * 7.0f);
        }
        return widest;
    }
    if (advances_.size() != options_.size()) {
        const text::FontSpec spec = fontSpec();
        advances_.clear();
        GlyphRun run;
        for (const std::string& option : options_) {
            advances_.push_back(spec.font == text::kNoFont ? static_cast<float>(option.size()) * 7.0f
                                                           : text::layoutLine(*library, spec, option, {0.0f, 0.0f}, run, scratch_));
        }
    }
    float widest = 0.0f;
    for (const float a : advances_) {
        widest = std::max(widest, a);
    }
    return widest;
}

// ---- element -----------------------------------------------------------------------------------

Size Dropdown::measure(const BoxConstraints& constraints) {
    const float titleWidth = title_->visible() ? title_->measure(BoxConstraints::loose({1.0e6f, 1.0e6f})).width : 0.0f;
    const float width = std::max({kMinWidth, maxAdvance() + 2.0f * kPadX + kChevronWidth, titleWidth});
    return layout::applySizeStyle(layout(), Size{width, titleHeight() + controlHeight()}, constraints);
}

void Dropdown::layoutChildren() {
    if (title_->visible()) {
        const float h = titleHeight() - 2.0f;
        title_->setBounds({0.0f, 0.0f, bounds().width, h});
    }
}

void Dropdown::paint(Painter& painter) {
    const Theme& t = theme();
    const Rect box = boxRect();
    LookState look;
    look.hovered = hovered();
    look.pressed = pressed();
    look.open = isOpen();
    look.focused = focused();
    look.enabled = enabled();
    look.seed = detail::lookSeed(title_->text(), box.size());
    if (!detail::paintLook(*this, painter, LookPart::Dropdown, box, look, lookScratch_)) {
        const float radius = t.metric(theme::kMetricRadius, 6.0f);
        const RoundedRect shape{box, radius};
        Color fill = t.color(theme::kColorSurfaceRaised);
        if (!enabled()) {
            fill = fill.scaledAlpha(0.5f);
        }
        painter.fillRoundedRect(shape, fill);
        if (pressed() || isOpen()) {
            painter.fillRoundedRect(shape, t.color(theme::kColorPressed));
        } else if (hovered()) {
            painter.fillRoundedRect(shape, t.color(theme::kColorHover));
        }
        StrokeStyle stroke;
        stroke.width = t.metric(theme::kMetricBorder, 1.0f);
        painter.strokeRoundedRect({box.inset(stroke.width * 0.5f, stroke.width * 0.5f), radius}, stroke, t.color(theme::kColorBorder));
        // The chevron.
        StrokeStyle mark;
        mark.width = 1.5f;
        mark.cap = LineCap::Round;
        const float cx = box.right() - kChevronWidth * 0.5f - 2.0f;
        const float cy = box.y + box.height * 0.5f;
        const Color muted = t.color(theme::kColorTextMuted);
        painter.strokeLine({cx - 4.0f, cy - 2.0f}, {cx, cy + 2.0f}, mark, muted);
        painter.strokeLine({cx, cy + 2.0f}, {cx + 4.0f, cy - 2.0f}, mark, muted);
    }
    ensureShaped();
    if (!run_.glyphs.empty()) {
        painter.save();
        painter.clipRect({box.x, box.y, std::max(box.width - kChevronWidth - kPadX, 1.0f), box.height});
        const float baseline = box.y + (box.height - (metrics_.ascent + metrics_.descent)) * 0.5f + metrics_.ascent;
        painter.translate(box.x + kPadX, baseline);
        painter.drawGlyphs(run_, t.color(enabled() ? theme::kColorText : theme::kColorTextMuted));
        painter.restore();
    }
}

void Dropdown::paintOverlay(Painter& painter) {
    detail::focusRing(painter, *this, RoundedRect{boxRect(), theme().metric(theme::kMetricRadius, 6.0f)});
}

bool Dropdown::onPointer(const PointerEvent& event) {
    switch (event.kind) {
    case PointerKind::Down:
        if (event.button != PointerButton::Primary || !enabled()) {
            return false;
        }
        if (isOpen()) {
            close();
        } else {
            open();
        }
        return true;
    case PointerKind::Wheel: {
        if (!enabled() || options_.empty()) {
            return false;
        }
        if (event.wheelY < 0.0f && selected_ + 1 < options_.size()) {
            selectFromUser(selected_ + 1);
        } else if (event.wheelY > 0.0f && selected_ > 0) {
            selectFromUser(selected_ - 1);
        }
        return true;
    }
    default:
        return false;
    }
}

bool Dropdown::onKey(const KeyEvent& event) {
    if (event.kind != KeyKind::Down || !enabled()) {
        return false;
    }
    switch (event.key) {
    case Key::Space:
    case Key::Enter:
        if (!event.repeat) {
            open();
        }
        return true;
    case Key::Down:
    case Key::Right:
        if (selected_ + 1 < options_.size()) {
            selectFromUser(selected_ + 1);
        }
        return true;
    case Key::Up:
    case Key::Left:
        if (selected_ > 0) {
            selectFromUser(selected_ - 1);
        }
        return true;
    case Key::Home:
        selectFromUser(0);
        return true;
    case Key::End:
        if (!options_.empty()) {
            selectFromUser(options_.size() - 1);
        }
        return true;
    default:
        return false;
    }
}

void Dropdown::onHoverChanged(bool hovered) {
    static_cast<void>(hovered);
    requestPaint();
}

void Dropdown::onThemeChanged() {
    if (popup_ != nullptr) {
        popup_->setThemeOverride(theme());
    }
    shapedIndex_ = static_cast<std::size_t>(-1);
    metricsReady_ = false;
    advances_.clear();
    requestLayout();
}

void Dropdown::onAttached() {
    shapedIndex_ = static_cast<std::size_t>(-1);
    metricsReady_ = false;
    advances_.clear();
}

void Dropdown::onDetached() {
    if (popup_ != nullptr) {
        // The popup stays under the root, inert, until the root drops it.
        popup_->setOnClose({});
        popup_->setOnDetached({});
        popup_->close();
        if (menu_ != nullptr) {
            menu_->setOnActivate({});
            menu_->setOnDismiss({});
        }
        popup_ = nullptr;
        menu_ = nullptr;
    }
}

void Dropdown::describe(SemanticNode& node) const {
    node.role = SemanticRole::ComboBox;
    node.name = title_->text();
    node.value = selectedText();
    node.expanded = isOpen();
    node.itemCount = static_cast<std::uint32_t>(options_.size());
    node.selectedItem = static_cast<std::uint32_t>(selected_);
    if (enabled()) {
        node.actions.add(isOpen() ? SemanticAction::Collapse : SemanticAction::Expand);
        node.actions.add(SemanticAction::Select);
    }
}

base::Status Dropdown::perform(const SemanticRequest& request) {
    if (!enabled()) {
        return semanticError(SemanticError::Refused, "the dropdown is disabled");
    }
    switch (request.action) {
    case SemanticAction::Expand:
        open();
        return base::Status::success();
    case SemanticAction::Collapse:
    case SemanticAction::Dismiss:
        close();
        return base::Status::success();
    case SemanticAction::Select:
        if (request.item >= options_.size()) {
            return semanticError(SemanticError::Refused, "there is no such option");
        }
        // The same call the list makes when the person clicks a row, so the product's own change
        // handler runs and the popup closes the way it does for everyone else.
        selectFromUser(static_cast<std::size_t>(request.item));
        return base::Status::success();
    default:
        return Element::perform(request);
    }
}

} // namespace keel::ui
