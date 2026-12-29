// The flex layout: measuring, growing and shrinking with limits, gaps and padding, justification,
// alignment, absolute children, invisible children, and the settle loop.

#include <keel/testing/test.hpp>
#include <keel/ui/core/layout.hpp>
#include <keel/ui/core/scene.hpp>

#include <cmath>

using namespace keel;
using namespace keel::ui;

namespace {

/// An element with a fixed preferred size, like a label would report.
class Box final : public Element {
public:
    explicit Box(Size preferred) : preferred_(preferred) {}
    Size measure(const BoxConstraints& constraints) override {
        return layout::applySizeStyle(layout(), preferred_, constraints);
    }
    std::string_view typeName() const noexcept override { return "Box"; }

private:
    Size preferred_;
};

bool near(const Rect& a, const Rect& b, float tol = 0.01f) {
    return std::abs(a.x - b.x) <= tol && std::abs(a.y - b.y) <= tol && std::abs(a.width - b.width) <= tol &&
           std::abs(a.height - b.height) <= tol;
}

} // namespace

KEEL_TEST(ui_layout_row_measures_and_places_children) {
    Scene scene;
    scene.setSize({200.0f, 100.0f});
    Element& row = scene.root();
    LayoutStyle rs;
    rs.direction = FlexDirection::Row;
    rs.gap = 10.0f;
    rs.padding = Edges::uniform(5.0f);
    row.setLayout(rs);
    Box& a = row.emplace<Box>(Size{30.0f, 20.0f});
    Box& b = row.emplace<Box>(Size{40.0f, 50.0f});
    Box& c = row.emplace<Box>(Size{20.0f, 10.0f});
    scene.layoutIfNeeded();
    KEEL_CHECK(near(a.bounds(), Rect{5.0f, 5.0f, 30.0f, 20.0f}));
    KEEL_CHECK(near(b.bounds(), Rect{45.0f, 5.0f, 40.0f, 50.0f}));
    KEEL_CHECK(near(c.bounds(), Rect{95.0f, 5.0f, 20.0f, 10.0f}));
    // The container's content size: children plus gaps plus padding.
    const Size measured = layout::measureFlex(row, BoxConstraints::loose({1000.0f, 1000.0f}));
    KEEL_CHECK_NEAR(measured.width, 30.0f + 40.0f + 20.0f + 20.0f + 10.0f, 1e-4f);
    KEEL_CHECK_NEAR(measured.height, 50.0f + 10.0f, 1e-4f);
    KEEL_CHECK_EQ(scene.layoutCount(), std::uint64_t{1});
}

KEEL_TEST(ui_layout_grow_and_shrink_respect_limits) {
    Scene scene;
    scene.setSize({300.0f, 50.0f});
    Element& row = scene.root();
    Box& fixed = row.emplace<Box>(Size{50.0f, 10.0f});
    Box& grow1 = row.emplace<Box>(Size{10.0f, 10.0f});
    Box& grow2 = row.emplace<Box>(Size{10.0f, 10.0f});
    grow1.layoutStyle().grow = 1.0f;
    grow2.layoutStyle().grow = 3.0f;
    grow2.layoutStyle().maxWidth = 100.0f; // would get 180 unclamped
    scene.layoutIfNeeded();
    // Free space 230: grow2 clamps to 100 (+90), the rest (140) goes to grow1.
    KEEL_CHECK_NEAR(fixed.bounds().width, 50.0f, 1e-3f);
    KEEL_CHECK_NEAR(grow2.bounds().width, 100.0f, 1e-3f);
    KEEL_CHECK_NEAR(grow1.bounds().width, 150.0f, 1e-3f);
    KEEL_CHECK_NEAR(grow1.bounds().x, 50.0f, 1e-3f);
    KEEL_CHECK_NEAR(grow2.bounds().x, 200.0f, 1e-3f);

    // Shrinking: three 150-wide boxes in 300 px shrink by basis-weighted factors; a min holds.
    Scene tight;
    tight.setSize({300.0f, 50.0f});
    Box& s1 = tight.root().emplace<Box>(Size{150.0f, 10.0f});
    Box& s2 = tight.root().emplace<Box>(Size{150.0f, 10.0f});
    Box& s3 = tight.root().emplace<Box>(Size{150.0f, 10.0f});
    s3.layoutStyle().minWidth = 140.0f;
    tight.layoutIfNeeded();
    KEEL_CHECK_NEAR(s3.bounds().width, 140.0f, 1e-3f);
    KEEL_CHECK_NEAR(s1.bounds().width, 80.0f, 1e-3f);
    KEEL_CHECK_NEAR(s2.bounds().width, 80.0f, 1e-3f);
    KEEL_CHECK_NEAR(s3.bounds().right(), 300.0f, 1e-3f);
    // shrink 0 keeps its size even when overflowing.
    s1.layoutStyle().shrink = 0.0f;
    s1.requestLayout();
    tight.layoutIfNeeded();
    KEEL_CHECK_NEAR(s1.bounds().width, 150.0f, 1e-3f);
}

KEEL_TEST(ui_layout_justify_and_align) {
    Scene scene;
    scene.setSize({200.0f, 100.0f});
    Element& row = scene.root();
    Box& a = row.emplace<Box>(Size{20.0f, 20.0f});
    Box& b = row.emplace<Box>(Size{20.0f, 40.0f});
    const auto place = [&](Justify j, Align al) {
        LayoutStyle s;
        s.justify = j;
        s.alignItems = al;
        row.setLayout(s);
        scene.layoutIfNeeded();
    };
    place(Justify::Center, Align::Center);
    KEEL_CHECK_NEAR(a.bounds().x, 80.0f, 1e-3f);
    KEEL_CHECK_NEAR(b.bounds().x, 100.0f, 1e-3f);
    KEEL_CHECK_NEAR(a.bounds().y, 40.0f, 1e-3f);
    KEEL_CHECK_NEAR(b.bounds().y, 30.0f, 1e-3f);
    place(Justify::End, Align::End);
    KEEL_CHECK_NEAR(b.bounds().right(), 200.0f, 1e-3f);
    KEEL_CHECK_NEAR(a.bounds().bottom(), 100.0f, 1e-3f);
    place(Justify::SpaceBetween, Align::Stretch);
    KEEL_CHECK_NEAR(a.bounds().x, 0.0f, 1e-3f);
    KEEL_CHECK_NEAR(b.bounds().right(), 200.0f, 1e-3f);
    KEEL_CHECK_NEAR(a.bounds().height, 100.0f, 1e-3f); // stretched
    place(Justify::SpaceAround, Align::Start);
    KEEL_CHECK_NEAR(a.bounds().x, 40.0f, 1e-3f); // 160 free: 40 around each of two items
    KEEL_CHECK_NEAR(b.bounds().x, 140.0f, 1e-3f);
    place(Justify::SpaceEvenly, Align::Start);
    KEEL_CHECK_NEAR(a.bounds().x, 160.0f / 3.0f, 1e-3f);
    // alignSelf overrides the container and a fixed cross size is not stretched.
    LayoutStyle bs = b.layout();
    bs.alignSelf = Align::Center;
    b.setLayout(bs);
    place(Justify::Start, Align::Stretch);
    KEEL_CHECK_NEAR(a.bounds().height, 100.0f, 1e-3f);
    KEEL_CHECK_NEAR(b.bounds().y, 30.0f, 1e-3f);
    KEEL_CHECK_NEAR(b.bounds().height, 40.0f, 1e-3f);
}

KEEL_TEST(ui_layout_column_margins_absolute_and_hidden) {
    Scene scene;
    scene.setSize({100.0f, 300.0f});
    Element& column = scene.root();
    LayoutStyle cs;
    cs.direction = FlexDirection::Column;
    cs.alignItems = Align::Stretch;
    column.setLayout(cs);
    Box& a = column.emplace<Box>(Size{10.0f, 30.0f});
    a.layoutStyle().margin = Edges{5.0f, 10.0f, 5.0f, 0.0f};
    Box& hidden = column.emplace<Box>(Size{10.0f, 50.0f});
    hidden.setVisible(false);
    Box& b = column.emplace<Box>(Size{10.0f, 30.0f});
    Box& floating = column.emplace<Box>(Size{20.0f, 20.0f});
    floating.layoutStyle().position = Positioning::Absolute;
    floating.layoutStyle().offset = {60.0f, 200.0f};
    scene.layoutIfNeeded();
    KEEL_CHECK(near(a.bounds(), Rect{5.0f, 10.0f, 90.0f, 30.0f}));    // stretched minus margins
    KEEL_CHECK(near(b.bounds(), Rect{0.0f, 40.0f, 100.0f, 30.0f}));   // the hidden box took no space
    KEEL_CHECK(near(floating.bounds(), Rect{60.0f, 200.0f, 20.0f, 20.0f}));
    // Fixed sizes win over preferred sizes; min/max clamp the container's own measure.
    b.layoutStyle().height = 12.0f;
    b.layoutStyle().width = 33.0f;
    b.requestLayout();
    scene.layoutIfNeeded();
    KEEL_CHECK_NEAR(b.bounds().height, 12.0f, 1e-3f);
    KEEL_CHECK_NEAR(b.bounds().width, 33.0f, 1e-3f);
    LayoutStyle limited;
    limited.maxWidth = 50.0f;
    KEEL_CHECK_NEAR(layout::applySizeStyle(limited, {80.0f, 10.0f}, BoxConstraints::loose({1000.0f, 1000.0f})).width, 50.0f, 1e-6f);
    KEEL_CHECK_NEAR(layout::applySizeStyle(limited, {80.0f, 10.0f}, BoxConstraints::tight({20.0f, 20.0f})).width, 20.0f, 1e-6f);
}

KEEL_TEST(ui_layout_nested_containers_measure_through) {
    Scene scene;
    scene.setSize({400.0f, 200.0f});
    Element& row = scene.root();
    Element& panel = row.emplace<Element>();
    LayoutStyle ps;
    ps.direction = FlexDirection::Column;
    ps.padding = Edges::uniform(4.0f);
    ps.gap = 2.0f;
    panel.setLayout(ps);
    panel.emplace<Box>(Size{50.0f, 20.0f});
    panel.emplace<Box>(Size{70.0f, 20.0f});
    Box& filler = row.emplace<Box>(Size{10.0f, 10.0f});
    filler.layoutStyle().grow = 1.0f;
    scene.layoutIfNeeded();
    // The panel is content-sized: widest child plus padding, both children plus gap plus padding.
    KEEL_CHECK_NEAR(panel.bounds().width, 78.0f, 1e-3f);
    KEEL_CHECK_NEAR(panel.bounds().height, 50.0f, 1e-3f);
    KEEL_CHECK_NEAR(filler.bounds().width, 400.0f - 78.0f, 1e-3f);
    KEEL_CHECK_NEAR(panel.child(1).bounds().y, 26.0f, 1e-3f);
    KEEL_CHECK(panel.child(0).toScene({0.0f, 0.0f}) == Point(4.0f, 4.0f));
    KEEL_CHECK(panel.child(0).fromScene({4.0f, 4.0f}) == Point(0.0f, 0.0f));
    KEEL_CHECK(near(panel.contentBounds(), Rect{4.0f, 4.0f, 70.0f, 42.0f}));
}
