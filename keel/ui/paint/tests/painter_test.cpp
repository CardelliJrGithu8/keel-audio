// Painter recording: resolved transforms and clips, culling, layers, pooled path storage, and
// allocation-free steady-state recording.

#include <keel/base/rt_guard.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/paint/painter.hpp>

#include <limits>
#include <numbers>

using namespace keel;
using namespace keel::ui;

namespace {

const Rect kBounds{0.0f, 0.0f, 200.0f, 100.0f};

} // namespace

KEEL_TEST(ui_painter_records_resolved_state) {
    DisplayList list;
    Painter p(list, kBounds);
    p.fillRect({10.0f, 10.0f, 20.0f, 20.0f}, Color::white());
    p.save();
    p.translate(50.0f, 0.0f);
    p.scale(2.0f);
    p.clipRect({0.0f, 0.0f, 30.0f, 30.0f}); // local: becomes (50, 0, 60, 60) in list space
    p.fillRect({0.0f, 0.0f, 100.0f, 100.0f}, Color::black());
    p.restore();
    p.fillRect({0.0f, 0.0f, 5.0f, 5.0f}, Color::white());

    KEEL_REQUIRE_EQ(list.size(), std::size_t{3});
    const auto cmds = list.commands();
    KEEL_CHECK(cmds[0].kind == CommandKind::FillRect);
    KEEL_CHECK(list.transforms()[cmds[0].transform].isIdentity());
    KEEL_CHECK(cmds[0].clip == kBounds);
    const Transform& t1 = list.transforms()[cmds[1].transform];
    KEEL_CHECK(t1 == Transform(2.0f, 0.0f, 0.0f, 2.0f, 50.0f, 0.0f));
    KEEL_CHECK(cmds[1].clip == Rect(50.0f, 0.0f, 60.0f, 60.0f));
    KEEL_CHECK(cmds[2].clip == kBounds);
    KEEL_CHECK_EQ(cmds[2].transform, cmds[0].transform); // the outer level keeps its index across save/restore
    KEEL_CHECK_EQ(list.transforms().size(), std::size_t{2});
    KEEL_CHECK(list.rects()[cmds[1].geometry] == Rect(0.0f, 0.0f, 100.0f, 100.0f));
    KEEL_CHECK(list.contentBounds() == Rect(0.0f, 0.0f, 110.0f, 60.0f));
}

KEEL_TEST(ui_painter_culls_outside_clip) {
    DisplayList list;
    Painter p(list, kBounds);
    p.fillRect({300.0f, 0.0f, 10.0f, 10.0f}, Color::white()); // right of the bounds
    p.fillCircle({-50.0f, 50.0f}, 10.0f, Color::white());     // left of the bounds
    p.fillRect({10.0f, 10.0f, 0.0f, 5.0f}, Color::white());   // empty
    p.fillRect({10.0f, 10.0f, 5.0f, 5.0f}, Color::transparent());
    p.save();
    p.clipRect({0.0f, 0.0f, 10.0f, 10.0f});
    p.clipRect({20.0f, 20.0f, 10.0f, 10.0f}); // disjoint clips: nothing visible
    p.fillRect({0.0f, 0.0f, 100.0f, 100.0f}, Color::white());
    KEEL_CHECK(p.isClippedOut({0.0f, 0.0f, 100.0f, 100.0f}));
    p.restore();
    KEEL_CHECK(list.empty());
    KEEL_CHECK_EQ(p.droppedCommands(), 3u);
    p.fillRect({190.0f, 90.0f, 50.0f, 50.0f}, Color::white()); // partly inside
    KEEL_CHECK_EQ(list.size(), std::size_t{1});
}

KEEL_TEST(ui_painter_paths_and_strokes) {
    DisplayList list;
    Painter p(list, kBounds);
    Path star;
    star.moveTo({50.0f, 10.0f}).lineTo({61.0f, 40.0f}).lineTo({30.0f, 22.0f}).lineTo({70.0f, 22.0f}).lineTo({39.0f, 40.0f}).close();
    p.fillPath(star, Color::white(), FillRule::EvenOdd);
    StrokeStyle style;
    style.width = 3.0f;
    style.join = LineJoin::Round;
    p.strokePath(star, style, Color::black());
    p.strokeLine({0.0f, 0.0f}, {10.0f, 10.0f}, 2.0f, Color::black());
    p.fillRoundedRect({10.0f, 10.0f, 50.0f, 20.0f}, 30.0f, Color::white()); // radius limited to 10

    KEEL_REQUIRE_EQ(list.size(), std::size_t{4});
    const auto cmds = list.commands();
    KEEL_CHECK(cmds[0].kind == CommandKind::FillPath);
    KEEL_CHECK(cmds[0].fillRule == FillRule::EvenOdd);
    KEEL_CHECK(cmds[1].kind == CommandKind::StrokePath);
    KEEL_CHECK(list.strokes()[cmds[1].stroke] == style);
    const PathView view = list.path(cmds[1].geometry);
    KEEL_CHECK_EQ(view.verbs.size(), star.verbs().size());
    KEEL_CHECK_EQ(view.points.size(), star.points().size());
    KEEL_CHECK_EQ(hashPath(view.verbs, view.points), star.hash());
    KEEL_CHECK_EQ(list.paths().size(), std::size_t{3});
    KEEL_CHECK(cmds[3].kind == CommandKind::FillRoundedRect);
    KEEL_CHECK(list.roundedRects()[cmds[3].geometry].radii == Corners::uniform(10.0f));
}

KEEL_TEST(ui_painter_layers_pair_with_restore) {
    DisplayList list;
    Painter p(list, kBounds);
    p.saveLayer({20.0f, 20.0f, 50.0f, 50.0f}, 0.5f);
    KEEL_CHECK(p.clip() == Rect(20.0f, 20.0f, 50.0f, 50.0f));
    p.fillRect({0.0f, 0.0f, 100.0f, 100.0f}, Color::white());
    p.save();
    p.restore(); // a plain save does not pop the layer
    KEEL_CHECK_EQ(list.size(), std::size_t{2});
    p.restore();
    KEEL_REQUIRE_EQ(list.size(), std::size_t{3});
    const auto cmds = list.commands();
    KEEL_CHECK(cmds[0].kind == CommandKind::PushLayer);
    KEEL_CHECK(list.layers()[cmds[0].geometry].opacity == 0.5f);
    KEEL_CHECK(cmds[2].kind == CommandKind::PopLayer);
    KEEL_CHECK(cmds[2].clip == kBounds);
    KEEL_CHECK_EQ(p.saveCount(), 0u); // a restore without a save is a precondition violation
}

KEEL_TEST(ui_painter_rotated_clip_uses_bounds) {
    DisplayList list;
    Painter p(list, kBounds);
    p.translate(50.0f, 50.0f);
    p.rotate(std::numbers::pi_v<float> * 0.25f);
    p.clipRect({-10.0f, -10.0f, 20.0f, 20.0f});
    const Rect clip = p.clip();
    KEEL_CHECK_NEAR(clip.width, 20.0f * std::numbers::sqrt2_v<float>, 1e-3f);
    KEEL_CHECK_NEAR(clip.center().x, 50.0f, 1e-4f);
    KEEL_CHECK_NEAR(clip.center().y, 50.0f, 1e-4f);
}

KEEL_TEST(ui_painter_steady_state_records_without_allocating) {
    DisplayList list;
    Path shape;
    shape.addCircle({30.0f, 30.0f}, 10.0f);
    const auto frame = [&] {
        list.clear();
        Painter p(list, kBounds);
        for (int i = 0; i < 50; ++i) {
            p.save();
            p.translate(static_cast<float>(i), 0.0f);
            p.fillRect({0.0f, 0.0f, 10.0f, 10.0f}, Color::white());
            p.fillPath(shape, Paint::linear({0.0f, 0.0f}, {10.0f, 10.0f}, {{0.0f, Color::black()}, {1.0f, Color::white()}}));
            p.strokeCircle({30.0f, 30.0f}, 5.0f, StrokeStyle{}, Color::black());
            p.restore();
        }
    };
    frame();
    frame();
#if KEEL_GUARDED
    const std::uint64_t before = base::guard::allocationCount();
    frame();
    KEEL_CHECK_EQ(base::guard::allocationCount() - before, std::uint64_t{0});
#else
    frame();
#endif
    KEEL_CHECK_EQ(list.size(), std::size_t{150});
}

KEEL_TEST(ui_painter_records_light_shade_and_blur) {
    DisplayList list;
    Painter p(list, kBounds);
    // An outer soft shape claims its blur's reach; an inset one only its own shape.
    SoftShape shadow;
    shadow.sigma = 4.0f;
    shadow.spread = 2.0f;
    shadow.offset = {0.0f, 3.0f};
    p.fillSoftRoundedRect({{50.0f, 30.0f, 40.0f, 20.0f}, 6.0f}, shadow, Color::black());
    SoftShape well = shadow;
    well.inset = true;
    p.fillSoftRoundedRect({{50.0f, 30.0f, 40.0f, 20.0f}, 6.0f}, well, Color::black());
    p.fillBackdrop({{10.0f, 10.0f, 30.0f, 30.0f}, 4.0f}, Backdrop{8.0f, 1.2f, 0.9f});
    KEEL_REQUIRE_EQ(list.size(), std::size_t{3});
    const auto cmds = list.commands();
    KEEL_CHECK(cmds[0].kind == CommandKind::FillSoftRoundedRect);
    KEEL_CHECK(list.softShapes()[cmds[0].geometry].soft == shadow);
    KEEL_CHECK_EQ(shadow.reach(), 3.0f * 4.0f + 2.0f + 3.0f);
    KEEL_CHECK_EQ(well.reach(), 0.0f);
    KEEL_CHECK(list.softShapes()[cmds[1].geometry].soft.inset);
    KEEL_CHECK(cmds[2].kind == CommandKind::Backdrop);
    KEEL_CHECK(list.backdrops()[cmds[2].geometry].backdrop == (Backdrop{8.0f, 1.2f, 0.9f}));
    // The shadow's reach (17 around 50..90 x 30..50) and the glass make the content; the well lies inside.
    KEEL_CHECK(list.contentBounds() == Rect(10.0f, 10.0f, 97.0f, 57.0f));
    // A blur far outside the clip is dropped whole; one whose halo reaches in is kept.
    SoftShape wide;
    wide.sigma = 10.0f;
    const std::size_t before = list.size();
    p.fillSoftRoundedRect({{-80.0f, 40.0f, 20.0f, 20.0f}, 0.0f}, wide, Color::black()); // halo ends at x = -30
    p.fillSoftRoundedRect({{-40.0f, 40.0f, 20.0f, 20.0f}, 0.0f}, wide, Color::black()); // halo reaches x = 10
    KEEL_CHECK_EQ(list.size(), before + 1);
    // Malformed values draw nothing rather than something undefined.
    SoftShape broken;
    broken.sigma = std::numeric_limits<float>::quiet_NaN();
    p.fillSoftRoundedRect({{50.0f, 30.0f, 40.0f, 20.0f}, 6.0f}, broken, Color::black());
    p.fillBackdrop({{10.0f, 10.0f, 30.0f, 30.0f}, 4.0f}, Backdrop{std::numeric_limits<float>::infinity(), 1.0f, 1.0f});
    KEEL_CHECK_EQ(list.size(), before + 1);
}

KEEL_TEST(ui_painter_layer_effects_reach_beyond_their_bounds) {
    DisplayList list;
    Painter p(list, kBounds);
    p.saveLayer({60.0f, 40.0f, 20.0f, 20.0f}, 0.8f, LayerEffect::glow(5.0f, Color::white(), 2.0f));
    p.fillRect({0.0f, 0.0f, 200.0f, 100.0f}, Color::white()); // clipped to the layer's own bounds
    p.restore();
    KEEL_REQUIRE_EQ(list.size(), std::size_t{3});
    const LayerInfo& info = list.layers()[list.commands()[0].geometry];
    KEEL_CHECK(info.effect.kind == LayerEffectKind::Glow);
    KEEL_CHECK_EQ(info.effect.emission, 1.0f);
    KEEL_CHECK_EQ(info.opacity, 0.8f);
    KEEL_CHECK(list.commands()[1].clip == Rect(60.0f, 40.0f, 20.0f, 20.0f));
    // The glow's reach (three sigma) counts toward the content; the fill was clipped to the layer.
    KEEL_CHECK(list.contentBounds() == Rect(45.0f, 25.0f, 50.0f, 50.0f));
    // A malformed effect composites the layer as it is; values beyond range are clamped.
    DisplayList other;
    Painter q(other, kBounds);
    LayerEffect bad = LayerEffect::shadow(3.0f, {std::numeric_limits<float>::quiet_NaN(), 0.0f}, Color::black());
    q.saveLayer({0.0f, 0.0f, 10.0f, 10.0f}, 1.0f, bad);
    q.restore();
    LayerEffect loud = LayerEffect::glow(1.0e6f, Color::white(), 100.0f);
    q.saveLayer({0.0f, 0.0f, 10.0f, 10.0f}, 1.0f, loud);
    q.restore();
    KEEL_CHECK(other.layers()[0].effect.kind == LayerEffectKind::None);
    KEEL_CHECK_EQ(other.layers()[1].effect.radius, 256.0f);
    KEEL_CHECK_EQ(other.layers()[1].effect.strength, 4.0f);
}

KEEL_TEST(ui_paint_patterns_and_emission_are_part_of_a_paint) {
    Pattern stripes;
    stripes.kind = PatternKind::Stripes;
    stripes.other = Color::black();
    stripes.period = 6.0f;
    const Paint a = Paint::patterned(Color::white(), stripes);
    Paint b = a;
    KEEL_CHECK(a == b);
    b.pattern.seed = 1;
    KEEL_CHECK(!(a == b));
    KEEL_CHECK(!(a == a.withEmission(0.5f)));
    KEEL_CHECK(a.isOpaque());
    KEEL_CHECK(!a.withEmission(0.5f).isOpaque());
    Pattern sheer = stripes;
    sheer.other = Color::transparent();
    KEEL_CHECK(!Paint::patterned(Color::white(), sheer).isOpaque());
    KEEL_CHECK(Paint::patterned(Color::transparent(), sheer).isVisible() == false);
    KEEL_CHECK_EQ(Paint(Color::white()).withEmission(7.0f).emission, 1.0f);
    // A pattern follows its shape's transform: origin moved, period scaled, angle turned.
    const Paint moved = a.transformed(Transform(0.0f, 2.0f, -2.0f, 0.0f, 10.0f, 20.0f)); // a quarter turn, doubled
    KEEL_CHECK(moved.pattern.origin == Point(10.0f, 20.0f));
    KEEL_CHECK_NEAR(moved.pattern.period, 12.0f, 1.0e-4f);
    KEEL_CHECK_NEAR(moved.pattern.angle, std::numbers::pi_v<float> * 0.5f, 1.0e-5f);
}
