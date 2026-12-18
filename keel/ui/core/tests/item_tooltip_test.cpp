// Tooltips for the things an element paints itself (Element::tooltipAt): each key, jack or dial of
// one element gets a floating tooltip of its own. Asked for by High Wired Nerves (2026-09-25), whose
// rack paints every jack, dial and cable inside one element and whose keyboard paints its keys:
// the scene re-armed only when the hovered ELEMENT changed and read the text once, so one element
// could not tell its things apart, and the product explained them in a help strip instead.
//
// The rule these tests hold: a thing is a hover. Another thing hides the tooltip at once and waits
// the whole delay; the same thing changes nothing however the pointer moves inside it; a thing
// with no text shows nothing and asks for no frames; an element that does not answer is what it
// was before. The pictures at the end render through the software backend, as the widget gallery
// does, and are left in the working directory for a person to look at.

#include <keel/image/image.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/gpu/renderer.hpp>
#include <keel/ui/text/font.hpp>

#include <cstdint>
#include <cstdio>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

class Host final : public SceneHost {
public:
    void requestFrame() override { ++frames; }
    void cursorChanged(Cursor) override {}
    int frames = 0;
};

PointerEvent at(PointerKind kind, float x, float y, PointerButton button = PointerButton::None) {
    PointerEvent e;
    e.kind = kind;
    e.scenePosition = {x, y};
    e.button = button;
    return e;
}

/// A row of keys this element paints itself, `key` wide and as tall as it is, with no element per
/// key - a keyboard's keys, a rack's jacks. Each key's tooltip is its text, and a key whose text is
/// empty has nothing to say. Past the last key is the element's own: it answers false there, and
/// its tooltip() applies. `base` is added to every id, as an octave shift moves every key's note.
class Keys final : public Element {
public:
    Keys(std::vector<std::string> texts, float key) : texts_(std::move(texts)), key_(key) {}

    bool tooltipAt(Point local, TooltipItem& out) const override {
        ++asked;
        arrivedFull = arrivedFull || out.id != 0 || !out.text.empty(); // it is promised empty
        if (!localBounds().contains(local)) {
            return false;
        }
        const auto index = static_cast<std::size_t>(local.x / key_);
        if (index >= texts_.size()) {
            return false;
        }
        out.id = base + index;
        out.text = texts_[index];
        return true;
    }
    // A press on a key holds the pointer, as a keyboard's does while a note sounds.
    bool onPointer(const PointerEvent& e) override { return e.kind == PointerKind::Down || e.kind == PointerKind::Up; }
    void describe(SemanticNode& node) const override { node.role = SemanticRole::Group; }
    void paint(Painter& painter) override {
        const Theme& t = theme();
        painter.fillRect(localBounds(), t.color(theme::kColorSurface));
        text::FontLibrary* library = fonts();
        text::FontSpec spec;
        if (library != nullptr && !labels.empty()) {
            const ThemeFont& role = t.font(theme::kFontSmall);
            spec.sizePx = role.sizePx;
            spec.weight = role.weight;
            const auto id = library->defaultFont();
            spec.font = id.ok() ? id.value() : text::kNoFont;
        }
        StrokeStyle edge;
        edge.width = 1.0f;
        for (std::size_t i = 0; i < texts_.size(); ++i) {
            const Rect key{static_cast<float>(i) * key_ + 1.0f, 1.0f, key_ - 2.0f, size().height - 2.0f};
            painter.fillRoundedRect({key, 3.0f}, Color::hexRgb(0xe9e4d8));
            painter.strokeRoundedRect({key, 3.0f}, edge, Color::hexRgb(0x8a8578));
            if (spec.font != text::kNoFont && i < labels.size()) {
                GlyphRun run;
                const float width = text::layoutLine(*library, spec, labels[i], {0.0f, 0.0f}, run);
                painter.save();
                painter.translate(key.x + (key.width - width) * 0.5f, key.bottom() - 8.0f);
                painter.drawGlyphs(run, Color::hexRgb(0x3a3630));
                painter.restore();
            }
        }
    }

    /// The keys move - an octave shift, a new patch - with the pointer where it was. `tell` is the
    /// element saying so (Element::tooltipChanged).
    void replace(std::vector<std::string> texts, std::uint64_t newBase, bool tell) {
        texts_ = std::move(texts);
        base = newBase;
        if (tell) {
            tooltipChanged();
        }
    }
    /// Says the keys may have changed when nothing did.
    void touch() { tooltipChanged(); }

    std::uint64_t base = 60;
    mutable int asked = 0;
    mutable bool arrivedFull = false; ///< an answer came in holding something
    std::vector<std::string> labels;  ///< drawn at each key's foot when the scene has fonts

private:
    std::vector<std::string> texts_;
    float key_;
};

/// Places `e` absolutely at `x, y` in its parent, `w` by `h`.
void place(Element& e, float x, float y, float w, float h) {
    LayoutStyle& s = e.layoutStyle();
    s.position = Positioning::Absolute;
    s.offset = {x, y};
    s.width = w;
    s.height = h;
}

/// The keys every test below starts from: four of 40 dips at (30, 50), 60 tall, and 40 dips of the
/// element's own after them. Key 2 has nothing to say. Scene x of key k's centre: 50 + 40 k.
Keys& fourKeys(Scene& scene) {
    Keys& keys = scene.root().emplace<Keys>(std::vector<std::string>{"C4", "C#4", "", "D#4"}, 40.0f);
    place(keys, 30.0f, 50.0f, 200.0f, 60.0f);
    keys.setTooltip("The keyboard");
    return keys;
}

constexpr float kKeyY = 80.0f;
constexpr float keyX(int k) { return 50.0f + 40.0f * static_cast<float>(k); }

} // namespace

KEEL_TEST(ui_scene_item_tooltips_follow_the_thing_under_the_pointer) {
    Host host;
    Scene scene(nullptr, &host);
    scene.setSize({400.0f, 200.0f});
    Keys& keys = fourKeys(scene);
    scene.layoutIfNeeded();
    static_cast<void>(scene.frame(0.0));
    DisplayList list;

    // A key shows its own text once the pointer has rested on it for the delay.
    scene.pointer(at(PointerKind::Move, keyX(0), kKeyY));
    KEEL_REQUIRE(scene.hovered() == &keys);
    KEEL_CHECK(keys.asked > 0);
    KEEL_CHECK(scene.animating()); // pending: the host keeps framing
    static_cast<void>(scene.frame(0.3));
    KEEL_CHECK(!scene.tooltipVisible());
    static_cast<void>(scene.frame(0.7));
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "C4");
    const Rect first = scene.tooltipRect();
    KEEL_CHECK(first.x >= keyX(0));
    KEEL_CHECK(scene.bounds().contains(first));

    // Inside the same key: nothing hides, nothing moves, nothing is waited for, nothing repaints.
    static_cast<void>(scene.paint(list));
    const int framesBefore = host.frames;
    scene.pointer(at(PointerKind::Move, keyX(0) + 8.0f, kKeyY + 12.0f));
    scene.pointer(at(PointerKind::Move, keyX(0) - 15.0f, kKeyY - 25.0f));
    KEEL_CHECK(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "C4");
    KEEL_CHECK(scene.tooltipRect() == first);
    KEEL_CHECK(!scene.animating());
    KEEL_CHECK_EQ(host.frames, framesBefore);

    // Another key in the same element: hidden at once, and a whole new delay counted from when the
    // pointer reached it - moving about inside it does not start the delay again.
    scene.pointer(at(PointerKind::Move, keyX(1), kKeyY));
    KEEL_CHECK(scene.hovered() == &keys);
    KEEL_CHECK(!scene.tooltipVisible());
    KEEL_CHECK(scene.animating());
    static_cast<void>(scene.frame(1.0));
    KEEL_CHECK(!scene.tooltipVisible());
    scene.pointer(at(PointerKind::Move, keyX(1) + 6.0f, kKeyY + 6.0f));
    static_cast<void>(scene.frame(1.4));
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "C#4");
    KEEL_CHECK(scene.tooltipRect().x > first.x); // shown where the pointer rests now

    // A key with nothing to say shows nothing, and the scene asks for no frames on its account.
    scene.pointer(at(PointerKind::Move, keyX(2), kKeyY));
    KEEL_CHECK(!scene.tooltipVisible());
    KEEL_CHECK(!scene.animating());
    static_cast<void>(scene.frame(2.0));
    static_cast<void>(scene.frame(2.8));
    KEEL_CHECK(!scene.tooltipVisible());

    // The next key, then past the keys, where the element's own sentence applies, then back.
    scene.pointer(at(PointerKind::Move, keyX(3), kKeyY));
    static_cast<void>(scene.frame(3.5));
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "D#4");
    scene.pointer(at(PointerKind::Move, keyX(4), kKeyY));
    KEEL_CHECK(scene.hovered() == &keys);
    KEEL_CHECK(!scene.tooltipVisible());
    static_cast<void>(scene.frame(3.8));
    KEEL_CHECK(!scene.tooltipVisible());
    static_cast<void>(scene.frame(4.2));
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "The keyboard");
    scene.pointer(at(PointerKind::Move, keyX(3), kKeyY));
    KEEL_CHECK(!scene.tooltipVisible());
    static_cast<void>(scene.frame(4.9));
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "D#4");

    // A key ends the wait until the pointer is on another thing, and moving inside the same key is
    // not another thing; the next key is.
    KeyEvent k;
    k.kind = KeyKind::Down;
    k.key = Key::A;
    scene.key(k);
    KEEL_CHECK(!scene.tooltipVisible());
    scene.pointer(at(PointerKind::Move, keyX(3) + 5.0f, kKeyY + 5.0f));
    KEEL_CHECK(!scene.animating());
    static_cast<void>(scene.frame(6.0));
    KEEL_CHECK(!scene.tooltipVisible());
    scene.pointer(at(PointerKind::Move, keyX(0), kKeyY));
    static_cast<void>(scene.frame(6.7));
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "C4");

    // A press does the same, and letting go on the key it pressed does not bring the tooltip back.
    scene.pointer(at(PointerKind::Down, keyX(0), kKeyY, PointerButton::Primary));
    KEEL_CHECK(!scene.tooltipVisible());
    KEEL_CHECK(scene.captured() == &keys);
    scene.pointer(at(PointerKind::Up, keyX(0), kKeyY, PointerButton::Primary));
    KEEL_CHECK(!scene.animating());
    scene.pointer(at(PointerKind::Move, keyX(0) + 4.0f, kKeyY));
    static_cast<void>(scene.frame(8.0));
    KEEL_CHECK(!scene.tooltipVisible());

    // The things are not the element: its name for an assistive technology is its own sentence,
    // whichever key's tooltip is up.
    scene.pointer(at(PointerKind::Move, keyX(1), kKeyY));
    static_cast<void>(scene.frame(8.7));
    KEEL_REQUIRE(scene.tooltipText() == "C#4");
    SemanticTree tree;
    scene.semantics(tree);
    bool named = false;
    for (const SemanticNode& node : tree.nodes) {
        named = named || node.name == "The keyboard";
        KEEL_CHECK(node.name != "C#4");
    }
    KEEL_CHECK(named);

    // Every question arrived empty, as tooltipAt promises: nothing of the last answer, or of another
    // element's, leaks into the next.
    KEEL_CHECK(!keys.arrivedFull);
}

KEEL_TEST(ui_scene_item_tooltips_end_with_the_element) {
    // An element that leaves the scene takes its things' hover with it: put back, with the pointer
    // on the same key, that key's tooltip is a new hover and waits its delay, rather than being
    // taken for the one that was up when the element left.
    Host host;
    Scene scene(nullptr, &host);
    scene.setSize({400.0f, 200.0f});
    Keys& keys = fourKeys(scene);
    scene.layoutIfNeeded();
    static_cast<void>(scene.frame(0.0));
    scene.pointer(at(PointerKind::Move, keyX(1), kKeyY));
    static_cast<void>(scene.frame(0.7));
    KEEL_REQUIRE(scene.tooltipText() == "C#4");
    std::unique_ptr<Element> owned = scene.root().remove(keys);
    KEEL_REQUIRE(owned != nullptr);
    KEEL_CHECK(scene.hovered() == nullptr);
    scene.root().add(std::move(owned)); // the same element, at the same address
    scene.layoutIfNeeded();
    scene.pointer(at(PointerKind::Move, keyX(1) + 2.0f, kKeyY));
    KEEL_REQUIRE(scene.hovered() == &keys);
    KEEL_CHECK(!scene.tooltipVisible());
    KEEL_CHECK(scene.animating());
    static_cast<void>(scene.frame(1.4));
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "C#4");
}

KEEL_TEST(ui_scene_item_tooltips_reach_through_the_elements_children) {
    // Ink the element owns (pointer-transparent) leaves the pointer to it. A child that is a target
    // but has no tooltip asks its parent which key is under it, in the parent's coordinates, and
    // crossing between that child and the key it sits on is the same hover. A child with a tooltip
    // of its own keeps it, as every child always has.
    Host host;
    Scene scene(nullptr, &host);
    scene.setSize({400.0f, 200.0f});
    Keys& keys = fourKeys(scene);
    Element& ink = keys.emplace<Element>(); // the labels a keyboard paints over its keys
    place(ink, 0.0f, 0.0f, 200.0f, 60.0f);
    ink.setPointerTransparent(true);
    Element& badge = keys.emplace<Element>(); // a target without a tooltip, on key 1 (local x 40-80)
    place(badge, 45.0f, 10.0f, 30.0f, 20.0f);
    Element& own = keys.emplace<Element>(); // a control with its own sentence, on key 3 (x 120-160)
    place(own, 125.0f, 35.0f, 30.0f, 20.0f);
    own.setTooltip("Transpose");
    scene.layoutIfNeeded();
    static_cast<void>(scene.frame(0.0));
    double clock = 0.0;
    const auto rest = [&] {
        clock += 1.0;
        static_cast<void>(scene.frame(clock));
    };

    // Under the ink the pointer is the keys', and so are the tooltips.
    scene.pointer(at(PointerKind::Move, keyX(0), 70.0f));
    KEEL_REQUIRE(scene.hovered() == &keys);
    rest();
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "C4");

    // On the badge the hover is the badge, and the tooltip is the key under it: (85, 70) in the
    // scene is (55, 20) in the keys, key 1 - not (10, 10), the badge's own, which is key 0.
    scene.pointer(at(PointerKind::Move, 85.0f, 70.0f));
    KEEL_REQUIRE(scene.hovered() == &badge);
    KEEL_CHECK(!scene.tooltipVisible());
    rest();
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "C#4");
    const Rect onBadge = scene.tooltipRect();

    // Off the badge onto the rest of key 1: another element, the same thing, so the same hover.
    scene.pointer(at(PointerKind::Move, 95.0f, 90.0f));
    KEEL_REQUIRE(scene.hovered() == &keys);
    KEEL_CHECK(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "C#4");
    KEEL_CHECK(scene.tooltipRect() == onBadge);
    KEEL_CHECK(!scene.animating());

    // A child's own tooltip wins over the key it sits on, and the key's comes back beside it.
    scene.pointer(at(PointerKind::Move, 170.0f, 95.0f));
    KEEL_REQUIRE(scene.hovered() == &own);
    KEEL_CHECK(!scene.tooltipVisible());
    rest();
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "Transpose");
    scene.pointer(at(PointerKind::Move, 170.0f, 70.0f));
    KEEL_REQUIRE(scene.hovered() == &keys);
    KEEL_CHECK(!scene.tooltipVisible());
    rest();
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "D#4");
}

KEEL_TEST(ui_scene_item_tooltips_ask_again_when_the_things_move) {
    // Things can move under a pointer that does not: an octave shift, a new patch. The scene asks on
    // pointer moves and, between them, when the element says so (Element::tooltipChanged).
    Host host;
    Scene scene(nullptr, &host);
    scene.setSize({400.0f, 200.0f});
    Keys& keys = fourKeys(scene);
    Keys& other = scene.root().emplace<Keys>(std::vector<std::string>{"Elsewhere"}, 40.0f);
    place(other, 300.0f, 150.0f, 40.0f, 40.0f);
    scene.layoutIfNeeded();
    static_cast<void>(scene.frame(0.0));
    scene.pointer(at(PointerKind::Move, keyX(1), kKeyY));
    static_cast<void>(scene.frame(0.7));
    KEEL_REQUIRE(scene.tooltipText() == "C#4");
    const Rect shown = scene.tooltipRect();

    // Unannounced, nothing changes until the pointer moves: the scene does not poll.
    keys.replace({"C5", "C#5", "", "D#5"}, 72, false);
    static_cast<void>(scene.frame(1.5));
    KEEL_CHECK(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "C#4");

    // Announced: another thing is under the pointer, so it is a new hover with a whole delay.
    keys.touch();
    KEEL_CHECK(!scene.tooltipVisible());
    KEEL_CHECK(scene.animating());
    static_cast<void>(scene.frame(1.9));
    KEEL_CHECK(!scene.tooltipVisible());
    static_cast<void>(scene.frame(2.2));
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "C#5");
    KEEL_CHECK(scene.tooltipRect() == shown); // the pointer has not moved

    // Announced with the same thing still under the pointer: nothing hides, nothing re-arms.
    keys.touch();
    KEEL_CHECK(scene.tooltipVisible());
    KEEL_CHECK(!scene.animating());
    // An element the pointer is not over has nothing to do with this hover: its announcement does
    // not make the scene look again here, even at keys that have moved unannounced meanwhile.
    keys.replace({"C7", "C#7", "", "D#7"}, 96, false);
    other.replace({"Moved"}, 5, true);
    KEEL_CHECK(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "C#5");
    KEEL_CHECK(!scene.animating());
    keys.replace({"C5", "C#5", "", "D#5"}, 72, false); // as they were

    // While a press holds the pointer nothing shows, and an announcement waits for the release,
    // which asks again: the key under it has changed since the press, so its tooltip is due.
    scene.pointer(at(PointerKind::Down, keyX(1), kKeyY, PointerButton::Primary));
    KEEL_REQUIRE(scene.captured() == &keys);
    keys.replace({"C6", "C#6", "", "D#6"}, 84, true);
    KEEL_CHECK(!scene.tooltipVisible());
    KEEL_CHECK(!scene.animating());
    scene.pointer(at(PointerKind::Up, keyX(1), kKeyY, PointerButton::Primary));
    KEEL_CHECK(scene.animating());
    static_cast<void>(scene.frame(3.0));
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "C#6");

    // The thing and its text are read when the tooltip shows, not when the wait began. Keys that
    // moved during the wait, unannounced, show the one the pointer rests on now, and that one is the
    // hover from then on: moving inside it changes nothing. A thing that lost its words shows
    // nothing - not an empty box - and stops the host framing.
    scene.pointer(at(PointerKind::Move, keyX(3), kKeyY)); // D#6, id 87
    keys.replace({"C7", "C#7", "", "D#7, retuned"}, 96, false);
    static_cast<void>(scene.frame(3.7));
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "D#7, retuned");
    scene.pointer(at(PointerKind::Move, keyX(3) + 5.0f, kKeyY + 5.0f));
    KEEL_CHECK(scene.tooltipVisible());
    KEEL_CHECK(!scene.animating());
    scene.pointer(at(PointerKind::Move, keyX(0), kKeyY)); // C7, id 96
    KEEL_CHECK(scene.animating());
    keys.replace({"", "C#7", "", "D#7, retuned"}, 96, false);
    static_cast<void>(scene.frame(4.4));
    KEEL_CHECK(!scene.tooltipVisible());
    KEEL_CHECK(!scene.animating());
}

KEEL_TEST(ui_scene_an_element_that_does_not_answer_keeps_one_hover_as_before) {
    // What every element that does not opt in has always done, pinned so the per-item path cannot
    // leak into it: moving inside one element is one hover, the delay counts from entering it, and
    // a tooltip showing stays where it is. The existing tooltip tests hold the rest.
    Host host;
    Scene scene(nullptr, &host);
    scene.setSize({400.0f, 200.0f});
    Element& plain = scene.root().emplace<Element>();
    place(plain, 10.0f, 10.0f, 200.0f, 100.0f);
    plain.setTooltip("Gain in decibels");
    scene.layoutIfNeeded();
    static_cast<void>(scene.frame(0.0));

    TooltipItem untouched;
    untouched.id = 7;
    untouched.text = "kept";
    KEEL_CHECK_FALSE(plain.tooltipAt({20.0f, 20.0f}, untouched)); // the default answers nothing
    KEEL_CHECK_EQ(untouched.id, std::uint64_t{7});
    KEEL_CHECK(untouched.text == "kept");

    scene.pointer(at(PointerKind::Move, 20.0f, 20.0f));
    static_cast<void>(scene.frame(0.3));
    scene.pointer(at(PointerKind::Move, 90.0f, 60.0f));
    scene.pointer(at(PointerKind::Move, 150.0f, 90.0f));
    KEEL_CHECK(!scene.tooltipVisible());
    static_cast<void>(scene.frame(0.65)); // 0.65 s since it was entered, 0.35 since the last move
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "Gain in decibels");
    const Rect shown = scene.tooltipRect();
    DisplayList list;
    static_cast<void>(scene.paint(list));
    const int framesBefore = host.frames;
    scene.pointer(at(PointerKind::Move, 30.0f, 30.0f));
    scene.pointer(at(PointerKind::Move, 200.0f, 100.0f));
    KEEL_CHECK(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipRect() == shown);
    KEEL_CHECK(!scene.animating());
    KEEL_CHECK_EQ(host.frames, framesBefore);
}

KEEL_TEST(ui_scene_item_tooltips_obey_the_switch_the_wrapping_and_the_placement) {
    base::NonRealtime nrt;
    auto created = text::FontLibrary::create(nrt);
    KEEL_REQUIRE(created.ok());
    const std::unique_ptr<text::FontLibrary> fonts = std::move(created.value());
    Host host;
    Scene scene(fonts.get(), &host);
    scene.setSize({400.0f, 200.0f});
    // In the scene's bottom right corner, so a tooltip has no room below the pointer. Key 3 is help
    // of the length High Wired Nerves writes for a jack.
    const std::string help =
        "Pitch in: a cable here moves the oscillator's pitch in octaves, one volt to the octave, added "
        "to the knob. Drag from an output to patch it; drag the cable's end away to pull it out again.";
    Keys& keys = scene.root().emplace<Keys>(std::vector<std::string>{"C4", "C#4", "", help}, 40.0f);
    place(keys, 190.0f, 130.0f, 200.0f, 60.0f);
    scene.layoutIfNeeded();
    static_cast<void>(scene.frame(0.0));
    double clock = 0.0;
    const auto rest = [&] {
        clock += 1.0;
        static_cast<void>(scene.frame(clock));
    };

    // Switched off, no key shows anything or keeps the host framing; switched on, the next key does.
    scene.setTooltipsEnabled(false);
    scene.pointer(at(PointerKind::Move, 210.0f, 160.0f));
    KEEL_CHECK(!scene.animating());
    rest();
    KEEL_CHECK(!scene.tooltipVisible());
    scene.pointer(at(PointerKind::Move, 250.0f, 160.0f));
    KEEL_CHECK(!scene.animating());
    rest();
    KEEL_CHECK(!scene.tooltipVisible());
    scene.setTooltipsEnabled(true);
    scene.pointer(at(PointerKind::Move, 210.0f, 160.0f));
    rest();
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "C4");
    scene.setTooltipsEnabled(false); // and off again hides the one showing at once
    KEEL_CHECK(!scene.tooltipVisible());
    scene.setTooltipsEnabled(true);

    // The long one wraps, sits above the pointer because there is no room below, and stays inside
    // the scene - its ink as well as its box, which is the check that could fail.
    const Point pointer{345.0f, 185.0f};
    scene.pointer(at(PointerKind::Move, pointer.x, pointer.y));
    rest();
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == help);
    KEEL_CHECK(scene.tooltipLineCount() > 1);
    const Rect box = scene.tooltipRect();
    KEEL_CHECK(scene.bounds().contains(box));
    KEEL_CHECK(box.bottom() <= pointer.y);
    KEEL_CHECK(box.width <= scene.theme().metric(theme::kMetricTooltipWidth) + 16.0f);
    DisplayList list;
    static_cast<void>(scene.paint(list));
    std::size_t glyphs = 0;
    bool inside = true;
    for (const Command& c : list.commands()) {
        if (c.kind != CommandKind::DrawGlyphs) {
            continue; // the keys paint no text here: every glyph is the tooltip's
        }
        const GlyphRunRange& range = list.glyphRuns()[c.geometry];
        const Transform& transform = list.transforms()[c.transform];
        for (std::uint32_t i = 0; i < range.count; ++i) {
            inside = inside && box.contains(transform.apply(list.glyphs()[range.begin + i].position));
            ++glyphs;
        }
    }
    KEEL_CHECK(glyphs > 100);
    KEEL_CHECK(inside);
}

namespace {

std::unique_ptr<gpu::Renderer> softwareRenderer(const base::NonRealtime& nrt, text::FontLibrary& fonts) {
    gpu::RendererOptions options;
    options.backend = gpu::Backend::Software;
    auto created = gpu::Renderer::create(nrt, options);
    if (!created.ok()) {
        return nullptr;
    }
    created.value()->setGlyphRasterizer(&fonts.rasterizer());
    return std::move(created.value());
}

/// Paints the scene and renders it whole, as an editor-shot tool does; empty on failure.
image::Image shoot(Scene& scene, gpu::Renderer& renderer) {
    DisplayList list;
    static_cast<void>(scene.paint(list));
    auto target = renderer.createOffscreenTarget(static_cast<std::uint32_t>(scene.size().width),
                                                 static_cast<std::uint32_t>(scene.size().height));
    if (!target.ok()) {
        return {};
    }
    gpu::RenderParams params;
    params.clearColor = scene.theme().color(theme::kColorBackground);
    if (!renderer.render(list, *target.value(), params).ok()) {
        return {};
    }
    auto pixels = renderer.readback(*target.value());
    return pixels.ok() ? std::move(pixels.value()) : image::Image{};
}

/// Whether the pixel at (x, y) is `want` within `tolerance` per channel; prints what is there.
bool pixelNear(const image::Image& img, float x, float y, Color want, int tolerance, const char* what) {
    const auto px = static_cast<std::uint32_t>(x);
    const auto py = static_cast<std::uint32_t>(y);
    const std::uint8_t* p = img.pixel(px, py);
    const std::uint32_t w = want.toRgba8();
    const int wr = static_cast<int>((w >> 24) & 0xff);
    const int wg = static_cast<int>((w >> 16) & 0xff);
    const int wb = static_cast<int>((w >> 8) & 0xff);
    const auto near = [tolerance](int a, int b) { return a - b <= tolerance && b - a <= tolerance; };
    const bool ok = near(p[0], wr) && near(p[1], wg) && near(p[2], wb);
    std::printf("    %s at (%u, %u): %u %u %u, expected %d %d %d\n", what, px, py, p[0], p[1], p[2], wr, wg, wb);
    return ok;
}

/// Draws an arrow pointer with its tip at `tip` into a picture a person will look at, so they can
/// see where it rests. Not the scene's ink: drawn after every check on the pixels.
void drawPointer(image::Image& img, Point tip) {
    static constexpr const char* kArrow[] = {
        "X",          "XX",       "X.X",      "X..X",      "X...X",     "X....X",   "X.....X",  "X......X", "X.......X",
        "X........X", "X.....XXXXX", "X..X..X", "X.X X..X", "XX  X..X", "X    X..X", "     X..X", "      XX"};
    const auto x0 = static_cast<std::int64_t>(tip.x);
    const auto y0 = static_cast<std::int64_t>(tip.y);
    for (std::size_t row = 0; row < std::size(kArrow); ++row) {
        for (std::size_t col = 0; kArrow[row][col] != '\0'; ++col) {
            const char c = kArrow[row][col];
            const std::int64_t x = x0 + static_cast<std::int64_t>(col);
            const std::int64_t y = y0 + static_cast<std::int64_t>(row);
            if (c == ' ' || x < 0 || y < 0 || x >= static_cast<std::int64_t>(img.width()) ||
                y >= static_cast<std::int64_t>(img.height())) {
                continue;
            }
            std::uint8_t* p = img.pixel(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y));
            const std::uint8_t v = c == 'X' ? 0 : 255;
            p[0] = v;
            p[1] = v;
            p[2] = v;
            p[3] = 255;
        }
    }
}

} // namespace

KEEL_TEST(ui_scene_item_tooltips_picture) {
    // A keyboard painted as one element, its keys named at their feet, with the pointer resting on
    // E4 and then on A4: each shows its own tooltip where the pointer rests. The pictures are left
    // in the working directory as keel_ui_core_item_tooltip_e4.png and _a4.png. Checked here: the
    // box is drawn where the scene says, in the tooltip's own colour over the key it covers.
    base::NonRealtime nrt;
    auto created = text::FontLibrary::create(nrt);
    KEEL_REQUIRE(created.ok());
    const std::unique_ptr<text::FontLibrary> fonts = std::move(created.value());
    const std::unique_ptr<gpu::Renderer> renderer = softwareRenderer(nrt, *fonts);
    KEEL_REQUIRE(renderer != nullptr);
    Scene scene(fonts.get());
    scene.setSize({640.0f, 180.0f});
    const std::vector<std::string> names{"C4", "D4", "E4", "F4", "G4", "A4", "B4"};
    Keys& keys = scene.root().emplace<Keys>(
        std::vector<std::string>{"C4, middle C. Press to play it; drag across the keys to play each in turn",
                                 "D4. Press to play it; drag across the keys to play each in turn",
                                 "E4, the E above middle C. Press to play it; drag across the keys to play each in turn",
                                 "F4. Press to play it; drag across the keys to play each in turn",
                                 "G4. Press to play it; drag across the keys to play each in turn",
                                 "A4, concert A at 440 Hz. Press to play it; drag across the keys to play each in turn",
                                 "B4. Press to play it; drag across the keys to play each in turn"},
        80.0f);
    keys.labels = names;
    place(keys, 14.0f, 14.0f, 560.0f, 120.0f);
    keys.setTooltip("The keyboard");
    scene.layoutIfNeeded();
    static_cast<void>(scene.frame(0.0));

    struct Shot {
        const char* file;
        int key;
        const char* starts;
    };
    Rect previous;
    double clock = 0.0;
    for (const Shot& shot : {Shot{"keel_ui_core_item_tooltip_e4.png", 2, "E4, the E"}, Shot{"keel_ui_core_item_tooltip_a4.png", 5, "A4, concert"}}) {
        const Point pointer{14.0f + 80.0f * static_cast<float>(shot.key) + 40.0f, 64.0f};
        scene.pointer(at(PointerKind::Move, pointer.x, pointer.y));
        clock += 1.0;
        static_cast<void>(scene.frame(clock));
        KEEL_REQUIRE(scene.tooltipVisible());
        KEEL_CHECK(scene.tooltipText().rfind(shot.starts, 0) == 0);
        const Rect box = scene.tooltipRect();
        KEEL_CHECK(box.x > previous.x); // it moved with the pointer from one key to the next
        previous = box;
        image::Image picture = shoot(scene, *renderer);
        KEEL_REQUIRE(picture.width() == 640 && picture.height() == 180);
        std::printf("    %s: \"%s\" in %.0f x %.0f at (%.0f, %.0f), %zu lines\n", shot.file, scene.tooltipText().c_str(),
                    static_cast<double>(box.width), static_cast<double>(box.height), static_cast<double>(box.x),
                    static_cast<double>(box.y), scene.tooltipLineCount());
        // Inside the box's left padding, where no glyph reaches, over a key: the tooltip's fill, and
        // a key's ivory just left of the box.
        KEEL_CHECK(pixelNear(picture, box.x + 4.0f, box.y + box.height * 0.5f, scene.theme().color(theme::kColorSurfaceRaised), 3,
                             "the box"));
        KEEL_CHECK(pixelNear(picture, box.x - 3.0f, 104.0f, Color::hexRgb(0xe9e4d8), 3, "the key beside it"));
        drawPointer(picture, pointer);
        KEEL_CHECK(image::savePng(nrt, shot.file, picture).ok());
    }
}
