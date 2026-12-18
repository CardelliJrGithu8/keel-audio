#include <keel/ui/widgets/popup.hpp>

#include <keel/ui/core/scene.hpp>

#include <algorithm>

namespace keel::ui {

Popup::Popup() {
    layoutStyle().position = Positioning::Absolute;
    setFocusable(true);
    // The pointer was already contained - a popup swallows every press that misses its panel - but
    // the keyboard was not: Tab walked straight out into the content behind the scrim. A scope
    // makes the two agree. Sheet and every dropdown's list inherit it.
    setFocusScope(FocusScope::Modal);
    setVisible(false);
    panel_ = &emplace<Panel>();
    panel_->setId("popup");
    panel_->setBorder(true);
    panel_->setPopupFrame(true);
    LayoutStyle ps;
    ps.position = Positioning::Absolute;
    ps.direction = FlexDirection::Column;
    ps.alignItems = Align::Stretch;
    ps.padding = Edges::uniform(12.0f);
    ps.gap = 8.0f;
    panel_->setLayout(ps);
}

void Popup::setContentSize(Size size) {
    contentSize_ = {std::max(size.width, 40.0f), std::max(size.height, 40.0f)};
    requestLayout();
}

void Popup::setAnchor(const Rect& sceneRect) {
    if (anchor_.has_value() && *anchor_ == sceneRect) {
        return;
    }
    anchor_ = sceneRect;
    requestLayout();
}

void Popup::clearAnchor() {
    if (!anchor_.has_value()) {
        return;
    }
    anchor_.reset();
    requestLayout();
}

void Popup::setScrim(bool scrim) {
    if (scrim == scrim_) {
        return;
    }
    scrim_ = scrim;
    requestPaint();
}

void Popup::open() { openWithOpener(nullptr); }

void Popup::openFor(const Element& opener) { openWithOpener(&opener); }

void Popup::openWithOpener(const Element* opener) {
    if (!visible()) {
        setVisible(true);
        requestLayout();
    }
    if (Scene* s = scene()) {
        s->setModalCollapseOpener(*this, opener);
        const Element* focused = s->focused();
        if (focused == nullptr || (focused != this && !isAncestorOf(*focused))) {
            s->setFocus(this);
        }
    }
}

void Popup::close() {
    if (!visible()) {
        return;
    }
    setVisible(false);
    if (Scene* s = scene()) {
        // A hidden element keeps no focus; the owner's onClose may place it.
        const Element* focused = s->focused();
        if (focused != nullptr && (focused == this || isAncestorOf(*focused))) {
            s->setFocus(nullptr);
        }
    }
    if (onClose_) {
        const Callback callback = onClose_; // a copy: the owner may take the callback back from inside it
        callback();
    }
}

Size Popup::measure(const BoxConstraints& constraints) {
    // The popup covers its parent: the parent's whole box, padding included.
    if (Element* p = parent()) {
        const Edges& padding = p->layout().padding;
        layoutStyle().offset = {-padding.left, -padding.top};
        return p->size();
    }
    return constraints.constrain(contentSize_);
}

void Popup::layoutChildren() {
    const Rect box = localBounds();
    LayoutStyle& style = panel_->layoutStyle();
    if (anchor_.has_value()) {
        const float width = std::clamp(contentSize_.width, 40.0f, std::max(box.width - 2.0f * kEdge, 40.0f));
        const float height = std::clamp(contentSize_.height, 40.0f, std::max(box.height - 2.0f * kEdge, 40.0f));
        const Point origin = toScene({0.0f, 0.0f});
        const Rect a{anchor_->x - origin.x, anchor_->y - origin.y, anchor_->width, anchor_->height};
        const float x = std::clamp(a.x, kEdge, std::max(box.width - width - kEdge, kEdge));
        float y = a.bottom() + kGap;
        if (y + height > box.height - kEdge) {
            y = a.y - kGap - height; // no room below: above the anchor
            if (y < kEdge) {
                y = std::max(box.height - height - kEdge, kEdge);
            }
        }
        style.offset = {x, y};
        style.width = width;
        style.height = height;
    } else {
        const float width = std::clamp(contentSize_.width, 40.0f, std::max(box.width - 2.0f * kMargin, 40.0f));
        const float height = std::clamp(contentSize_.height, 40.0f, std::max(box.height - 2.0f * kMargin, 40.0f));
        style.offset = {std::max((box.width - width) * 0.5f, 0.0f), std::max((box.height - height) * 0.5f, 0.0f)};
        style.width = width;
        style.height = height;
    }
    Element::layoutChildren();
}

void Popup::paint(Painter& painter) {
    if (scrim_) {
        painter.fillRect(localBounds(), theme().color(theme::kColorScrim, Color(0.0f, 0.0f, 0.0f, 0.35f)));
    }
}

bool Popup::onPointer(const PointerEvent& event) {
    if (event.kind == PointerKind::Enter || event.kind == PointerKind::Leave) {
        return false;
    }
    if (event.kind == PointerKind::Down && !panel_->bounds().contains(event.position)) {
        close();
    }
    return true; // nothing under the popup reacts while it is up
}

bool Popup::onKey(const KeyEvent& event) {
    if (event.kind == KeyKind::Down && event.key == Key::Escape) {
        close();
        return true;
    }
    return false;
}

void Popup::onDetached() {
    if (onDetached_) {
        onDetached_();
    }
}

void Popup::describe(SemanticNode& node) const {
    node.role = SemanticRole::Group;
    node.name = "Popup";
    node.expanded = isOpen();
    if (isOpen()) {
        node.actions.add(SemanticAction::Dismiss);
    }
}

base::Status Popup::perform(const SemanticRequest& request) {
    if (request.action != SemanticAction::Dismiss) {
        return Element::perform(request);
    }
    // Escape by another name, and it takes the same route, so whoever owns the popup gets its
    // close callback and puts the focus back where it belongs.
    close();
    return base::Status::success();
}

} // namespace keel::ui
