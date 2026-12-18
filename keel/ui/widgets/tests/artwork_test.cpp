#include <keel/base/rt_guard.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/core/semantic_surface.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/widgets/artwork.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/looks.hpp>
#include <keel/ui/widgets/visual_systems.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace keel;
using namespace keel::ui;
namespace {
image::Image solid(std::uint32_t side, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    image::Image img(side, side, image::PixelFormat::Rgba8);
    for (std::size_t i = 0; i < img.sizeBytes(); i += 4) {
        auto bytes = img.pixels();
        bytes[i] = r;
        bytes[i + 1] = g;
        bytes[i + 2] = b;
        bytes[i + 3] = 255;
    }
    return img;
}
std::unique_ptr<gpu::Renderer> renderer(std::uint32_t atlas = 2048) {
    base::NonRealtime nrt;
    gpu::RendererOptions opt;
    opt.backend = gpu::Backend::Software;
    opt.imageAtlasSize = atlas;
    auto r = gpu::Renderer::create(nrt, opt);
    return r.ok() ? std::move(r.value()) : nullptr;
}
image::Image shoot(gpu::Renderer& r, const DisplayList& list, float scale = 1.0f) {
    const auto side = static_cast<std::uint32_t>(std::ceil(128.0f * scale));
    auto target = r.createOffscreenTarget(side, side);
    if (!target.ok()) {
        return {};
    }
    gpu::RenderParams params;
    params.scale = scale;
    params.clearColor = Color::hexRgb(0x101020);
    if (!r.render(list, *target.value(), params).ok()) {
        return {};
    }
    auto pixels = r.readback(*target.value());
    return pixels.ok() ? std::move(pixels.value()) : image::Image{};
}
void draw(DisplayList& list, const artwork::KnobLook& look, LookState state = {},
          Theme t = Theme::defaultDark()) {
    list.clear();
    Painter p(list, {0, 0, 128, 128});
    LookScratch scratch;
    look.paint(p, LookPart::Knob, {16, 16, 96, 96}, state, t, scratch);
}
void drawButton(DisplayList& list, const artwork::ButtonLook& look, LookState state = {},
                Theme theme = Theme::defaultDark(), Rect box = {16, 16, 96, 40}) {
    list.clear();
    Painter painter(list, {0, 0, 128, 128});
    LookScratch scratch;
    look.paint(painter, LookPart::Button, box, state, theme, scratch);
}
bool samePixels(const image::Image& a, const image::Image& b) {
    return !a.empty() && a.width() == b.width() && a.height() == b.height() &&
           std::equal(a.pixels().begin(), a.pixels().end(), b.pixels().begin(), b.pixels().end());
}
double luminance(double r, double g, double b) {
    const auto linear = [](double v) {
        return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(r) + 0.7152 * linear(g) + 0.0722 * linear(b);
}
void place(Element& e, Rect box) {
    auto& l = e.layoutStyle();
    l.position = Positioning::Absolute;
    l.offset = {box.x, box.y};
    l.width = box.width;
    l.height = box.height;
}
} // namespace

KEEL_TEST(ui_artwork_cover_preserves_aspect_and_rejects_bad_geometry) {
    KEEL_CHECK(artwork::coverCrop({10, 20, 100, 100}, {200, 100}) == Rect(10, 45, 100, 50));
    KEEL_CHECK(artwork::coverCrop({10, 20, 100, 100}, {100, 200}) == Rect(35, 20, 50, 100));
    KEEL_CHECK(artwork::coverCrop({0, 0, 10, 10}, {0, 5}).isEmpty());
    KEEL_CHECK(artwork::coverCrop({0, 0, 10, 10}, {std::numeric_limits<float>::infinity(), 5}).isEmpty());
    KEEL_CHECK(artwork::coverCrop({0, 0, std::numeric_limits<float>::quiet_NaN(), 10}, {5, 5}).isEmpty());
}

KEEL_TEST(ui_artwork_first_frame_refusal_keeps_a_body_and_recreated_renderer_recovers) {
    auto store = std::make_shared<ImageStore>();
    auto id = store->create(solid(300, 255, 0, 0));
    KEEL_REQUIRE(id.ok());
    artwork::KnobLook look({id.value()});
    DisplayList list;
    list.setImageStore(store);
    draw(list, look);
    KEEL_CHECK(store->status(id.value()).ok());
    auto small = renderer(256);
    KEEL_REQUIRE(small != nullptr);
    auto first = shoot(*small, list);
    KEEL_REQUIRE(!first.empty());
    KEEL_CHECK(!store->status(id.value()).ok());
    const auto* center = first.pixel(64, 64);
    KEEL_CHECK(center[0] != 16 || center[1] != 16 || center[2] != 32); // vector body exists on first refusal
    draw(list, look);
    KEEL_CHECK_EQ(list.images().size(), std::size_t{1}); // subscription survives fallback
    auto fresh = renderer();
    KEEL_REQUIRE(fresh != nullptr);
    static_cast<void>(shoot(*fresh, list));
    KEEL_CHECK(store->status(id.value()).ok());
    draw(list, look);
    auto recovered = shoot(*fresh, list);
    KEEL_REQUIRE(!recovered.empty());
    KEEL_CHECK(recovered.pixel(64, 64)[0] > 245);
    KEEL_CHECK(recovered.pixel(64, 64)[1] < 5);
}

KEEL_TEST(ui_artwork_atlas_space_recovery_release_foreign_ids_and_updates) {
    auto store = std::make_shared<ImageStore>();
    auto blocker = store->create(solid(200, 0, 0, 0)), id = store->create(solid(200, 255, 0, 0));
    KEEL_REQUIRE(blocker.ok() && id.ok());
    artwork::KnobLook look({id.value()});
    DisplayList list;
    list.setImageStore(store);
    auto r = renderer(256);
    KEEL_REQUIRE(r != nullptr);
    draw(list, look);
    static_cast<void>(shoot(*r, list));
    KEEL_CHECK(!store->status(id.value()).ok());
    store->release(blocker.value());
    draw(list, look);
    static_cast<void>(shoot(*r, list));
    KEEL_CHECK(store->status(id.value()).ok());
    KEEL_REQUIRE(store->update(id.value(), solid(80, 0, 255, 0)).ok());
    draw(list, look);
    auto green = shoot(*r, list);
    KEEL_REQUIRE(!green.empty());
    KEEL_CHECK(green.pixel(64, 64)[1] > 245);
    store->release(id.value());
    draw(list, look);
    KEEL_CHECK(list.images().empty());
    auto foreign = std::make_shared<ImageStore>();
    list.setImageStore(foreign);
    draw(list, look);
    KEEL_CHECK(list.images().empty());
    list.setImageStore({});
    draw(list, look);
    KEEL_CHECK(list.images().empty());
    KEEL_CHECK(!list.empty());
}

KEEL_TEST(ui_artwork_geometry_pointer_and_bipolar_value_are_native) {
    auto store = std::make_shared<ImageStore>();
    auto id = store->create(solid(64, 200, 200, 200));
    KEEL_REQUIRE(id.ok());
    artwork::KnobLook look({id.value()});
    DisplayList list;
    list.setImageStore(store);
    std::array<Point, 3> ends{};
    std::array<std::size_t, 3> paths{};
    for (int i = 0; i < 3; ++i) {
        LookState s;
        s.value = static_cast<float>(i) * 0.5f;
        s.origin = 0.5f;
        draw(list, look, s);
        const auto& cmd = list.commands().back();
        const auto path = list.path(cmd.geometry);
        KEEL_REQUIRE_EQ(path.points.size(), std::size_t{2});
        ends[static_cast<std::size_t>(i)] = path.points[1];
        paths[static_cast<std::size_t>(i)] = list.paths().size();
        KEEL_REQUIRE_EQ(list.images().size(), std::size_t{1});
        KEEL_CHECK(list.images()[0].source == Rect(0, 0, 64, 64));
    }
    KEEL_CHECK(ends[0].x < 64 && ends[0].y > 64);
    KEEL_CHECK_NEAR(ends[1].x, 64, 0.01f);
    KEEL_CHECK(ends[1].y < 64);
    KEEL_CHECK(ends[2].x > 64 && ends[2].y > 64);
    KEEL_CHECK_EQ(paths[0], paths[1] + 1);
    KEEL_CHECK_EQ(paths[2], paths[1] + 1); // no zero-length value arc
    LookState disabled;
    disabled.enabled = false;
    draw(list, look, disabled);
    KEEL_CHECK_NEAR(list.images()[0].opacity, 0.45f, 1e-6f);
}

KEEL_TEST(ui_artwork_high_contrast_survives_theme_json_and_removes_bitmap_draws) {
    Theme t = visual::highContrast(visual::systemTheme(visual::System::Studio));
    t.setMetric(artwork::kStrength, 0.33f);
    t.setName(look::kKnob, "test.artwork");
    Theme restored;
    KEEL_REQUIRE(restored.mergeJson(visual::themeJson(t)).ok());
    KEEL_CHECK_EQ(restored.metric(artwork::kEnabled, 1), 0.0f);
    KEEL_CHECK_NEAR(restored.metric(artwork::kStrength), 0.33f, 1e-5f);
    auto store = std::make_shared<ImageStore>();
    auto id = store->create(solid(64, 255, 255, 255));
    KEEL_REQUIRE(id.ok());
    DisplayList list;
    list.setImageStore(store);
    artwork::KnobLook look({id.value()});
    draw(list, look, {}, restored);
    KEEL_CHECK(list.images().empty());
    KEEL_CHECK(!list.empty());
    LookScratch scratch;
    list.clear();
    Painter p(list, {0, 0, 128, 128});
    artwork::PanelLook panel({id.value()});
    panel.paint(p, LookPart::Panel, {0, 0, 120, 120}, {}, restored, scratch);
    KEEL_CHECK(list.images().empty());
}

KEEL_TEST(ui_artwork_invalid_crops_tiny_geometry_and_nonfinite_styles_are_bounded) {
    auto store = std::make_shared<ImageStore>();
    auto id = store->create(solid(64, 255, 255, 255));
    KEEL_REQUIRE(id.ok());
    DisplayList list;
    list.setImageStore(store);
    artwork::KnobLook invalid({id.value(), {-0.1f, 0, 1, 1}});
    draw(list, invalid);
    KEEL_CHECK(list.images().empty());
    for (auto indicator : {artwork::Indicator::Line, artwork::Indicator::Dot}) {
        artwork::KnobLook tiny({id.value()}, {std::numeric_limits<float>::quiet_NaN(), indicator});
        list.clear();
        Painter p(list, {0, 0, 128, 128});
        LookScratch scratch;
        LookState s;
        s.value = std::numeric_limits<float>::quiet_NaN();
        s.origin = std::numeric_limits<float>::infinity();
        tiny.paint(p, LookPart::Knob, {20, 20, 8, 8}, s, Theme::defaultDark(), scratch);
        // Cubic control points/miter outset make recording bounds conservative. Check actual ink.
        auto r = renderer();
        KEEL_REQUIRE(r != nullptr);
        auto pixels = shoot(*r, list);
        KEEL_REQUIRE(!pixels.empty());
        bool outsideClear = true;
        for (std::uint32_t y = 16; y < 32; ++y) {
            for (std::uint32_t x = 16; x < 32; ++x) {
                if (x >= 20 && x < 28 && y >= 20 && y < 28) {
                    continue;
                }
                const auto* pixel = pixels.pixel(x, y);
                outsideClear = outsideClear && pixel[0] == 16 && pixel[1] == 16 && pixel[2] == 32;
            }
        }
        KEEL_CHECK(outsideClear);
    }
}

KEEL_TEST(ui_artwork_pointer_remains_visible_on_white_and_black_caps_in_a_light_theme) {
    auto store = std::make_shared<ImageStore>();
    DisplayList list;
    list.setImageStore(store);
    auto r = renderer();
    KEEL_REQUIRE(r != nullptr);
    for (const std::uint8_t v : {std::uint8_t{0}, std::uint8_t{255}}) {
        auto id = store->create(solid(64, v, v, v));
        KEEL_REQUIRE(id.ok());
        artwork::KnobLook look({id.value()});
        LookState s;
        s.value = 0.5f;
        Theme t = Theme::defaultLight();
        t.setColor(look::ink::kPointer, Color::white());
        draw(list, look, s, t);
        auto pixels = shoot(*r, list);
        KEEL_REQUIRE(!pixels.empty());
        // The upward pointer spans y37..53. Its white core reads on black; its dark edge on white.
        bool white = false, black = false;
        for (std::uint32_t y = 38; y < 53; ++y) {
            for (std::uint32_t x = 60; x < 68; ++x) {
                const auto* p = pixels.pixel(x, y);
                white = white || (p[0] > 240 && p[1] > 240 && p[2] > 240);
                black = black || (p[0] < 128 && p[1] < 128 && p[2] < 128);
            }
        }
        KEEL_CHECK(white && black);
        store->release(id.value());
    }
}

KEEL_TEST(ui_artwork_high_contrast_and_maximum_track_outlines_stay_inside_the_face) {
    DisplayList list;
    artwork::KnobLook look({});
    auto r = renderer();
    KEEL_REQUIRE(r != nullptr);
    for (const float diameter : {8.0f, 48.0f, 96.0f}) {
        for (const float outline : {1.5f, 100.0f}) {
            list.clear();
            Painter p(list, {0, 0, 128, 128});
            LookScratch scratch;
            Theme t = visual::highContrast(Theme::defaultDark());
            t.setMetric(theme::kMetricTrackOutline, outline);
            LookState s;
            s.value = 0.5f;
            look.paint(p, LookPart::Knob, {16, 16, diameter, diameter}, s, t, scratch);
            auto pixels = shoot(*r, list);
            KEEL_REQUIRE(!pixels.empty());
            bool outsideClear = true;
            for (std::uint32_t y = 0; y < 128; ++y) {
                for (std::uint32_t x = 0; x < 128; ++x) {
                    if (x >= 16 && static_cast<float>(x) < 16 + diameter && y >= 16 &&
                        static_cast<float>(y) < 16 + diameter) {
                        continue;
                    }
                    const auto* pixel = pixels.pixel(x, y);
                    outsideClear = outsideClear && pixel[0] == 16 && pixel[1] == 16 && pixel[2] == 32;
                }
            }
            KEEL_CHECK(outsideClear);
        }
    }
}

KEEL_TEST(ui_artwork_panel_well_is_inset_cover_cropped_and_respects_strength) {
    auto store = std::make_shared<ImageStore>();
    auto id = store->create(solid(64, 150, 150, 150));
    KEEL_REQUIRE(id.ok());
    DisplayList list;
    list.setImageStore(store);
    Painter p(list, {0, 0, 200, 200});
    LookScratch scratch;
    artwork::PanelLook panel({id.value()}, {0.4f, 8});
    LookState s;
    s.radius = 12;
    Theme t = Theme::defaultDark();
    t.setMetric(artwork::kStrength, 0.5f);
    panel.paint(p, LookPart::Panel, {10, 10, 160, 80}, s, t, scratch);
    KEEL_REQUIRE_EQ(list.images().size(), std::size_t{1});
    const auto& image = list.images()[0];
    KEEL_CHECK(image.dest == Rect(22, 22, 136, 56));
    KEEL_CHECK_NEAR(image.opacity, 0.2f, 1e-6f);
    KEEL_CHECK_NEAR(image.source.width / image.source.height, 136.0f / 56.0f, 1e-5f);
}

KEEL_TEST(ui_artwork_keeps_mouse_keyboard_gestures_semantics_and_records_without_allocating) {
    base::NonRealtime nrt;
    auto fonts = text::FontLibrary::create(nrt);
    KEEL_REQUIRE(fonts.ok());
    Scene scene(fonts.value().get());
    scene.setSize({400, 250});
    auto id = scene.images().create(solid(64, 150, 150, 150));
    KEEL_REQUIRE(id.ok());
    scene.addLook("test.art", std::make_shared<artwork::KnobLook>(artwork::Image{id.value()}));
    auto& plain = scene.root().emplace<Knob>("Drive");
    auto& art = scene.root().emplace<Knob>("Drive");
    art.setLook("test.art");
    place(plain, {10, 10, 90, 120});
    place(art, {200, 10, 90, 120});
    std::array<int, 2> begins{}, ends{};
    std::array<std::vector<float>, 2> changes;
    const std::array<Knob*, 2> knobs{&plain, &art};
    for (std::size_t i = 0; i < 2; ++i) {
        auto& k = *knobs[i];
        k.setDefaultValue(0.25f);
        k.setValue(0.25f);
        k.setOnGestureBegin([&, i] { ++begins[i]; });
        k.setOnGestureEnd([&, i] { ++ends[i]; });
        k.setOnChange([&, i](float v) { changes[i].push_back(v); });
    }
    scene.layoutIfNeeded();
    for (auto* k : knobs) {
        const Point c = k->sceneBounds().center();
        PointerEvent e;
        e.kind = PointerKind::Down;
        e.button = PointerButton::Primary;
        e.scenePosition = c;
        scene.pointer(e);
        e.kind = PointerKind::Move;
        e.button = PointerButton::None;
        e.scenePosition = {c.x, c.y - 40};
        scene.pointer(e);
        e.kind = PointerKind::Up;
        e.button = PointerButton::Primary;
        scene.pointer(e);
        e.kind = PointerKind::Wheel;
        e.button = PointerButton::None;
        e.scenePosition = c;
        e.wheelY = 1;
        scene.pointer(e);
        scene.setFocus(k);
        KeyEvent key;
        key.key = Key::Right;
        scene.key(key);
        scene.key(key);
    }
    KEEL_CHECK_EQ(plain.value(), art.value());
    KEEL_CHECK(changes[0] == changes[1]);
    KEEL_CHECK_EQ(begins[0], begins[1]);
    KEEL_CHECK_EQ(ends[0], ends[1]);
    KEEL_CHECK_EQ(begins[0], ends[0]);
    SemanticTree tree;
    scene.semantics(tree);
    std::vector<const SemanticNode*> nodes;
    for (const auto& node : tree.nodes) {
        if (node.role == SemanticRole::Knob) {
            nodes.push_back(&node);
        }
    }
    KEEL_REQUIRE_EQ(nodes.size(), std::size_t{2});
    KEEL_CHECK(nodes[0]->name == nodes[1]->name);
    KEEL_CHECK(nodes[0]->value == nodes[1]->value);
    DisplayList list;
    static_cast<void>(scene.paint(list));
    static_cast<void>(scene.paint(list));
    const auto before = base::guard::allocationCount();
    static_cast<void>(scene.paint(list));
    KEEL_CHECK_EQ(base::guard::allocationCount() - before, std::uint64_t{0});
    KEEL_CHECK_EQ(list.images().size(), std::size_t{1});
    // The observed id damages its knob even while a refused image is hidden by vector fallback.
    scene.images().reportPlacement(id.value(), false);
    KEEL_CHECK(!scene.damage().isEmpty());
    static_cast<void>(scene.paint(list));
    scene.images().reportPlacement(id.value(), true);
    KEEL_CHECK(!scene.damage().isEmpty());
}

KEEL_TEST(ui_artwork_button_material_is_inset_stationary_and_strength_bounded) {
    auto store = std::make_shared<ImageStore>();
    auto id = store->create(solid(64, 255, 0, 0));
    KEEL_REQUIRE(id.ok());
    DisplayList list;
    list.setImageStore(store);
    artwork::ButtonLook look({id.value()}, {1.0f, 4.0f});
    Theme t = Theme::defaultDark();
    t.setMetric(artwork::kStrength, 0.5f);
    drawButton(list, look, {}, t);
    KEEL_REQUIRE_EQ(list.images().size(), std::size_t{1});
    const auto original = list.images()[0];
    KEEL_CHECK(original.dest == Rect(22, 22, 84, 28));
    KEEL_CHECK_NEAR(original.opacity, 0.125f, 1e-6f);
    KEEL_CHECK_NEAR(original.source.width / original.source.height, 3.0f, 1e-5f);
    auto render = renderer();
    KEEL_REQUIRE(render != nullptr);
    const auto normal = shoot(*render, list);
    KEEL_REQUIRE(!normal.empty());
    for (int state = 0; state < 3; ++state) {
        LookState s;
        s.hovered = state == 0;
        s.pressed = state == 1;
        s.enabled = state != 2;
        drawButton(list, look, s, t);
        KEEL_REQUIRE_EQ(list.images().size(), std::size_t{1});
        KEEL_CHECK(list.images()[0].dest == original.dest);
        KEEL_CHECK(list.images()[0].source == original.source);
        const auto painted = shoot(*render, list);
        KEEL_REQUIRE(!painted.empty());
        KEEL_CHECK_FALSE(samePixels(normal, painted));
    }
    KEEL_CHECK(look.paints(LookPart::Button));
    KEEL_CHECK_FALSE(look.paints(LookPart::Panel));
}

KEEL_TEST(ui_artwork_button_missing_invalid_and_disabled_artwork_keeps_vector_fallback) {
    auto store = std::make_shared<ImageStore>();
    auto id = store->create(solid(64, 255, 255, 255));
    KEEL_REQUIRE(id.ok());
    DisplayList list;
    list.setImageStore(store);
    const std::array<Rect, 3> invalid{
        {{-0.1f, 0, 1, 1}, {1, 0, 1e-30f, 1}, {0, 0, std::numeric_limits<float>::infinity(), 1}}};
    for (const auto crop : invalid) {
        drawButton(list, artwork::ButtonLook({id.value(), crop}));
        KEEL_CHECK(list.images().empty());
        KEEL_CHECK_FALSE(list.empty());
    }
    artwork::ButtonLook look({id.value()});
    Theme off = Theme::defaultDark();
    off.setMetric(artwork::kEnabled, 0.0f);
    for (const auto& t : {off, visual::highContrast(Theme::defaultLight())}) {
        drawButton(list, look, {}, t);
        KEEL_CHECK(list.images().empty());
        KEEL_CHECK_FALSE(list.empty());
    }
    store->release(id.value());
    drawButton(list, look);
    KEEL_CHECK(list.images().empty());
    list.setImageStore(std::make_shared<ImageStore>());
    drawButton(list, look);
    KEEL_CHECK(list.images().empty());
    list.setImageStore({});
    drawButton(list, look);
    KEEL_CHECK(list.images().empty());
    KEEL_CHECK_FALSE(list.empty());
}

KEEL_TEST(ui_artwork_button_first_atlas_refusal_is_covered_and_recovery_remains_observed) {
    auto store = std::make_shared<ImageStore>();
    auto id = store->create(solid(300, 255, 0, 0));
    KEEL_REQUIRE(id.ok());
    artwork::ButtonLook look({id.value()}, {0.25f, 4});
    DisplayList list;
    list.setImageStore(store);
    drawButton(list, look);
    auto small = renderer(256);
    KEEL_REQUIRE(small != nullptr);
    auto first = shoot(*small, list);
    KEEL_REQUIRE(!first.empty());
    KEEL_CHECK_FALSE(store->status(id.value()).ok());
    drawButton(list, artwork::ButtonLook({}));
    auto baseline = shoot(*small, list);
    KEEL_CHECK(samePixels(first, baseline));
    drawButton(list, look);
    KEEL_REQUIRE_EQ(list.images().size(), std::size_t{1});
    auto fresh = renderer();
    KEEL_REQUIRE(fresh != nullptr);
    auto covered = shoot(*fresh, list);
    KEEL_REQUIRE(store->status(id.value()).ok());
    KEEL_CHECK(samePixels(covered, baseline));
    drawButton(list, look);
    auto recovered = shoot(*fresh, list);
    KEEL_REQUIRE(!recovered.empty());
    KEEL_CHECK(recovered.pixel(64, 36)[0] > baseline.pixel(64, 36)[0] + 20);
    KEEL_CHECK_FALSE(samePixels(recovered, baseline));
}

KEEL_TEST(ui_artwork_button_fractional_refusal_matches_fallback_at_native_and_scaled_edges) {
    for (float scale : {1.0f, 1.5f}) {
        for (bool square : {false, true}) {
            auto store = std::make_shared<ImageStore>();
            auto id = store->create(solid(300, 255, 0, 0));
            KEEL_REQUIRE(id.ok());
            const float padding = square ? 0.0f : 6.25f;
            artwork::ButtonLook material({id.value()}, {0.25f, padding});
            artwork::ButtonLook missing({}, {0.25f, padding});
            Theme t = Theme::defaultDark();
            if (square) {
                t.setMetric(theme::kMetricRadius, 0.0f);
            }
            const Rect box{16.25f, 16.25f, 95.5f, 41.25f};
            DisplayList list;
            list.setImageStore(store);
            auto small = renderer(256);
            KEEL_REQUIRE(small != nullptr);
            drawButton(list, material, {}, t, box);
            auto first = shoot(*small, list, scale);
            KEEL_REQUIRE(!first.empty());
            KEEL_REQUIRE(!store->status(id.value()).ok());
            drawButton(list, missing, {}, t, box);
            auto baseline = shoot(*small, list, scale);
            KEEL_REQUIRE(!baseline.empty());
            KEEL_CHECK(samePixels(first, baseline));
            drawButton(list, material, {}, t, box);
            KEEL_REQUIRE_EQ(list.images().size(), std::size_t{1});
            auto fresh = renderer();
            KEEL_REQUIRE(fresh != nullptr);
            auto covered = shoot(*fresh, list, scale);
            KEEL_REQUIRE(!covered.empty());
            KEEL_REQUIRE(store->status(id.value()).ok());
            KEEL_CHECK(samePixels(covered, baseline));
            drawButton(list, material, {}, t, box);
            auto recovered = shoot(*fresh, list, scale);
            KEEL_REQUIRE(!recovered.empty());
            KEEL_CHECK_FALSE(samePixels(recovered, baseline));
        }
    }
}

KEEL_TEST(ui_artwork_button_tiny_nonfinite_and_huge_inputs_keep_actual_ink_inside_the_face) {
    auto store = std::make_shared<ImageStore>();
    auto id = store->create(solid(64, 255, 255, 255));
    KEEL_REQUIRE(id.ok());
    DisplayList list;
    list.setImageStore(store);
    auto render = renderer();
    KEEL_REQUIRE(render != nullptr);
    Theme t = Theme::defaultDark();
    t.setMetric(theme::kMetricRadius, std::numeric_limits<float>::infinity());
    t.setMetric(theme::kMetricBorder, std::numeric_limits<float>::quiet_NaN());
    artwork::ButtonLook look(
        {id.value()}, {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()});
    for (const auto size : {Size{1, 1}, Size{3, 2}, Size{8, 8}, Size{96, 40}}) {
        const Rect box{16, 16, size.width, size.height};
        drawButton(list, look, {}, t, box);
        KEEL_CHECK_FALSE(list.empty());
        auto pixels = shoot(*render, list);
        KEEL_REQUIRE(!pixels.empty());
        bool contained = true;
        for (std::uint32_t y = 0; y < 128; ++y) {
            for (std::uint32_t x = 0; x < 128; ++x) {
                if (box.contains({static_cast<float>(x), static_cast<float>(y)}))
                    continue;
                const auto* pixel = pixels.pixel(x, y);
                contained = contained && pixel[0] == 16 && pixel[1] == 16 && pixel[2] == 32;
            }
        }
        KEEL_CHECK(contained);
    }
    for (const auto box :
         {Rect{16, 16, 0, 40}, Rect{16, 16, -1, 40},
          Rect{std::numeric_limits<float>::quiet_NaN(), 16, 96, 40},
          Rect{std::numeric_limits<float>::max(), 16, std::numeric_limits<float>::max(), 40}}) {
        drawButton(list, look, {}, t, box);
        KEEL_CHECK(list.empty());
    }
    drawButton(list, artwork::ButtonLook({id.value()}, {std::numeric_limits<float>::max(),
                                                        std::numeric_limits<float>::max()}));
    KEEL_CHECK(list.images().empty());
    KEEL_CHECK_FALSE(list.empty());
}

KEEL_TEST(ui_artwork_button_caption_colors_contrast_with_white_black_and_fine_artwork) {
    auto store = std::make_shared<ImageStore>();
    DisplayList list;
    list.setImageStore(store);
    auto render = renderer();
    KEEL_REQUIRE(render != nullptr);
    for (const auto& t : {Theme::defaultDark(), Theme::defaultLight()}) {
        const auto text = t.color(theme::kColorText);
        const auto foreground = luminance(text.r, text.g, text.b);
        for (int pattern = 0; pattern < 3; ++pattern) {
            auto art = solid(64, pattern == 0 ? 255 : 0, pattern == 0 ? 255 : 0, pattern == 0 ? 255 : 0);
            if (pattern == 2) {
                for (std::uint32_t y = 0; y < 64; ++y) {
                    for (std::uint32_t x = 0; x < 64; ++x) {
                        auto* pixel = art.pixel(x, y);
                        pixel[0] = pixel[1] = pixel[2] = (x + y) % 2 == 0 ? 0 : 255;
                    }
                }
            }
            auto id = store->create(std::move(art));
            KEEL_REQUIRE(id.ok());
            artwork::ButtonLook look({id.value()}, {0.25f, 4});
            for (int state = 0; state < 3; ++state) {
                LookState s;
                s.hovered = state == 1;
                s.pressed = state == 2;
                drawButton(list, look, s, t);
                KEEL_REQUIRE_EQ(list.images().size(), std::size_t{1});
                auto pixels = shoot(*render, list);
                KEEL_REQUIRE(!pixels.empty());
                double minimum = 100.0;
                for (std::uint32_t y = 24; y < 48; ++y) {
                    for (std::uint32_t x = 24; x < 104; ++x) {
                        const auto* pixel = pixels.pixel(x, y);
                        const auto background =
                            luminance(pixel[0] / 255.0, pixel[1] / 255.0, pixel[2] / 255.0);
                        minimum = std::min(minimum, (std::max(foreground, background) + 0.05) /
                                                        (std::min(foreground, background) + 0.05));
                    }
                }
                KEEL_CHECK(minimum >= 4.5);
            }
        }
    }
}

KEEL_TEST(ui_artwork_button_preserves_scene_input_caption_semantics_and_warmed_paint_storage) {
    base::NonRealtime nrt;
    auto fonts = text::FontLibrary::create(nrt);
    KEEL_REQUIRE(fonts.ok());
    std::array<int, 2> clicks{};
    Scene scene(fonts.value().get());
    scene.setSize({400, 150});
    auto id = scene.images().create(solid(64, 255, 255, 255));
    KEEL_REQUIRE(id.ok());
    scene.addLook("test.button.art", std::make_shared<artwork::ButtonLook>(artwork::Image{id.value()}));
    auto& plain = scene.root().emplace<Button>("Commit");
    auto& art = scene.root().emplace<Button>("Commit");
    art.setLook("test.button.art");
    const std::array<Button*, 2> buttons{&plain, &art};
    for (std::size_t i = 0; i < buttons.size(); ++i) {
        place(*buttons[i], {20.0f + static_cast<float>(i) * 180.0f, 20, 150, 40});
        buttons[i]->setOnClick([&, i] { ++clicks[i]; });
    }
    scene.layoutIfNeeded();
    auto surface = scene.semanticSurface();
    SemanticRequest invoke;
    invoke.action = SemanticAction::Invoke;
    for (std::size_t i = 0; i < buttons.size(); ++i) {
        auto* button = buttons[i];
        PointerEvent pointer;
        pointer.button = PointerButton::Primary;
        pointer.scenePosition = button->sceneBounds().center();
        pointer.kind = PointerKind::Down;
        scene.pointer(pointer);
        KEEL_CHECK(scene.captured() == button);
        pointer.kind = PointerKind::Up;
        scene.pointer(pointer);
        KEEL_CHECK_EQ(clicks[i], 1);
        pointer.kind = PointerKind::Down;
        scene.pointer(pointer);
        pointer.kind = PointerKind::Up;
        pointer.scenePosition = {390, 140};
        scene.pointer(pointer);
        KEEL_CHECK_EQ(clicks[i], 1);
        KEEL_CHECK(scene.captured() == nullptr);
        scene.setFocus(button);
        KEEL_CHECK(button->focused());
        KeyEvent key;
        key.key = Key::Space;
        scene.key(key);
        key.repeat = true;
        scene.key(key);
        key.kind = KeyKind::Up;
        scene.key(key);
        KEEL_CHECK_EQ(clicks[i], 2);
        key.key = Key::Enter;
        key.kind = KeyKind::Down;
        key.repeat = false;
        scene.key(key);
        key.kind = KeyKind::Up;
        scene.key(key);
        KEEL_CHECK_EQ(clicks[i], 3);
        KEEL_REQUIRE(surface->perform(button->semanticId(), invoke).ok());
        KEEL_CHECK_EQ(clicks[i], 4);
        button->setEnabled(false);
        KEEL_CHECK_FALSE(surface->perform(button->semanticId(), invoke).ok());
        key.kind = KeyKind::Down;
        scene.key(key);
        pointer.scenePosition = button->sceneBounds().center();
        pointer.kind = PointerKind::Down;
        scene.pointer(pointer);
        pointer.kind = PointerKind::Up;
        scene.pointer(pointer);
        KEEL_CHECK_EQ(clicks[i], 4);
        button->setEnabled(true);
    }
    KEEL_CHECK(plain.bounds().size() == art.bounds().size());
    KEEL_CHECK(plain.child(0).bounds().size() == art.child(0).bounds().size());
    SemanticNode a, b;
    KEEL_REQUIRE(surface->describe(plain.semanticId(), a) && surface->describe(art.semanticId(), b));
    KEEL_CHECK(a.role == SemanticRole::Button && a.role == b.role);
    KEEL_CHECK(a.name == "Commit" && a.name == b.name && a.actions == b.actions);
    DisplayList list;
    static_cast<void>(scene.paint(list));
    static_cast<void>(scene.paint(list));
    KEEL_REQUIRE_EQ(list.images().size(), std::size_t{1});
    const auto before = base::guard::allocationCount();
    static_cast<void>(scene.paint(list));
    KEEL_CHECK_EQ(base::guard::allocationCount() - before, std::uint64_t{0});
    scene.images().reportPlacement(id.value(), false);
    KEEL_CHECK_FALSE(scene.damage().isEmpty());
    static_cast<void>(scene.paint(list));
    KEEL_REQUIRE_EQ(list.images().size(), std::size_t{1});
    scene.images().reportPlacement(id.value(), true);
    KEEL_CHECK_FALSE(scene.damage().isEmpty());
    scene.setTheme(visual::highContrast(Theme::defaultDark()));
    static_cast<void>(scene.paint(list));
    KEEL_CHECK(list.images().empty());
}
