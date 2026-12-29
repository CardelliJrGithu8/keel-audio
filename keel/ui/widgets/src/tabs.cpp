#include <keel/ui/widgets/tabs.hpp>

#include <keel/ui/core/scene.hpp>
#include <keel/ui/widgets/label.hpp>

#include "widget_paint.hpp"

#include <algorithm>

namespace keel::ui {

/// One title in the strip: a label with the selected mark under it.
class Tabs::TabButton final : public Element {
public:
    TabButton(Tabs& owner, std::size_t index, std::string_view title) : owner_(&owner), index_(index) {
        setFocusable(true);
        setCursor(Cursor::Hand);
        LayoutStyle s;
        s.alignItems = Align::Center;
        s.padding = Edges{12.0f, 5.0f, 12.0f, 7.0f};
        setLayout(s);
        layoutStyle().minHeight = theme().metric(theme::kMetricControlHeight, 24.0f) + 4.0f;
        label_ = &emplace<Label>(std::string(title), theme::kFontLabel, theme::kColorTextMuted);
        label_->setPresentational(true); // the tab already reports this text as its name
        label_->setPointerTransparent(true); // and a click or a hover on the word is one on the tab
    }
    void setSelected(bool selected) {
        if (selected == selected_) {
            return;
        }
        selected_ = selected;
        label_->setColor(selected ? theme::kColorText : theme::kColorTextMuted);
        requestPaint();
    }
    [[nodiscard]] const std::string& title() const noexcept { return label_->text(); }

    void paint(Painter& painter) override {
        const Theme& t = theme();
        const Rect box = localBounds();
        LookState look;
        look.checked = selected_;
        look.hovered = hovered();
        look.focused = focused();
        look.enabled = enabled();
        look.index = static_cast<std::uint32_t>(index_);
        look.count = static_cast<std::uint32_t>(owner_->buttons_.size());
        look.seed = detail::lookSeed(label_->text(), size());
        if (detail::paintLook(*this, painter, LookPart::Tab, box, look, lookScratch_)) {
            return;
        }
        const float radius = t.metric(theme::kMetricRadius, 6.0f);
        if (selected_) {
            painter.fillRoundedRect({box, radius}, t.color(theme::kColorSurfaceRaised));
        } else if (hovered() && enabled()) {
            painter.fillRoundedRect({box, radius}, t.color(theme::kColorHover));
        }
        if (selected_) {
            painter.fillRect({box.x + 6.0f, box.bottom() - 2.0f, std::max(box.width - 12.0f, 1.0f), 2.0f}, t.color(theme::kColorAccent));
        }
    }
    void paintOverlay(Painter& painter) override {
        detail::focusRing(painter, *this, RoundedRect{localBounds(), theme().metric(theme::kMetricRadius, 6.0f)});
    }
    bool onPointer(const PointerEvent& event) override {
        if (event.kind == PointerKind::Down && event.button == PointerButton::Primary && enabled()) {
            owner_->selectFromUser(index_);
            return true;
        }
        return event.kind == PointerKind::Up && event.button == PointerButton::Primary;
    }
    bool onKey(const KeyEvent& event) override {
        if (event.kind == KeyKind::Down && !event.repeat && (event.key == Key::Space || event.key == Key::Enter)) {
            owner_->selectFromUser(index_);
            return true;
        }
        return false;
    }
    void onHoverChanged(bool hovered) override {
        static_cast<void>(hovered);
        requestPaint();
    }
    void onThemeChanged() override { layoutStyle().minHeight = theme().metric(theme::kMetricControlHeight, 24.0f) + 4.0f; }
    void describe(SemanticNode& node) const override {
        node.role = SemanticRole::Tab;
        node.name = label_->text();
        node.checked = selected_;
        node.selected = selected_;
        if (enabled()) {
            node.actions.add(SemanticAction::Select).add(SemanticAction::Invoke);
        }
    }
    base::Status perform(const SemanticRequest& request) override {
        if (request.action != SemanticAction::Select && request.action != SemanticAction::Invoke) {
            return Element::perform(request);
        }
        owner_->selectFromUser(index_); // the same call the click makes
        return base::Status::success();
    }
    [[nodiscard]] std::string_view typeName() const noexcept override { return "TabButton"; }

private:
    Tabs* owner_;
    std::size_t index_;
    Label* label_;
    bool selected_ = false;
    LookScratch lookScratch_; ///< the paths a look records the tab into
};

Tabs::Tabs() {
    LayoutStyle s;
    s.direction = FlexDirection::Column;
    s.alignItems = Align::Stretch;
    setLayout(s);
    strip_ = &emplace<Element>();
    strip_->setId("tabs-strip");
    strip_->layoutStyle().gap = 2.0f;
    strip_->layoutStyle().alignItems = Align::End;
    pageHost_ = &emplace<Element>();
    pageHost_->setId("tabs-pages");
    LayoutStyle ps;
    ps.direction = FlexDirection::Column;
    ps.alignItems = Align::Stretch;
    ps.grow = 1.0f;
    ps.padding = Edges{0.0f, 8.0f, 0.0f, 0.0f};
    pageHost_->setLayout(ps);
}

Element& Tabs::addTab(std::string_view title) {
    TabButton& button = strip_->emplace<TabButton>(*this, pages_.size(), title);
    buttons_.push_back(&button);
    titles_.emplace_back(title);
    Element& page = pageHost_->emplace<Element>();
    LayoutStyle ps;
    ps.direction = FlexDirection::Column;
    ps.alignItems = Align::Stretch;
    ps.grow = 1.0f;
    page.setLayout(ps);
    pages_.push_back(&page);
    apply();
    return page;
}

Element& Tabs::tabButton(std::size_t index) noexcept { return *buttons_[index]; }

void Tabs::setSelected(std::size_t index) {
    const std::size_t clamped = pages_.empty() ? 0 : std::min(index, pages_.size() - 1);
    if (clamped == selected_ && !pages_.empty() && pages_[clamped]->visible()) {
        return;
    }
    selected_ = clamped;
    apply();
}

void Tabs::selectFromUser(std::size_t index) {
    const std::size_t before = selected_;
    setSelected(index);
    if (selected_ != before && onChange_) {
        onChange_(selected_);
    }
}

void Tabs::apply() {
    for (std::size_t i = 0; i < pages_.size(); ++i) {
        pages_[i]->setVisible(i == selected_);
        buttons_[i]->setSelected(i == selected_);
    }
    requestLayout();
}

std::size_t Tabs::focusedTab() const noexcept {
    const Scene* s = scene();
    const Element* focused = s != nullptr ? s->focused() : nullptr;
    for (std::size_t i = 0; i < buttons_.size(); ++i) {
        if (buttons_[i] == focused) {
            return i;
        }
    }
    return buttons_.size();
}

bool Tabs::onKey(const KeyEvent& event) {
    // The arrows, Home and End move along the strip when a title has the focus.
    if (event.kind != KeyKind::Down || pages_.empty()) {
        return false;
    }
    const std::size_t from = focusedTab();
    if (from >= buttons_.size()) {
        return false;
    }
    std::size_t to = from;
    switch (event.key) {
    case Key::Left:
        to = from > 0 ? from - 1 : 0;
        break;
    case Key::Right:
        to = std::min(from + 1, buttons_.size() - 1);
        break;
    case Key::Home:
        to = 0;
        break;
    case Key::End:
        to = buttons_.size() - 1;
        break;
    default:
        return false;
    }
    selectFromUser(to);
    if (Scene* s = scene()) {
        s->setFocus(buttons_[to]);
    }
    return true;
}

void Tabs::describe(SemanticNode& node) const {
    node.role = SemanticRole::Group;
    node.name = "Tabs";
}

} // namespace keel::ui
