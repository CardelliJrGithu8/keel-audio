#include <keel/ui/core/layout.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace keel::ui::layout {

namespace {

struct Axes {
    bool row;
    [[nodiscard]] float main(Size s) const noexcept { return row ? s.width : s.height; }
    [[nodiscard]] float cross(Size s) const noexcept { return row ? s.height : s.width; }
    [[nodiscard]] float mainMargin(const Edges& e) const noexcept { return row ? e.horizontal() : e.vertical(); }
    [[nodiscard]] float crossMargin(const Edges& e) const noexcept { return row ? e.vertical() : e.horizontal(); }
    [[nodiscard]] float mainStart(const Edges& e) const noexcept { return row ? e.left : e.top; }
    [[nodiscard]] float crossStart(const Edges& e) const noexcept { return row ? e.top : e.left; }
    [[nodiscard]] Size size(float main, float cross) const noexcept { return row ? Size{main, cross} : Size{cross, main}; }
};

struct Item {
    Element* element = nullptr;
    float basis = 0.0f;
    float main = 0.0f;
    float cross = 0.0f;
    float minMain = 0.0f;
    float maxMain = BoxConstraints::kUnbounded;
    bool frozen = false;
};

float optionalOr(const std::optional<float>& v, float fallback) noexcept { return v.has_value() ? *v : fallback; }

/// The main-axis limits of a child's own style.
void mainLimits(const LayoutStyle& s, bool row, float& minMain, float& maxMain) noexcept {
    minMain = optionalOr(row ? s.minWidth : s.minHeight, 0.0f);
    maxMain = optionalOr(row ? s.maxWidth : s.maxHeight, BoxConstraints::kUnbounded);
    const std::optional<float>& fixed = row ? s.width : s.height;
    if (fixed.has_value()) {
        minMain = maxMain = *fixed;
    }
}

/// Measures the flow children of `container` into items; `innerCross` bounds the cross axis
/// (unbounded while measuring the container itself).
void collectItems(Element& container, const Axes& ax, float innerCross, std::vector<Item>& items) {
    items.clear();
    for (const std::unique_ptr<Element>& child : container.children()) {
        if (!child->visible() || child->layout().position != Positioning::Flow) {
            continue;
        }
        const LayoutStyle& s = child->layout();
        Item item;
        item.element = child.get();
        const float crossMax = std::max(innerCross - ax.crossMargin(s.margin), 0.0f);
        BoxConstraints c;
        if (ax.row) {
            c.maxHeight = crossMax;
        } else {
            c.maxWidth = crossMax;
        }
        const Size measured = child->measure(c);
        mainLimits(s, ax.row, item.minMain, item.maxMain);
        item.basis = std::clamp(optionalOr(s.basis, ax.main(measured)), item.minMain, item.maxMain);
        item.cross = ax.cross(measured);
        item.main = item.basis;
        items.push_back(item);
    }
}

} // namespace

Size applySizeStyle(const LayoutStyle& style, Size measured, const BoxConstraints& constraints) noexcept {
    float w = optionalOr(style.width, measured.width);
    float h = optionalOr(style.height, measured.height);
    w = std::clamp(w, optionalOr(style.minWidth, 0.0f), optionalOr(style.maxWidth, BoxConstraints::kUnbounded));
    h = std::clamp(h, optionalOr(style.minHeight, 0.0f), optionalOr(style.maxHeight, BoxConstraints::kUnbounded));
    return constraints.constrain({w, h});
}

Size measureFlex(Element& container, const BoxConstraints& constraints) {
    const LayoutStyle& s = container.layout();
    const Axes ax{s.direction == FlexDirection::Row};
    const float innerCrossMax = std::max((ax.row ? constraints.maxHeight : constraints.maxWidth) -
                                             (ax.row ? s.padding.vertical() : s.padding.horizontal()),
                                         0.0f);
    std::vector<Item> items;
    collectItems(container, ax, innerCrossMax, items);
    float totalMain = 0.0f;
    float maxCross = 0.0f;
    for (const Item& item : items) {
        const Edges& m = item.element->layout().margin;
        totalMain += item.basis + ax.mainMargin(m);
        maxCross = std::max(maxCross, item.cross + ax.crossMargin(m));
    }
    if (items.size() > 1) {
        totalMain += s.gap * static_cast<float>(items.size() - 1);
    }
    const Size content = ax.size(totalMain, maxCross);
    return {content.width + s.padding.horizontal(), content.height + s.padding.vertical()};
}

void layoutFlex(Element& container) {
    const LayoutStyle& s = container.layout();
    const Axes ax{s.direction == FlexDirection::Row};
    const Rect box = container.contentBounds();
    const float innerMain = ax.main(box.size());
    const float innerCross = ax.cross(box.size());

    // Absolutely positioned children first: they do not take part in the flow.
    for (const std::unique_ptr<Element>& child : container.children()) {
        if (!child->visible() || child->layout().position != Positioning::Absolute) {
            continue;
        }
        const LayoutStyle& cs = child->layout();
        const Size size = child->measure(BoxConstraints::loose(box.size()));
        child->setBounds({box.x + cs.offset.x + cs.margin.left, box.y + cs.offset.y + cs.margin.top, size.width, size.height});
    }

    std::vector<Item> items;
    collectItems(container, ax, innerCross, items);
    if (items.empty()) {
        return;
    }

    float used = s.gap * static_cast<float>(items.size() - 1);
    for (const Item& item : items) {
        used += item.basis + ax.mainMargin(item.element->layout().margin);
    }
    float free = innerMain - used;

    // Grow or shrink with freezing of items that hit their limits (at most a few passes).
    for (int pass = 0; pass < 8; ++pass) {
        float weight = 0.0f;
        for (const Item& item : items) {
            if (!item.frozen) {
                weight += free >= 0.0f ? item.element->layout().grow : item.element->layout().shrink * item.basis;
            }
        }
        if (std::abs(free) < 1.0e-3f || weight <= 0.0f) {
            break;
        }
        bool clamped = false;
        for (Item& item : items) {
            if (item.frozen) {
                continue;
            }
            const LayoutStyle& cs = item.element->layout();
            const float share = free >= 0.0f ? cs.grow / weight : (cs.shrink * item.basis) / weight;
            float target = item.basis + free * share;
            const float limited = std::clamp(target, item.minMain, item.maxMain);
            if (limited != target) {
                clamped = true;
                item.frozen = true;
                target = limited;
            }
            item.main = target;
        }
        // Recompute the free space from what the frozen items actually took.
        float total = s.gap * static_cast<float>(items.size() - 1);
        for (const Item& item : items) {
            total += item.main + ax.mainMargin(item.element->layout().margin);
        }
        free = innerMain - total;
        if (!clamped) {
            // Every item took its share; leftover only from rounding.
            for (Item& item : items) {
                item.frozen = true;
            }
            break;
        }
        // Unfrozen items get their basis back before the next distribution.
        for (Item& item : items) {
            if (!item.frozen) {
                item.main = item.basis;
            }
        }
        total = s.gap * static_cast<float>(items.size() - 1);
        for (const Item& item : items) {
            total += item.main + ax.mainMargin(item.element->layout().margin);
        }
        free = innerMain - total;
    }
    float leftover = innerMain;
    leftover -= s.gap * static_cast<float>(items.size() - 1);
    for (const Item& item : items) {
        leftover -= item.main + ax.mainMargin(item.element->layout().margin);
    }
    leftover = std::max(leftover, 0.0f);

    // Main-axis placement.
    float cursor = 0.0f;
    float between = s.gap;
    const float n = static_cast<float>(items.size());
    switch (s.justify) {
    case Justify::Start:
        break;
    case Justify::Center:
        cursor = leftover * 0.5f;
        break;
    case Justify::End:
        cursor = leftover;
        break;
    case Justify::SpaceBetween:
        if (items.size() > 1) {
            between += leftover / (n - 1.0f);
        }
        break;
    case Justify::SpaceAround:
        cursor = leftover / n * 0.5f;
        between += leftover / n;
        break;
    case Justify::SpaceEvenly:
        cursor = leftover / (n + 1.0f);
        between += leftover / (n + 1.0f);
        break;
    }

    for (Item& item : items) {
        const LayoutStyle& cs = item.element->layout();
        const Align align = cs.alignSelf.value_or(s.alignItems);
        const float crossAvail = std::max(innerCross - ax.crossMargin(cs.margin), 0.0f);
        float cross = item.cross;
        const std::optional<float>& fixedCross = ax.row ? cs.height : cs.width;
        if (align == Align::Stretch && !fixedCross.has_value()) {
            const float minCross = optionalOr(ax.row ? cs.minHeight : cs.minWidth, 0.0f);
            const float maxCross = optionalOr(ax.row ? cs.maxHeight : cs.maxWidth, BoxConstraints::kUnbounded);
            cross = std::clamp(crossAvail, minCross, maxCross);
        }
        float crossPos = 0.0f;
        switch (align) {
        case Align::Start:
        case Align::Stretch:
            break;
        case Align::Center:
            crossPos = (crossAvail - cross) * 0.5f;
            break;
        case Align::End:
            crossPos = crossAvail - cross;
            break;
        }
        const float mainPos = cursor + ax.mainStart(cs.margin);
        const float crossStart = crossPos + ax.crossStart(cs.margin);
        const Size size = ax.size(item.main, cross);
        const Point origin = ax.row ? Point{box.x + mainPos, box.y + crossStart} : Point{box.x + crossStart, box.y + mainPos};
        item.element->setBounds({origin.x, origin.y, size.width, size.height});
        cursor += item.main + ax.mainMargin(cs.margin) + between;
    }
}

} // namespace keel::ui::layout
