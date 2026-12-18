#include <keel/base/rt_guard.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/core/semantic_surface.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/widgets/artwork.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/looks.hpp>
#include <keel/ui/widgets/visual_systems.hpp>

#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <vector>

using namespace keel;
using namespace keel::ui;
namespace {
image::Image cap(std::uint32_t side, std::uint8_t red = 255, std::uint8_t green = 0, std::uint8_t blue = 0) {
    image::Image image(side, side, image::PixelFormat::Rgba8);
    auto bytes = image.pixels();
    for (std::size_t i = 0; i < bytes.size(); i += 4) {
        bytes[i] = red;
        bytes[i + 1] = green;
        bytes[i + 2] = blue;
        bytes[i + 3] = 255;
    }
    return image;
}
void place(Element& e, Rect box) {
    auto& layout = e.layoutStyle();
    layout.position = Positioning::Absolute;
    layout.offset = {box.x, box.y};
    layout.width = box.width;
    layout.height = box.height;
}
void record(DisplayList& list, const Look& look, LookPart part, Rect box, LookState state = {},
            const Theme& theme = Theme::defaultDark()) {
    list.clear();
    Painter painter(list, {0, 0, 128, 128});
    LookScratch scratch;
    look.paint(painter, part, box, state, theme, scratch);
}
std::unique_ptr<gpu::Renderer> software(std::uint32_t atlas = 2048) {
    base::NonRealtime nrt;
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    options.imageAtlasSize = atlas;
    auto result = gpu::Renderer::create(nrt, options);
    return result.ok() ? std::move(result.value()) : nullptr;
}
image::Image render(gpu::Renderer& renderer, const DisplayList& list) {
    auto target = renderer.createOffscreenTarget(128, 128);
    if (!target.ok()) {
        return {};
    }
    gpu::RenderParams params;
    params.clearColor = Color::hexRgb(0x101020);
    if (!renderer.render(list, *target.value(), params).ok()) {
        return {};
    }
    auto result = renderer.readback(*target.value());
    return result.ok() ? std::move(result.value()) : image::Image{};
}
bool inside(Rect outer, Rect inner) {
    return inner.x >= outer.x && inner.y >= outer.y && inner.right() <= outer.right() &&
           inner.bottom() <= outer.bottom();
}
bool clearOutside(const image::Image& image, Rect box) {
    if (image.empty()) {
        return false;
    }
    for (std::uint32_t y = 0; y < image.height(); ++y) {
        for (std::uint32_t x = 0; x < image.width(); ++x) {
            if (static_cast<float>(x) >= box.x && static_cast<float>(x) < box.right() &&
                static_cast<float>(y) >= box.y && static_cast<float>(y) < box.bottom()) {
                continue;
            }
            const auto* pixel = image.pixel(x, y);
            if (pixel[0] != 16 || pixel[1] != 16 || pixel[2] != 32) {
                return false;
            }
        }
    }
    return true;
}
PointerEvent pointer(PointerKind kind, Point where, PointerButton button = PointerButton::Primary) {
    PointerEvent event;
    event.kind = kind;
    event.button = button;
    event.scenePosition = where;
    return event;
}
KeyEvent key(Key value, bool repeat = false) {
    KeyEvent event;
    event.key = value;
    event.repeat = repeat;
    return event;
}
SemanticRequest action(SemanticAction verb, float value = 0.0f) {
    SemanticRequest request{};
    request.action = verb;
    request.value = value;
    return request;
}
} // namespace

KEEL_TEST(ui_artwork_slider_tracks_native_endpoints_and_bipolar_origin_on_both_axes) {
    auto store = std::make_shared<ImageStore>();
    auto id = store->create(cap(64));
    KEEL_REQUIRE(id.ok());
    artwork::SliderLook look({id.value()}, {14, 48});
    DisplayList list;
    list.setImageStore(store);
    for (const bool vertical : {false, true}) {
        const Rect box = vertical ? Rect{48, 16, 24, 96} : Rect{16, 48, 96, 24};
        for (const float value : {0.0f, 0.5f, 1.0f}) {
            LookState state;
            state.vertical = vertical;
            state.value = value;
            state.origin = 0.5f;
            record(list, look, LookPart::Slider, box, state);
            KEEL_REQUIRE_EQ(list.images().size(), std::size_t{1});
            const Rect dest = list.images()[0].dest;
            KEEL_CHECK(inside(box, dest));
            const Point expected = vertical ? Point{60, 105 - 82 * value} : Point{23 + 82 * value, 60};
            KEEL_CHECK_NEAR(dest.center().x, expected.x, 1e-5f);
            KEEL_CHECK_NEAR(dest.center().y, expected.y, 1e-5f);
            KEEL_CHECK(list.images()[0].source.width > 0 && list.images()[0].source.height > 0);
            // The first native shape is the rail; a nonzero origin/value interval follows it.
            const auto& rail = list.roundedRects()[list.commands()[0].geometry].rect;
            KEEL_CHECK_NEAR(vertical ? rail.height : rail.width, 82.0f, 1e-5f);
            if (value != state.origin) {
                const auto& fill = list.roundedRects()[list.commands()[1].geometry].rect;
                KEEL_CHECK_NEAR(vertical ? fill.height : fill.width, 41.0f, 1e-5f);
                KEEL_CHECK(inside(rail, fill));
            } else {
                KEEL_CHECK(list.commands()[1].kind == CommandKind::StrokePath); // only the origin notch
            }
        }
    }
}

KEEL_TEST(ui_artwork_tiny_slider_pointer_endpoints_match_painted_positions_on_both_axes) {
    for (const bool vertical : {false, true}) {
        for (const float along : {14.0f, 14.5f, 15.0f}) {
            Scene scene;
            scene.setSize({128, 128});
            auto id = scene.images().create(cap(64));
            KEEL_REQUIRE(id.ok());
            scene.addLook("test.tiny", std::make_shared<artwork::SliderLook>(artwork::Image{id.value()},
                                                                             artwork::SliderStyle{14, 24}));
            auto& slider = scene.root().emplace<Slider>(vertical);
            slider.setLook("test.tiny");
            const Rect box = vertical ? Rect{40, 40, 24, along} : Rect{40, 40, along, 24};
            place(slider, box);
            scene.layoutIfNeeded();
            for (const float value : {0.0f, 1.0f}) {
                // All three native trackRect()s have 1 DIP of travel beginning at 7 DIP.
                const Point endpoint = vertical ? Point{52, 48 - value} : Point{47 + value, 52};
                scene.pointer(pointer(PointerKind::Down, endpoint));
                scene.pointer(pointer(PointerKind::Up, endpoint));
                KEEL_CHECK_EQ(slider.value(), value);
                scene.setFocus(nullptr);
                DisplayList list;
                static_cast<void>(scene.paint(list));
                KEEL_REQUIRE_EQ(list.images().size(), std::size_t{1});
                const auto& image = list.images()[0];
                KEEL_CHECK_NEAR(image.bounds.center().x, endpoint.x, 1e-5f);
                KEEL_CHECK_NEAR(image.bounds.center().y, endpoint.y, 1e-5f);
                KEEL_CHECK(inside(box, image.bounds));
                // A maximum-size thumb has 12/13/14 DIP bodies and a 1 DIP native frame per side.
                const float expectedWell = along == 14.0f ? 10.0f : along == 14.5f ? 11.0f : 12.0f;
                KEEL_CHECK_NEAR(vertical ? image.dest.height : image.dest.width, expectedWell, 1e-5f);
            }
        }
    }
}

KEEL_TEST(ui_artwork_toggle_shows_checked_state_immediately_and_follows_native_tween_position) {
    auto store = std::make_shared<ImageStore>();
    auto id = store->create(cap(64));
    KEEL_REQUIRE(id.ok());
    artwork::ToggleLook look({id.value()}, {1.0f});
    DisplayList list;
    list.setImageStore(store);
    const Rect box{44, 50, 36, 20};
    LookState state;
    state.value = 0.5f;
    record(list, look, LookPart::Toggle, box, state);
    const Color off = list.paints()[list.commands()[0].paint].color;
    KEEL_REQUIRE_EQ(list.images().size(), std::size_t{1});
    const Rect halfway = list.images()[0].dest;
    state.checked = true;
    record(list, look, LookPart::Toggle, box, state);
    KEEL_CHECK(list.paints()[list.commands()[0].paint].color != off);
    KEEL_CHECK(list.images()[0].dest == halfway); // checked state does not bypass the existing tween
    for (const float value : {0.0f, 0.5f, 1.0f}) {
        state.value = value;
        record(list, look, LookPart::Toggle, box, state);
        KEEL_REQUIRE_EQ(list.images().size(), std::size_t{1});
        KEEL_CHECK(inside(box, list.images()[0].dest));
        KEEL_CHECK_NEAR(list.images()[0].dest.center().x, 54 + value * 16, 1e-5f);
        KEEL_CHECK_NEAR(list.images()[0].dest.center().y, 60, 1e-5f);
    }
}

KEEL_TEST(ui_artwork_control_styles_and_tiny_geometry_keep_actual_ink_inside_their_faces) {
    auto store = std::make_shared<ImageStore>();
    auto id = store->create(cap(64));
    KEEL_REQUIRE(id.ok());
    DisplayList list;
    list.setImageStore(store);
    auto renderer = software();
    KEEL_REQUIRE(renderer != nullptr);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    Theme theme = visual::highContrast(Theme::defaultDark());
    theme.setMetric(theme::kMetricTrackOutline, 1000);
    theme.setMetric(artwork::kEnabled, 1); // also contain opaque image corners when explicitly re-enabled
    for (const auto style :
         {artwork::SliderStyle{nan, inf}, artwork::SliderStyle{-100, 1000}, artwork::SliderStyle{14, 48}}) {
        artwork::SliderLook look({id.value()}, style);
        for (const Rect box :
             {Rect{16, 16, 96, 24}, Rect{16, 16, 24, 96}, Rect{16, 16, 14, 1}, Rect{16, 16, 4, 4}}) {
            for (const float value : {0.0f, 1.0f, nan}) {
                LookState state;
                state.vertical = box.height > box.width;
                state.value = value;
                state.origin = inf;
                record(list, look, LookPart::Slider, box, state, theme);
                KEEL_CHECK(!list.empty());
                for (const auto& image : list.images()) {
                    KEEL_CHECK(inside(box, image.dest));
                }
                KEEL_CHECK(clearOutside(render(*renderer, list), box));
            }
        }
    }
    for (const float ratio : {nan, -100.0f, 100.0f}) {
        artwork::ToggleLook look({id.value()}, {ratio});
        for (const Rect box : {Rect{16, 16, 36, 20}, Rect{16, 16, 4, 4}, Rect{16, 16, 1, 4}}) {
            LookState state;
            state.value = nan;
            state.checked = true;
            record(list, look, LookPart::Toggle, box, state, theme);
            KEEL_CHECK(!list.empty());
            KEEL_CHECK(clearOutside(render(*renderer, list), box));
        }
    }
    artwork::SliderLook slider({id.value()});
    artwork::ToggleLook toggle({id.value()});
    for (const auto* look : std::array<const Look*, 2>{&slider, &toggle}) {
        for (const Rect bad : {Rect{0, 0, inf, 20}, Rect{nan, 0, 20, 20}, Rect{0, 0, -1, 20}}) {
            record(list, *look, look == &slider ? LookPart::Slider : LookPart::Toggle, bad);
            KEEL_CHECK(list.empty());
        }
    }
}

KEEL_TEST(ui_artwork_controls_high_contrast_and_disabled_states_keep_native_cues) {
    auto store = std::make_shared<ImageStore>();
    auto id = store->create(cap(64));
    KEEL_REQUIRE(id.ok());
    artwork::SliderLook slider({id.value()});
    artwork::ToggleLook toggle({id.value()});
    DisplayList list;
    list.setImageStore(store);
    for (const auto* look : std::array<const Look*, 2>{&slider, &toggle}) {
        const LookPart part = look == &slider ? LookPart::Slider : LookPart::Toggle;
        const Rect box = part == LookPart::Slider ? Rect{16, 48, 96, 24} : Rect{44, 50, 36, 20};
        LookState state;
        state.value = 0.75f;
        state.checked = true;
        state.enabled = false;
        record(list, *look, part, box, state);
        KEEL_REQUIRE_EQ(list.images().size(), std::size_t{1});
        KEEL_CHECK_NEAR(list.images()[0].opacity, 0.45f, 1e-6f);
        for (Theme theme :
             {visual::highContrast(Theme::defaultDark()), visual::highContrast(Theme::defaultLight())}) {
            record(list, *look, part, box, state, theme);
            KEEL_CHECK(list.images().empty());
            KEEL_CHECK(!list.empty());
        }
        Theme theme = Theme::defaultDark();
        theme.setMetric(artwork::kEnabled, 0);
        record(list, *look, part, box, state, theme);
        KEEL_CHECK(list.images().empty());
        state.enabled = true;
        record(list, *look, part, box, state);
        const Color idleEdge = list.paints()[list.commands()[list.commands().size() - 3].paint].color;
        state.hovered = true;
        state.pressed = true;
        record(list, *look, part, box, state);
        KEEL_CHECK(list.paints()[list.commands()[list.commands().size() - 3].paint].color != idleEdge);
    }
}

KEEL_TEST(ui_artwork_controls_missing_released_foreign_and_invalid_images_leave_vector_fallback) {
    auto store = std::make_shared<ImageStore>();
    auto id = store->create(cap(64));
    auto retired = store->create(cap(64));
    auto foreign = std::make_shared<ImageStore>();
    auto foreignId = foreign->create(cap(64));
    KEEL_REQUIRE(id.ok() && retired.ok() && foreignId.ok());
    store->release(retired.value());
    DisplayList list;
    list.setImageStore(store);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (const artwork::Image image :
         {artwork::Image{}, artwork::Image{retired.value()}, artwork::Image{foreignId.value()},
          artwork::Image{id.value(), {-0.1f, 0, 1, 1}}, artwork::Image{id.value(), {0, 0, nan, 1}}}) {
        artwork::SliderLook slider(image);
        artwork::ToggleLook toggle(image);
        for (const auto* look : std::array<const Look*, 2>{&slider, &toggle}) {
            record(list, *look, look == &slider ? LookPart::Slider : LookPart::Toggle, {16, 48, 96, 24});
            KEEL_CHECK(list.images().empty());
            KEEL_CHECK(!list.empty());
        }
    }
}

KEEL_TEST(ui_artwork_crops_cannot_round_past_either_normalized_source_edge) {
    auto store = std::make_shared<ImageStore>();
    auto id = store->create(cap(64));
    KEEL_REQUIRE(id.ok());
    DisplayList list;
    list.setImageStore(store);
    const float tiny = std::numeric_limits<float>::denorm_min();
    const float nearEdge = std::nextafter(1.0f, 0.0f);
    const float excess = std::nextafter(1.0f - nearEdge, 1.0f);
    for (const Rect crop : {Rect{1, 0, tiny, 1}, Rect{0, 1, 1, tiny}, Rect{nearEdge, 0, excess, 1},
                            Rect{0, nearEdge, 1, excess}}) {
        artwork::KnobLook knob({id.value(), crop});
        artwork::SliderLook slider({id.value(), crop});
        artwork::ToggleLook toggle({id.value(), crop});
        artwork::PanelLook panel({id.value(), crop});
        const std::array<const Look*, 4> looks{&knob, &slider, &toggle, &panel};
        const std::array<LookPart, 4> parts{LookPart::Knob, LookPart::Slider, LookPart::Toggle,
                                            LookPart::Panel};
        for (std::size_t i = 0; i < looks.size(); ++i) {
            record(list, *looks[i], parts[i], {16, 16, 96, 96});
            KEEL_CHECK(list.images().empty());
            KEEL_CHECK(!list.empty());
        }
    }
}

KEEL_TEST(ui_artwork_control_first_refusal_has_a_thumb_and_recreated_renderer_recovers) {
    for (const bool isSlider : {false, true}) {
        auto store = std::make_shared<ImageStore>();
        auto id = store->create(cap(300));
        KEEL_REQUIRE(id.ok());
        artwork::SliderLook slider({id.value()});
        artwork::ToggleLook toggle({id.value()});
        const Look& look = isSlider ? static_cast<const Look&>(slider) : static_cast<const Look&>(toggle);
        const LookPart part = isSlider ? LookPart::Slider : LookPart::Toggle;
        const Rect box = isSlider ? Rect{16, 48, 96, 24} : Rect{44, 50, 36, 20};
        const std::uint32_t x = isSlider ? 61u : 59u, y = isSlider ? 55u : 58u;
        DisplayList list;
        list.setImageStore(store);
        LookState state;
        state.value = 0.5f;
        record(list, look, part, box, state);
        auto small = software(256);
        KEEL_REQUIRE(small != nullptr);
        auto first = render(*small, list);
        KEEL_REQUIRE(!first.empty());
        KEEL_CHECK(!store->status(id.value()).ok());
        const auto* body = first.pixel(x, y); // away from the native pointer
        KEEL_CHECK(body[0] != 16 || body[1] != 16 || body[2] != 32);
        record(list, look, part, box, state);
        KEEL_CHECK_EQ(list.images().size(), std::size_t{1}); // refused id stays observed
        auto fresh = software();
        KEEL_REQUIRE(fresh != nullptr);
        KEEL_REQUIRE(!render(*fresh, list).empty());
        KEEL_CHECK(store->status(id.value()).ok());
        record(list, look, part, box, state);
        auto recovered = render(*fresh, list);
        KEEL_REQUIRE(!recovered.empty());
        KEEL_CHECK(recovered.pixel(x, y)[0] > 245 && recovered.pixel(x, y)[1] < 5);
    }
}

KEEL_TEST(ui_artwork_controls_atlas_release_and_image_updates_repaint_the_actual_scene) {
    for (const bool isSlider : {false, true}) {
        Scene scene;
        scene.setSize({128, 128});
        auto blocker = scene.images().create(cap(200, 0));
        auto id = scene.images().create(cap(200));
        KEEL_REQUIRE(blocker.ok() && id.ok());
        Element* control = nullptr;
        if (isSlider) {
            scene.addLook("test.material", std::make_shared<artwork::SliderLook>(artwork::Image{id.value()}));
            auto& slider = scene.root().emplace<Slider>(false);
            slider.setValue(0.5f);
            control = &slider;
            place(slider, {16, 48, 96, 24});
        } else {
            scene.addLook("test.material", std::make_shared<artwork::ToggleLook>(artwork::Image{id.value()}));
            auto& toggle = scene.root().emplace<Toggle>();
            control = &toggle;
            place(toggle, {44, 50, 36, 20});
        }
        control->setLook("test.material");
        DisplayList list;
        static_cast<void>(scene.paint(list));
        auto renderer = software(256);
        KEEL_REQUIRE(renderer != nullptr);
        KEEL_REQUIRE(!render(*renderer, list).empty());
        KEEL_CHECK(!scene.images().status(id.value()).ok());
        KEEL_CHECK(scene.needsPaint());
        static_cast<void>(scene.paint(list));
        KEEL_CHECK_EQ(list.images().size(), std::size_t{1});
        scene.images().release(blocker.value());
        KEEL_REQUIRE(!render(*renderer, list).empty());
        KEEL_CHECK(scene.images().status(id.value()).ok());
        KEEL_CHECK(scene.needsPaint());
        static_cast<void>(scene.paint(list));
        KEEL_REQUIRE(scene.images().update(id.value(), cap(80, 0, 255)).ok());
        KEEL_CHECK(scene.needsPaint());
        static_cast<void>(scene.paint(list));
        KEEL_REQUIRE_EQ(list.images().size(), std::size_t{1});
        KEEL_CHECK(list.images()[0].source.right() <= 80 && list.images()[0].source.bottom() <= 80);
        KEEL_REQUIRE(!render(*renderer, list).empty());
        scene.images().release(id.value());
        static_cast<void>(scene.paint(list));
        KEEL_CHECK(list.images().empty());
        KEEL_CHECK(!list.empty());
    }
}

KEEL_TEST(ui_artwork_slider_keeps_pointer_keyboard_semantic_edits_and_gesture_brackets) {
    base::NonRealtime nrt;
    auto fonts = text::FontLibrary::create(nrt);
    KEEL_REQUIRE(fonts.ok());
    for (const bool vertical : {false, true}) {
        std::array<int, 2> begins{}, ends{};
        std::array<std::vector<float>, 2> changes;
        Scene scene(fonts.value().get());
        scene.setSize({400, 250});
        auto id = scene.images().create(cap(64));
        KEEL_REQUIRE(id.ok());
        scene.addLook("test.material", std::make_shared<artwork::SliderLook>(artwork::Image{id.value()}));
        auto& plain = scene.root().emplace<Slider>(vertical);
        auto& material = scene.root().emplace<Slider>(vertical);
        material.setLook("test.material");
        const std::array<Slider*, 2> sliders{&plain, &material};
        for (std::size_t i = 0; i < sliders.size(); ++i) {
            auto& slider = *sliders[i];
            place(slider, vertical ? Rect{20 + static_cast<float>(i) * 180, 20, 24, 120}
                                   : Rect{20 + static_cast<float>(i) * 180, 20, 140, 24});
            slider.setAccessibleName("Level");
            slider.setOrigin(0.5f);
            slider.setDefaultValue(0.25f);
            slider.setValue(0.25f);
            slider.setOnGestureBegin([&, i] { ++begins[i]; });
            slider.setOnGestureEnd([&, i] { ++ends[i]; });
            slider.setOnChange([&, i](float value) { changes[i].push_back(value); });
        }
        scene.layoutIfNeeded();
        auto surface = scene.semanticSurface();
        for (auto* slider : sliders) {
            const Point center = slider->sceneBounds().center();
            scene.pointer(pointer(PointerKind::Down, center));
            KEEL_REQUIRE(slider->gestureActive());
            const float duringDrag = slider->value();
            KEEL_CHECK(!surface->perform(slider->semanticId(), action(SemanticAction::SetValue, 0.8f)).ok());
            scene.key(key(Key::Right));
            KEEL_CHECK_EQ(slider->value(), duringDrag);
            const Point moved = vertical ? Point{center.x, center.y - 24} : Point{center.x + 24, center.y};
            scene.pointer(pointer(PointerKind::Move, moved, PointerButton::None));
            scene.pointer(pointer(PointerKind::Up, moved));
            KEEL_CHECK(!slider->gestureActive());
            auto wheel = pointer(PointerKind::Wheel, center, PointerButton::None);
            wheel.wheelY = -1;
            scene.pointer(wheel);
            KEEL_REQUIRE(surface->perform(slider->semanticId(), action(SemanticAction::Focus)).ok());
            for (const Key value : {Key::Home, Key::Right, Key::End, Key::Left}) {
                scene.key(key(value));
            }
            auto reset = pointer(PointerKind::Down, center);
            reset.clickCount = 2;
            scene.pointer(reset);
            scene.pointer(pointer(PointerKind::Up, center));
            KEEL_CHECK_EQ(slider->value(), 0.25f);
            KEEL_REQUIRE(
                surface->perform(slider->semanticId(), action(SemanticAction::SetValue, 0.75f)).ok());
            KEEL_REQUIRE(surface->perform(slider->semanticId(), action(SemanticAction::Increment)).ok());
            scene.pointer(pointer(PointerKind::Down, center));
            scene.cancelPointer();
            KEEL_CHECK(!slider->gestureActive());
        }
        KEEL_CHECK(changes[0] == changes[1]);
        KEEL_CHECK_EQ(begins[0], begins[1]);
        KEEL_CHECK_EQ(ends[0], ends[1]);
        KEEL_CHECK_EQ(begins[0], ends[0]);
        KEEL_CHECK_EQ(plain.value(), material.value());
        KEEL_CHECK(plain.bounds().size() == material.bounds().size());
        SemanticNode a, b;
        KEEL_REQUIRE(surface->describe(plain.semanticId(), a) && surface->describe(material.semanticId(), b));
        KEEL_CHECK(a.role == SemanticRole::Slider && a.role == b.role);
        KEEL_CHECK(a.name == b.name && a.value == b.value && a.actions == b.actions);
        for (auto* slider : sliders) {
            const float before = slider->value();
            slider->setEnabled(false);
            KEEL_CHECK(!surface->perform(slider->semanticId(), action(SemanticAction::Increment)).ok());
            scene.pointer(pointer(PointerKind::Down, slider->sceneBounds().center()));
            scene.pointer(pointer(PointerKind::Up, slider->sceneBounds().center()));
            KEEL_CHECK_EQ(slider->value(), before);
        }
    }
}

KEEL_TEST(ui_artwork_toggle_keeps_pointer_keyboard_semantic_activation_and_labels) {
    base::NonRealtime nrt;
    auto fonts = text::FontLibrary::create(nrt);
    KEEL_REQUIRE(fonts.ok());
    std::array<std::vector<bool>, 2> changes;
    Scene scene(fonts.value().get());
    scene.setSize({400, 150});
    auto id = scene.images().create(cap(64));
    KEEL_REQUIRE(id.ok());
    scene.addLook("test.material", std::make_shared<artwork::ToggleLook>(artwork::Image{id.value()}));
    auto& plain = scene.root().emplace<Toggle>("Enabled");
    auto& material = scene.root().emplace<Toggle>("Enabled");
    material.setLook("test.material");
    const std::array<Toggle*, 2> toggles{&plain, &material};
    for (std::size_t i = 0; i < toggles.size(); ++i) {
        place(*toggles[i], {20 + static_cast<float>(i) * 180, 20, 150, 24});
        toggles[i]->setOnChange([&, i](bool checked) { changes[i].push_back(checked); });
    }
    scene.layoutIfNeeded();
    auto surface = scene.semanticSurface();
    for (auto* toggle : toggles) {
        const Point center = toggle->sceneBounds().center(); // label clicks remain ordinary control clicks
        scene.pointer(pointer(PointerKind::Down, center));
        scene.pointer(pointer(PointerKind::Up, center));
        KEEL_CHECK(toggle->checked());
        scene.pointer(pointer(PointerKind::Down, center));
        scene.pointer(pointer(PointerKind::Up, {390, 140}));
        KEEL_CHECK(toggle->checked());
        scene.pointer(pointer(PointerKind::Down, center, PointerButton::Secondary));
        scene.pointer(pointer(PointerKind::Up, center, PointerButton::Secondary));
        KEEL_CHECK(toggle->checked());
        KEEL_REQUIRE(surface->perform(toggle->semanticId(), action(SemanticAction::Focus)).ok());
        scene.key(key(Key::Space));
        KEEL_CHECK(!toggle->checked());
        scene.key(key(Key::Space, true));
        KEEL_CHECK(!toggle->checked());
        scene.key(key(Key::Enter));
        auto released = key(Key::Enter);
        released.kind = KeyKind::Up;
        scene.key(released);
        KEEL_CHECK(toggle->checked());
        KEEL_REQUIRE(surface->perform(toggle->semanticId(), action(SemanticAction::Toggle)).ok());
        KEEL_CHECK(!toggle->checked());
        KEEL_REQUIRE(surface->perform(toggle->semanticId(), action(SemanticAction::Invoke)).ok());
        KEEL_CHECK(toggle->checked());
        toggle->setChecked(false); // programmatic changes remain silent
    }
    KEEL_CHECK(changes[0] == changes[1]);
    KEEL_CHECK_EQ(changes[0].size(), std::size_t{5});
    KEEL_CHECK(plain.bounds().size() == material.bounds().size());
    KEEL_CHECK(plain.child(0).bounds().size() == material.child(0).bounds().size());
    SemanticNode a, b;
    KEEL_REQUIRE(surface->describe(plain.semanticId(), a) && surface->describe(material.semanticId(), b));
    KEEL_CHECK(a.role == SemanticRole::Toggle && a.role == b.role);
    KEEL_CHECK(a.name == "Enabled" && a.name == b.name && a.actions == b.actions);
    KEEL_CHECK(a.checked == b.checked);
    for (auto* toggle : toggles) {
        toggle->setEnabled(false);
        KEEL_CHECK(!surface->perform(toggle->semanticId(), action(SemanticAction::Toggle)).ok());
        scene.pointer(pointer(PointerKind::Down, toggle->sceneBounds().center()));
        scene.pointer(pointer(PointerKind::Up, toggle->sceneBounds().center()));
        KEEL_CHECK(!toggle->checked());
    }
    KEEL_CHECK_EQ(changes[0].size(), std::size_t{5});
    KEEL_CHECK_EQ(changes[1].size(), std::size_t{5});
}

KEEL_TEST(ui_artwork_control_indices_stay_visible_on_white_and_black_materials) {
    auto store = std::make_shared<ImageStore>();
    DisplayList list;
    list.setImageStore(store);
    auto renderer = software();
    KEEL_REQUIRE(renderer != nullptr);
    for (const std::uint8_t color : {std::uint8_t{0}, std::uint8_t{255}}) {
        auto id = store->create(cap(64, color, color, color));
        KEEL_REQUIRE(id.ok());
        artwork::SliderLook slider({id.value()});
        artwork::ToggleLook toggle({id.value()});
        for (const auto* look : std::array<const Look*, 2>{&slider, &toggle}) {
            const bool isSlider = look == &slider;
            LookState state;
            state.value = 0.5f;
            Theme theme = Theme::defaultLight();
            theme.setColor(look::ink::kPointer, Color::white());
            record(list, *look, isSlider ? LookPart::Slider : LookPart::Toggle,
                   isSlider ? Rect{16, 48, 96, 24} : Rect{44, 50, 36, 20}, state, theme);
            auto pixels = render(*renderer, list);
            KEEL_REQUIRE(!pixels.empty());
            const std::uint32_t centerX = isSlider ? 64u : 62u;
            bool white = false, black = false;
            for (std::uint32_t y = 58; y < 62; ++y) {
                for (std::uint32_t x = centerX - 3; x < centerX + 3; ++x) {
                    const auto* pixel = pixels.pixel(x, y);
                    white = white || (pixel[0] > 240 && pixel[1] > 240 && pixel[2] > 240);
                    black = black || (pixel[0] < 128 && pixel[1] < 128 && pixel[2] < 128);
                }
            }
            KEEL_CHECK(white && black);
        }
        store->release(id.value());
    }
}

KEEL_TEST(ui_artwork_control_scene_recording_reuses_storage_and_high_contrast_removes_images) {
    base::NonRealtime nrt;
    auto fonts = text::FontLibrary::create(nrt);
    KEEL_REQUIRE(fonts.ok());
    Scene scene(fonts.value().get());
    scene.setSize({300, 180});
    auto id = scene.images().create(cap(64));
    KEEL_REQUIRE(id.ok());
    scene.addLook("test.slider", std::make_shared<artwork::SliderLook>(artwork::Image{id.value()}));
    scene.addLook("test.toggle", std::make_shared<artwork::ToggleLook>(artwork::Image{id.value()}));
    auto& slider = scene.root().emplace<Slider>(true);
    slider.setLook("test.slider");
    slider.setOrigin(0.5f);
    slider.setValue(0.75f);
    place(slider, {20, 20, 24, 120});
    auto& toggle = scene.root().emplace<Toggle>("Power", true);
    toggle.setLook("test.toggle");
    place(toggle, {80, 30, 150, 24});
    DisplayList list;
    static_cast<void>(scene.paint(list));
    static_cast<void>(scene.paint(list));
    auto before = base::guard::allocationCount();
    static_cast<void>(scene.paint(list));
    KEEL_CHECK_EQ(base::guard::allocationCount() - before, std::uint64_t{0});
    KEEL_CHECK_EQ(list.images().size(), std::size_t{2});
    scene.setTheme(visual::highContrast(Theme::defaultDark()));
    static_cast<void>(scene.paint(list));
    static_cast<void>(scene.paint(list));
    before = base::guard::allocationCount();
    static_cast<void>(scene.paint(list));
    KEEL_CHECK_EQ(base::guard::allocationCount() - before, std::uint64_t{0});
    KEEL_CHECK(list.images().empty());
}
