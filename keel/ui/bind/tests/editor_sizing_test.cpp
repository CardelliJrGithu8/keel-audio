// Editor sizing: what each resizing policy allows at every monitor scale, and the properties a host
// relies on - asking twice gives one answer, a size comes back through its geometry unchanged, and a
// proposal that is not below the smallest size is never grown.

#include <keel/testing/test.hpp>
#include <keel/ui/bind/editor_sizing.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

constexpr float kScales[] = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.5f, 3.0f};
constexpr Size kPreferred{612.5f, 388.25f};

[[nodiscard]] SizePolicy reflow() {
    SizePolicy policy;
    policy.resizing = Resizing::Reflow;
    return policy;
}

[[nodiscard]] SizePolicy zoom(float lowest, float highest) {
    SizePolicy policy;
    policy.resizing = Resizing::Zoom;
    policy.minimumZoom = lowest;
    policy.maximumZoom = highest;
    return policy;
}

struct Violations {
    int unstable = 0;   ///< fit(fit(p)) differs from fit(p)
    int roundTrips = 0; ///< pixels(geometry(fit(p))) differs from fit(p)
    int grown = 0;      ///< a proposal no smaller than the smallest size came back larger on an axis
    int checked = 0;
};

[[nodiscard]] Violations sweep(const EditorSizing& sizing) {
    Violations v;
    for (const float scale : kScales) {
        const PixelSize smallest = sizing.fit({1u, 1u}, scale);
        for (std::uint32_t width = 1; width < 4200; width += 97) {
            for (std::uint32_t height = 1; height < 4200; height += 89) {
                const PixelSize once = sizing.fit({width, height}, scale);
                ++v.checked;
                if (!(sizing.fit(once, scale) == once)) {
                    ++v.unstable;
                }
                if (!(sizing.pixels(sizing.geometry(once, scale), scale) == once)) {
                    ++v.roundTrips;
                }
                if (width >= smallest.width && height >= smallest.height && (once.width > width || once.height > height)) {
                    ++v.grown;
                }
            }
        }
    }
    return v;
}

} // namespace

KEEL_TEST(ui_editor_sizing_fixed_is_the_preferred_size) {
    const EditorSizing sizing(SizePolicy{}, kPreferred);
    KEEL_CHECK_FALSE(sizing.resizable());
    KEEL_CHECK_FALSE(sizing.keepsAspectRatio());
    for (const float scale : kScales) {
        const PixelSize expected{static_cast<std::uint32_t>(std::lround(612.5 * scale)), static_cast<std::uint32_t>(std::lround(388.25 * scale))};
        KEEL_CHECK(sizing.fit({10u, 10u}, scale) == expected);
        KEEL_CHECK(sizing.fit({5000u, 3000u}, scale) == expected);
        KEEL_CHECK(sizing.pixels({{100.0f, 100.0f}, 3.0f}, scale) == expected);
    }
    KEEL_CHECK(sizing.restore({{900.0f, 700.0f}, 2.0f}) == (EditorGeometry{kPreferred, 1.0f}));
    KEEL_CHECK(sizing.minimumClient() == kPreferred);
    KEEL_CHECK(sizing.maximumClient() == kPreferred);
}

KEEL_TEST(ui_editor_sizing_reflow_holds_each_axis_to_its_limits) {
    SizePolicy policy = reflow();
    policy.maximum = {1200.0f, 0.0f}; // the width is limited, the height only by the window
    const EditorSizing sizing(policy, kPreferred);
    KEEL_CHECK(sizing.resizable());
    KEEL_CHECK_FALSE(sizing.keepsAspectRatio());
    // Inside the limits a proposal is taken as it is.
    KEEL_CHECK(sizing.fit({800u, 500u}, 1.0f) == (PixelSize{800u, 500u}));
    // Below the minimum - the preferred size, since the policy named none - each axis stops there.
    KEEL_CHECK(sizing.fit({100u, 100u}, 1.0f) == (PixelSize{613u, 389u}));
    KEEL_CHECK(sizing.fit({100u, 900u}, 2.0f) == (PixelSize{1225u, 900u}));
    // Above the maximum width it stops; the height stops at the window limit.
    KEEL_CHECK(sizing.fit({5000u, 20000u}, 1.0f) == (PixelSize{1200u, EditorSizing::kMaximumPixels}));
    KEEL_CHECK(sizing.fit({5000u, 700u}, 1.5f) == (PixelSize{1800u, 700u}));
    // The geometry is the layout in device-independent pixels, and it comes back to its pixels.
    const EditorGeometry geometry = sizing.geometry({1000u, 640u}, 1.5f);
    KEEL_CHECK_NEAR(geometry.layout.width, 666.667f, 1e-3f);
    KEEL_CHECK_NEAR(geometry.layout.height, 426.667f, 1e-3f);
    KEEL_CHECK_EQ(geometry.zoom, 1.0f);
    KEEL_CHECK(sizing.pixels(geometry, 1.5f) == (PixelSize{1000u, 640u}));
    // On a monitor at twice that scale the same layout takes twice the pixels.
    KEEL_CHECK(sizing.pixels(geometry, 3.0f) == (PixelSize{2000u, 1280u}));
    KEEL_CHECK(sizing.minimumClient() == kPreferred);
    KEEL_CHECK(sizing.maximumClient() == Size(1200.0f, 0.0f));
}

KEEL_TEST(ui_editor_sizing_reflow_can_keep_its_proportions) {
    SizePolicy policy = reflow();
    policy.keepAspectRatio = true;
    policy.maximum = {1837.5f, 0.0f};
    const EditorSizing sizing(policy, {600.0f, 400.0f});
    KEEL_CHECK(sizing.keepsAspectRatio());
    KEEL_CHECK(sizing.aspectRatio() == (PixelSize{3u, 2u}));
    // A wide proposal takes the width its height allows, a tall one the height its width allows.
    KEEL_CHECK(sizing.fit({1200u, 600u}, 1.0f) == (PixelSize{900u, 600u}));
    KEEL_CHECK(sizing.fit({900u, 1000u}, 1.0f) == (PixelSize{900u, 600u}));
    // Never below the preferred size, never past the maximum, and 3:2 to the pixel.
    KEEL_CHECK(sizing.fit({300u, 200u}, 1.0f) == (PixelSize{600u, 400u}));
    KEEL_CHECK(sizing.fit({9000u, 9000u}, 1.0f) == (PixelSize{1837u, 1225u}));
}

KEEL_TEST(ui_editor_sizing_zoom_magnifies_the_preferred_layout) {
    const EditorSizing sizing(zoom(0.75f, 2.0f), {500.0f, 300.0f});
    KEEL_CHECK(sizing.resizable());
    KEEL_CHECK(sizing.keepsAspectRatio());
    KEEL_CHECK(sizing.aspectRatio() == (PixelSize{5u, 3u}));
    // At a monitor scale of 1.5 the preferred layout is 750 x 450 pixels; half as big again is zoom 1.5.
    const PixelSize big = sizing.fit({1125u, 900u}, 1.5f);
    KEEL_CHECK(big == (PixelSize{1125u, 675u}));
    const EditorGeometry zoomed = sizing.geometry(big, 1.5f);
    KEEL_CHECK(zoomed.layout == Size(500.0f, 300.0f));
    KEEL_CHECK_NEAR(zoomed.zoom, 1.5f, 1e-6f);
    KEEL_CHECK(sizing.pixels(zoomed, 1.5f) == big);
    KEEL_CHECK(sizing.pixels(zoomed, 1.0f) == (PixelSize{750u, 450u}));
    KEEL_CHECK(EditorSizing::client(zoomed) == Size(750.0f, 450.0f));
    // The zoom range holds at both ends.
    KEEL_CHECK(sizing.fit({10u, 10u}, 1.0f) == (PixelSize{375u, 225u}));
    KEEL_CHECK(sizing.fit({5000u, 5000u}, 1.0f) == (PixelSize{1000u, 600u}));
    KEEL_CHECK(sizing.minimumClient() == Size(375.0f, 225.0f));
    KEEL_CHECK(sizing.maximumClient() == Size(1000.0f, 600.0f));
}

KEEL_TEST(ui_editor_sizing_answers_a_host_consistently) {
    SizePolicy limited = reflow();
    limited.minimum = {400.0f, 0.0f};
    limited.maximum = {1500.0f, 1100.0f};
    SizePolicy proportional = reflow();
    proportional.keepAspectRatio = true;
    const std::vector<EditorSizing> sizings = {
        EditorSizing(SizePolicy{}, kPreferred),
        EditorSizing(reflow(), kPreferred),
        EditorSizing(limited, kPreferred),
        EditorSizing(proportional, kPreferred),
        EditorSizing(proportional, {200.0f, 900.0f}),
        EditorSizing(zoom(0.5f, 2.0f), kPreferred),
        EditorSizing(zoom(1.0f, 1.0f), kPreferred),
        EditorSizing(zoom(0.25f, 4.0f), {1000.0f, 90.0f}),
    };
    for (const EditorSizing& sizing : sizings) {
        const Violations v = sweep(sizing);
        KEEL_CHECK(v.checked > 10000);
        KEEL_CHECK_EQ(v.unstable, 0);
        KEEL_CHECK_EQ(v.roundTrips, 0);
        KEEL_CHECK_EQ(v.grown, 0);
    }
}

KEEL_TEST(ui_editor_sizing_restores_what_was_stored_within_the_policy) {
    const EditorSizing zoomed(zoom(0.75f, 2.0f), {500.0f, 300.0f});
    KEEL_CHECK_EQ(zoomed.restore({{1.0f, 1.0f}, 3.0f}).zoom, 2.0f);
    KEEL_CHECK_EQ(zoomed.restore({{}, 0.5f}).zoom, 0.75f);
    KEEL_CHECK_EQ(zoomed.restore({{}, std::numeric_limits<float>::quiet_NaN()}).zoom, 1.0f);
    KEEL_CHECK(zoomed.restore({{9.0f, 9.0f}, 1.25f}).layout == Size(500.0f, 300.0f));

    SizePolicy policy = reflow();
    policy.maximum = {1200.0f, 0.0f};
    const EditorSizing reflowing(policy, kPreferred);
    KEEL_CHECK(reflowing.restore({{800.0f, 500.0f}, 1.0f}) == (EditorGeometry{{800.0f, 500.0f}, 1.0f}));
    KEEL_CHECK(reflowing.restore({{5000.0f, 300.0f}, 1.0f}) == (EditorGeometry{{1200.0f, 389.0f}, 1.0f}));
    KEEL_CHECK(reflowing.restore({{0.0f, 0.0f}, 1.0f}) == (EditorGeometry{{613.0f, 389.0f}, 1.0f}));
    KEEL_CHECK(reflowing.restore({{std::numeric_limits<float>::infinity(), 5.0f}, 1.0f}) == (EditorGeometry{{613.0f, 389.0f}, 1.0f}));

    const EditorSizing fixed(SizePolicy{}, kPreferred);
    KEEL_CHECK(fixed.restore({{800.0f, 500.0f}, 1.5f}) == (EditorGeometry{kPreferred, 1.0f}));
}

// A product that moves from Zoom to Reflow finds projects saved under Zoom: a layout, the preferred
// one, and the zoom the person had. Reflow reopens them at what the person saw, the layout times the
// zoom, and not at the unzoomed layout (Spectral Scrambler, KEEL_AUDIT.md 2.8: 960 x 948 on an
// 800-dip screen).
KEEL_TEST(ui_editor_sizing_reflow_restores_a_zoomed_geometry_at_the_size_it_was_seen) {
    SizePolicy policy = reflow();
    policy.minimum = {360.0f, 240.0f};
    const EditorSizing sizing(policy, {970.0f, 740.0f});
    // Saved by the Zoom build at three quarters: 720 x 711 dips, which is what reopens.
    const EditorGeometry zoomed{{960.0f, 948.0f}, 0.75f};
    const EditorGeometry seen = sizing.restore(zoomed);
    std::printf("      stored %.0f x %.0f at zoom %.2f reopens at %.0f x %.0f, zoom %.2f\n", static_cast<double>(zoomed.layout.width),
                static_cast<double>(zoomed.layout.height), static_cast<double>(zoomed.zoom), static_cast<double>(seen.layout.width),
                static_cast<double>(seen.layout.height), static_cast<double>(seen.zoom));
    KEEL_CHECK(seen == (EditorGeometry{{720.0f, 711.0f}, 1.0f}));
    KEEL_CHECK(EditorSizing::client(seen) == EditorSizing::client(zoomed));
    // And it is a size the host is then given unchanged, at any monitor scale.
    for (const float scale : kScales) {
        const PixelSize pixels = sizing.pixels(seen, scale);
        KEEL_CHECK(sizing.fit(pixels, scale) == pixels);
    }
    // Magnified, the same: 1.25 of 800 x 600 is 1000 x 750.
    KEEL_CHECK(sizing.restore({{800.0f, 600.0f}, 1.25f}) == (EditorGeometry{{1000.0f, 750.0f}, 1.0f}));
    // What this policy stores itself has a zoom of 1 and comes back as it was.
    KEEL_CHECK(sizing.restore({{800.0f, 600.0f}, 1.0f}) == (EditorGeometry{{800.0f, 600.0f}, 1.0f}));
    // A zoom that is not a number is 1; one past anything a policy produces is held to the range; the
    // result is held to the policy's own limits as any stored size is.
    KEEL_CHECK(sizing.restore({{800.0f, 600.0f}, std::numeric_limits<float>::quiet_NaN()}) == (EditorGeometry{{800.0f, 600.0f}, 1.0f}));
    KEEL_CHECK(sizing.restore({{800.0f, 600.0f}, 0.0f}) == (EditorGeometry{{800.0f, 600.0f}, 1.0f}));
    KEEL_CHECK(sizing.restore({{1000.0f, 1000.0f}, 100.0f}) == (EditorGeometry{{8000.0f, 8000.0f}, 1.0f}));
    KEEL_CHECK(sizing.restore({{400.0f, 300.0f}, 0.5f}) == (EditorGeometry{{360.0f, 240.0f}, 1.0f}));

    // Holding its proportions, Reflow keeps them at the magnified width.
    SizePolicy proportional = reflow();
    proportional.keepAspectRatio = true;
    const EditorSizing held(proportional, {600.0f, 400.0f});
    KEEL_CHECK(held.restore({{600.0f, 400.0f}, 1.5f}) == (EditorGeometry{{900.0f, 600.0f}, 1.0f}));
}

// Inside your Head, measured 2026-10-21 on a 2560 x 1600 screen at 200 %: an editor preferring
// 1280 x 800 that zooms 0.75 to 2 restored to the whole screen, and a host's frame with a title bar
// could not hold it, so its bottom strip was cut off.
KEEL_TEST(ui_editor_sizing_an_editor_with_nothing_recorded_opens_within_its_room) {
    const EditorSizing sizing(zoom(0.75f, 2.0f), {1280.0f, 800.0f});
    const EditorGeometry nothing{};
    KEEL_CHECK_FALSE(EditorSizing::recorded(nothing));
    KEEL_CHECK(sizing.pixels(sizing.restore(nothing), 2.0f) == (PixelSize{2560u, 1600u})); // what it opened at
    // The work area of that screen with its taskbar hidden, and with one 48 dips high.
    const struct {
        PixelSize workArea;
        PixelSize room;
        PixelSize opens;
    } cases[] = {
        {{2560u, 1600u}, {2528u, 1440u}, {2304u, 1440u}},
        {{2560u, 1504u}, {2528u, 1344u}, {2151u, 1344u}},
    };
    for (const auto& c : cases) {
        const PixelSize room = EditorSizing::room(c.workArea, 2.0f);
        const EditorGeometry opened = sizing.opening(nothing, room, 2.0f);
        const PixelSize pixels = sizing.pixels(opened, 2.0f);
        std::printf("      work area %u x %u: room %u x %u, opens at %u x %u, zoom %.4f\n", c.workArea.width, c.workArea.height, room.width,
                    room.height, pixels.width, pixels.height, static_cast<double>(opened.zoom));
        KEEL_CHECK(room == c.room);
        KEEL_CHECK(pixels == c.opens);
        KEEL_CHECK(opened.layout == Size(1280.0f, 800.0f));
        KEEL_CHECK(sizing.fit(pixels, 2.0f) == pixels); // a size the host is then given unchanged
    }
    // A screen with room for it: the preferred size, exactly as restore gives it.
    KEEL_CHECK(sizing.opening(nothing, EditorSizing::room({3840u, 2160u}, 2.0f), 2.0f) == sizing.restore(nothing));
    // A screen too small even for the smallest zoom: the smallest, which is all the policy allows.
    KEEL_CHECK(sizing.pixels(sizing.opening(nothing, EditorSizing::room({1600u, 900u}, 2.0f), 2.0f), 2.0f) == (PixelSize{1920u, 1200u}));
    // Nobody could say how big the screen is: as before.
    KEEL_CHECK(sizing.opening(nothing, {}, 2.0f) == sizing.restore(nothing));
}

KEEL_TEST(ui_editor_sizing_a_recorded_size_and_a_fixed_editor_open_as_they_are) {
    const PixelSize tiny{200u, 150u};
    // A zoom someone chose, even one the room cannot hold.
    const EditorSizing zoomed(zoom(0.75f, 2.0f), {1280.0f, 800.0f});
    const EditorGeometry chosen{{1280.0f, 800.0f}, 1.5f};
    KEEL_CHECK(EditorSizing::recorded(chosen));
    KEEL_CHECK(zoomed.opening(chosen, tiny, 1.0f) == zoomed.restore(chosen));
    KEEL_CHECK_EQ(zoomed.opening(chosen, tiny, 1.0f).zoom, 1.5f);
    // A layout someone chose.
    SizePolicy policy = reflow();
    policy.minimum = {320.0f, 200.0f};
    const EditorSizing reflowing(policy, {900.0f, 700.0f});
    const EditorGeometry dragged{{1000.0f, 760.0f}, 1.0f};
    KEEL_CHECK(reflowing.opening(dragged, tiny, 1.0f) == (EditorGeometry{{1000.0f, 760.0f}, 1.0f}));
    // A fixed editor has one size and keeps it.
    const EditorSizing fixed(SizePolicy{}, {1280.0f, 800.0f});
    KEEL_CHECK(fixed.opening({}, tiny, 2.0f) == (EditorGeometry{{1280.0f, 800.0f}, 1.0f}));
    // A layout with no height, or a height that is not a number, records nothing.
    KEEL_CHECK_FALSE(EditorSizing::recorded({{900.0f, 0.0f}, 1.0f}));
    KEEL_CHECK_FALSE(EditorSizing::recorded({{std::numeric_limits<float>::quiet_NaN(), 700.0f}, 1.0f}));
    KEEL_CHECK(reflowing.pixels(reflowing.opening({{900.0f, 0.0f}, 1.0f}, tiny, 1.0f), 1.0f) == (PixelSize{320u, 200u}));
}

KEEL_TEST(ui_editor_sizing_the_room_is_the_work_area_less_a_hosts_frame) {
    KEEL_CHECK(EditorSizing::room({1280u, 752u}, 1.0f) == (PixelSize{1264u, 672u}));
    KEEL_CHECK(EditorSizing::room({2560u, 1600u}, 2.0f) == (PixelSize{2528u, 1440u}));
    KEEL_CHECK(EditorSizing::room({1920u, 1040u}, 1.25f) == (PixelSize{1900u, 940u}));
    // 20.8 x 104 pixels of frame at 1.3: the frame takes the whole pixel, and 104 is 104.
    KEEL_CHECK(EditorSizing::room({1000u, 1000u}, 1.3f) == (PixelSize{979u, 896u}));
    KEEL_CHECK(EditorSizing::room({10u, 10u}, 2.0f) == (PixelSize{1u, 1u}));
    KEEL_CHECK(EditorSizing::room({0u, 1000u}, 1.0f) == PixelSize{});
    KEEL_CHECK(EditorSizing::room({1000u, 1000u}, std::numeric_limits<float>::quiet_NaN()) == (PixelSize{984u, 920u}));
}

// Every policy, at every scale, in rooms from far too small to more than enough: what opens is the
// largest allowed size within both the room and the preferred size, and a size the host keeps.
KEEL_TEST(ui_editor_sizing_opening_is_the_largest_allowed_size_within_the_room) {
    SizePolicy limited = reflow();
    limited.minimum = {400.0f, 250.0f};
    limited.maximum = {1500.0f, 1100.0f};
    SizePolicy proportional = reflow();
    proportional.keepAspectRatio = true;
    proportional.minimum = {300.0f, 0.0f};
    const std::vector<EditorSizing> sizings = {
        EditorSizing(limited, {1280.0f, 800.0f}),       EditorSizing(proportional, kPreferred),
        EditorSizing(zoom(0.75f, 2.0f), {1280.0f, 800.0f}), EditorSizing(zoom(0.5f, 2.0f), kPreferred),
        EditorSizing(zoom(1.25f, 2.0f), kPreferred),     EditorSizing(zoom(0.25f, 4.0f), {1000.0f, 90.0f}),
    };
    int checked = 0;
    int shrunk = 0;
    int floored = 0;
    int outside = 0;  ///< larger than the room although the smallest size fits it, or than the preferred size
    int notLargest = 0;
    int unstable = 0;
    for (const EditorSizing& sizing : sizings) {
        for (const float scale : kScales) {
            const PixelSize wanted = sizing.pixels(sizing.restore({}), scale);
            const PixelSize smallest = sizing.fit({1u, 1u}, scale);
            for (std::uint32_t width = 50; width < 4200; width += 61) {
                for (std::uint32_t height = 50; height < 4200; height += 59) {
                    const PixelSize room{width, height};
                    const PixelSize got = sizing.pixels(sizing.opening({}, room, scale), scale);
                    ++checked;
                    if (!(sizing.fit(got, scale) == got)) {
                        ++unstable;
                    }
                    if (got.width > wanted.width || got.height > wanted.height) {
                        ++outside;
                    }
                    if (!(got == wanted)) {
                        ++shrunk;
                    }
                    if (!sizing.keepsAspectRatio()) {
                        // Each axis on its own: the room or the preferred size, whichever is less,
                        // unless that is below the smallest.
                        const std::uint32_t w = std::max(std::min(wanted.width, room.width), smallest.width);
                        const std::uint32_t h = std::max(std::min(wanted.height, room.height), smallest.height);
                        if (!(got == PixelSize{w, h})) {
                            ++notLargest;
                        }
                        continue;
                    }
                    if (room.width < smallest.width || room.height < smallest.height) {
                        ++floored;
                        if (!(got == smallest)) {
                            ++notLargest;
                        }
                        continue;
                    }
                    if (got.width > room.width || got.height > room.height) {
                        ++outside;
                    }
                    // One pixel wider, in proportion, no longer fits the room or the preferred size.
                    const PixelSize wider = sizing.fit({got.width + 1u, EditorSizing::kMaximumPixels}, scale);
                    if (wider.width > got.width && wider.width <= std::min(room.width, wanted.width) &&
                        wider.height <= std::min(room.height, wanted.height)) {
                        ++notLargest;
                    }
                }
            }
        }
    }
    std::printf("      %d openings: %d shrunk to their room, %d rooms below the smallest size\n", checked, shrunk, floored);
    KEEL_CHECK(checked > 100000);
    KEEL_CHECK(shrunk > checked / 4);
    KEEL_CHECK(shrunk < checked);
    KEEL_CHECK(floored > 0);
    KEEL_CHECK_EQ(outside, 0);
    KEEL_CHECK_EQ(notLargest, 0);
    KEEL_CHECK_EQ(unstable, 0);
}

KEEL_TEST(ui_editor_sizing_resolves_limits_that_cannot_all_hold) {
    // A maximum below the minimum is raised to it.
    SizePolicy crossed = reflow();
    crossed.minimum = {800.0f, 600.0f};
    crossed.maximum = {400.0f, 300.0f};
    const EditorSizing sizing(crossed, {500.0f, 400.0f});
    KEEL_CHECK(sizing.fit({100u, 100u}, 1.0f) == (PixelSize{800u, 600u}));
    KEEL_CHECK(sizing.fit({2000u, 2000u}, 1.0f) == (PixelSize{800u, 600u}));
    // A zoom range given backwards is a single zoom.
    const EditorSizing backwards(zoom(1.5f, 0.5f), {400.0f, 200.0f});
    KEEL_CHECK(backwards.fit({1u, 1u}, 1.0f) == (PixelSize{600u, 300u}));
    KEEL_CHECK(backwards.fit({5000u, 5000u}, 1.0f) == (PixelSize{600u, 300u}));
    // A preferred size that is no size is one pixel, and nothing passes the window limit.
    const EditorSizing degenerate(reflow(), {0.0f, -3.0f});
    KEEL_CHECK(degenerate.fit({0u, 0u}, 1.0f) == (PixelSize{1u, 1u}));
    KEEL_CHECK(degenerate.fit({99999u, 99999u}, 1.0f) == (PixelSize{EditorSizing::kMaximumPixels, EditorSizing::kMaximumPixels}));
    // A scale that is not a number is taken as 1.
    KEEL_CHECK(EditorSizing(SizePolicy{}, {100.0f, 50.0f}).fit({}, std::numeric_limits<float>::quiet_NaN()) == (PixelSize{100u, 50u}));
}
