// The scene: tree ownership, damage tracking, paint order and clipping, pointer routing with
// hover and capture, focus and traversal, animation ticks, semantics, dropped files and the
// file dialogs a host is asked for.

#include <keel/testing/test.hpp>
#include <keel/ui/core/animation.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/text/font.hpp>

#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

struct Log {
    std::vector<std::string> lines;
    void add(std::string line) { lines.push_back(std::move(line)); }
    [[nodiscard]] bool has(std::string_view line) const {
        for (const std::string& l : lines) {
            if (l == line) {
                return true;
            }
        }
        return false;
    }
};

/// Records what it receives; consumes pointer events when `consume` is set.
class Probe final : public Element {
public:
    Probe(Log& log, std::string name, bool consume = true) : log_(&log), name_(std::move(name)), consume_(consume) {
        setId(name_);
    }
    Size measure(const BoxConstraints& constraints) override { return constraints.constrain(preferred); }
    void paint(Painter& painter) override {
        painter.fillRect(localBounds(), Color::white());
        log_->add(name_ + ":paint");
    }
    bool onPointer(const PointerEvent& e) override {
        const char* kind = e.kind == PointerKind::Move    ? "move"
                           : e.kind == PointerKind::Down  ? "down"
                           : e.kind == PointerKind::Up    ? "up"
                           : e.kind == PointerKind::Enter ? "enter"
                           : e.kind == PointerKind::Leave ? "leave"
                           : e.kind == PointerKind::Wheel ? "wheel"
                                                          : "cancel";
        log_->add(name_ + ":" + kind);
        lastLocal = e.position;
        return consume_ && e.kind != PointerKind::Enter && e.kind != PointerKind::Leave;
    }
    bool onKey(const KeyEvent& e) override {
        log_->add(name_ + (e.kind == KeyKind::Text ? std::string(":text:") + e.text : ":key"));
        return consumeKeys;
    }
    void onFocusChanged(bool focused) override { log_->add(name_ + (focused ? ":focus" : ":blur")); }
    void onHoverChanged(bool hovered) override { log_->add(name_ + (hovered ? ":hover" : ":unhover")); }
    void describe(SemanticNode& node) const override {
        node.role = SemanticRole::Button;
        node.name = name_;
    }
    void tick(double now, double dt) override {
        ticks += 1;
        lastDt = dt;
        value.settle(now);
        if (!value.running()) {
            setAnimating(false);
        }
        requestPaint();
    }

    Size preferred{40.0f, 30.0f}; ///< what measure asks for; a test that needs room sets it
    Point lastLocal;
    bool consumeKeys = false;
    int ticks = 0;
    double lastDt = 0.0;
    Tween value;

private:
    Log* log_;
    std::string name_;
    bool consume_;
};

class Host final : public SceneHost {
public:
    void requestFrame() override { ++frames; }
    void cursorChanged(Cursor c) override { cursor = c; }
    // A host with dialogs behaves like the real one: the request waits, and the answer arrives
    // later, out of the call that asked for it.
    bool supportsFileDialogs() const override { return dialogs; }
    bool requestFileDialog(const FileDialogRequest& request, FileDialogCallback done) override {
        if (!dialogs) {
            return false;
        }
        requests.push_back(request);
        pending.push_back(std::move(done));
        return true;
    }
    /// Answers the oldest waiting dialog, as the platform would.
    void answer(std::vector<std::string> paths) {
        FileDialogResult result;
        result.paths = std::move(paths);
        FileDialogCallback done = std::move(pending.front());
        pending.erase(pending.begin());
        done(result);
    }
    // Drags out the same way: taken, and ended later by the platform.
    bool supportsFileDrags() const override { return drags; }
    bool requestFileDrag(std::vector<std::string> paths, FileDragCallback done) override {
        if (!drags) {
            return false;
        }
        dragged.push_back(std::move(paths));
        dragEnds.push_back(std::move(done));
        return true;
    }
    /// Ends the oldest drag, as the platform does once the button is let go.
    void endDrag(FileDragOutcome outcome) {
        FileDragCallback done = std::move(dragEnds.front());
        dragEnds.erase(dragEnds.begin());
        done(outcome);
    }
    int frames = 0;
    Cursor cursor = Cursor::Arrow;
    bool dialogs = true;
    bool drags = true;
    std::vector<FileDialogRequest> requests;
    std::vector<FileDialogCallback> pending;
    std::vector<std::vector<std::string>> dragged;
    std::vector<FileDragCallback> dragEnds;
};

PointerEvent at(PointerKind kind, float x, float y, PointerButton button = PointerButton::Primary) {
    PointerEvent e;
    e.kind = kind;
    e.scenePosition = {x, y};
    e.button = button;
    return e;
}

} // namespace

KEEL_TEST(ui_scene_tree_and_damage) {
    Host host;
    Log log;
    Scene scene(nullptr, &host);
    scene.setSize({200.0f, 100.0f});
    Probe& a = scene.root().emplace<Probe>(log, "a");
    Probe& b = scene.root().emplace<Probe>(log, "b");
    KEEL_CHECK(scene.needsLayout());
    KEEL_CHECK(host.frames >= 1);
    DisplayList list;
    const Rect damage = scene.paint(list);
    KEEL_CHECK(damage == scene.bounds()); // first paint: everything
    KEEL_CHECK(!scene.needsPaint());
    KEEL_CHECK_EQ(list.size(), std::size_t{2});
    const std::vector<std::string> expected{"a:paint", "b:paint"};
    KEEL_CHECK(log.lines == expected); // tree order
    KEEL_CHECK(a.bounds() == Rect(0.0f, 0.0f, 40.0f, 30.0f));
    KEEL_CHECK(b.bounds() == Rect(40.0f, 0.0f, 40.0f, 30.0f));

    // A local repaint damages only the element's scene rectangle, outset by the damage slack
    // (4 dips, for ink just outside the bounds) and clipped to the scene.
    const int framesBefore = host.frames;
    b.requestPaint({10.0f, 10.0f, 5.0f, 5.0f});
    KEEL_CHECK(scene.damage() == Rect(46.0f, 6.0f, 13.0f, 13.0f));
    KEEL_CHECK_EQ(host.frames, framesBefore + 1);
    b.requestPaint(); // union
    KEEL_CHECK(scene.damage() == Rect(36.0f, 0.0f, 48.0f, 34.0f));
    KEEL_CHECK_EQ(host.frames, framesBefore + 1); // one frame request per dirty period
    static_cast<void>(scene.paint(list));

    // Removing an element damages its area and hands back ownership.
    std::unique_ptr<Element> owned = scene.root().remove(a);
    KEEL_REQUIRE(owned != nullptr);
    KEEL_CHECK(owned->scene() == nullptr);
    KEEL_CHECK(owned->parent() == nullptr);
    KEEL_CHECK(scene.needsLayout());
    static_cast<void>(scene.paint(list));
    KEEL_CHECK_EQ(list.size(), std::size_t{1});
    KEEL_CHECK(b.bounds().x == 0.0f); // moved into the freed space
    KEEL_CHECK(scene.find("b") == &b);
    KEEL_CHECK(scene.find("a") == nullptr);
    KEEL_CHECK(scene.root().remove(*owned) == nullptr); // not a child
}

KEEL_TEST(ui_scene_an_element_s_ink_outset_is_repainted_with_it) {
    // A glow or a soft shadow painted beyond an element's bounds is damaged with the element: on
    // every repaint, on a move (both places) and on removal, so no halo is left behind on screen.
    Host host;
    Log log;
    Scene scene(nullptr, &host);
    scene.setSize({200.0f, 100.0f});
    Probe& a = scene.root().emplace<Probe>(log, "a");
    a.layoutStyle().position = Positioning::Absolute;
    a.layoutStyle().offset = {80.0f, 30.0f};
    DisplayList list;
    static_cast<void>(scene.paint(list));
    KEEL_REQUIRE(a.bounds() == Rect(80.0f, 30.0f, 40.0f, 30.0f));
    a.setInkOutset(10.0f);
    KEEL_CHECK(a.inkBounds() == Rect(70.0f, 20.0f, 60.0f, 50.0f));
    static_cast<void>(scene.paint(list));
    a.requestPaint(); // the halo and the damage slack (4)
    KEEL_CHECK(scene.damage() == Rect(66.0f, 16.0f, 68.0f, 58.0f));
    static_cast<void>(scene.paint(list));
    a.setBounds({100.0f, 30.0f, 40.0f, 30.0f}); // both places, each with its halo
    KEEL_CHECK(scene.damage() == Rect(66.0f, 16.0f, 88.0f, 58.0f));
    static_cast<void>(scene.paint(list));
    std::unique_ptr<Element> gone = scene.root().remove(a);
    KEEL_CHECK(scene.damage() == Rect(86.0f, 16.0f, 68.0f, 58.0f));
    // Nonsense is no outset at all.
    gone->setInkOutset(-5.0f);
    KEEL_CHECK_EQ(gone->inkOutset(), 0.0f);
    gone->setInkOutset(std::numeric_limits<float>::quiet_NaN());
    KEEL_CHECK_EQ(gone->inkOutset(), 0.0f);
}

KEEL_TEST(ui_scene_paint_order_clip_and_opacity) {
    Log log;
    Scene scene;
    scene.setSize({100.0f, 100.0f});
    Element& panel = scene.root().emplace<Element>();
    panel.setId("panel");
    LayoutStyle ps;
    ps.width = 50.0f;
    ps.height = 50.0f;
    panel.setLayout(ps);
    panel.setClipsChildren(true);
    panel.setOpacity(0.5f);
    Probe& inner = panel.emplace<Probe>(log, "inner");
    inner.layoutStyle().position = Positioning::Absolute;
    inner.layoutStyle().offset = {40.0f, 40.0f}; // overflows the panel: clipped
    DisplayList list;
    static_cast<void>(scene.paint(list));
    KEEL_REQUIRE_EQ(list.size(), std::size_t{3}); // PushLayer, the fill, PopLayer
    const auto cmds = list.commands();
    KEEL_CHECK(cmds[0].kind == CommandKind::PushLayer);
    KEEL_CHECK(cmds[1].kind == CommandKind::FillRect);
    KEEL_CHECK(cmds[1].clip == Rect(0.0f, 0.0f, 50.0f, 50.0f)); // the panel's clip is in effect
    KEEL_CHECK(list.contentBounds() == Rect(40.0f, 40.0f, 10.0f, 10.0f)); // only the overlap is visible
    KEEL_CHECK(cmds[2].kind == CommandKind::PopLayer);
    KEEL_CHECK(list.transforms()[cmds[1].transform].tx == 40.0f);
    // An element entirely outside a clipping parent is not painted at all.
    inner.layoutStyle().offset = {60.0f, 60.0f};
    inner.requestLayout();
    log.lines.clear();
    static_cast<void>(scene.paint(list));
    KEEL_CHECK(list.size() == 2 || list.size() == 3);
    KEEL_CHECK(scene.hitTest({62.0f, 62.0f}) != &inner); // hit testing respects the clip
    inner.setVisible(false);
    log.lines.clear();
    static_cast<void>(scene.paint(list));
    KEEL_CHECK(log.lines.empty());
}

KEEL_TEST(ui_scene_composites_a_subtree_through_its_layer_effect) {
    // An element's layer effect takes everything it and its subtree paint, at full opacity too: how a
    // card is shown as a dichromat sees it (docs/VISUAL_SYSTEM.md §13). Setting the same effect again
    // repaints nothing; typical eyes record no effect at all.
    Log log;
    Scene scene;
    scene.setSize({100.0f, 100.0f});
    Element& lens = scene.root().emplace<Element>();
    lens.layoutStyle().width = 60.0f;
    lens.layoutStyle().height = 60.0f;
    Probe& inner = lens.emplace<Probe>(log, "inner");
    inner.layoutStyle().position = Positioning::Absolute;
    inner.layoutStyle().offset = {10.0f, 10.0f};
    DisplayList list;
    static_cast<void>(scene.paint(list));
    KEEL_CHECK(list.commands()[0].kind == CommandKind::FillRect); // no layer without an effect
    lens.setLayerEffect(LayerEffect::colorVision(ColorVision::Protanopia));
    KEEL_CHECK(!scene.damage().isEmpty());
    static_cast<void>(scene.paint(list));
    KEEL_REQUIRE_EQ(list.size(), std::size_t{3});
    const auto cmds = list.commands();
    KEEL_CHECK(cmds[0].kind == CommandKind::PushLayer);
    KEEL_CHECK(list.layers()[cmds[0].geometry].effect.kind == LayerEffectKind::Vision);
    KEEL_CHECK(list.layers()[cmds[0].geometry].effect.vision == ColorVision::Protanopia);
    KEEL_CHECK_EQ(list.layers()[cmds[0].geometry].opacity, 1.0f);
    KEEL_CHECK(list.layers()[cmds[0].geometry].bounds == Rect(0.0f, 0.0f, 60.0f, 60.0f));
    KEEL_CHECK(cmds[1].kind == CommandKind::FillRect);
    KEEL_CHECK(cmds[2].kind == CommandKind::PopLayer);
    static_cast<void>(scene.paint(list));
    lens.setLayerEffect(LayerEffect::colorVision(ColorVision::Protanopia));
    KEEL_CHECK(scene.damage().isEmpty());
    lens.setLayerEffect(LayerEffect::colorVision(ColorVision::Typical));
    KEEL_CHECK(lens.layerEffect().kind == LayerEffectKind::None);
    static_cast<void>(scene.paint(list));
    KEEL_CHECK(list.commands()[0].kind == CommandKind::FillRect); // typical eyes: no layer at all
}

KEEL_TEST(ui_scene_pointer_hover_capture_and_bubbling) {
    Host host;
    Log log;
    Scene scene(nullptr, &host);
    scene.setSize({200.0f, 100.0f});
    Probe& a = scene.root().emplace<Probe>(log, "a");
    Probe& passive = scene.root().emplace<Probe>(log, "b", false); // does not consume
    a.setCursor(Cursor::Hand);
    scene.layoutIfNeeded();

    scene.pointer(at(PointerKind::Move, 10.0f, 10.0f, PointerButton::None));
    KEEL_CHECK(scene.hovered() == &a);
    KEEL_CHECK(a.hovered());
    KEEL_CHECK(host.cursor == Cursor::Hand);
    KEEL_CHECK(log.has("a:hover"));
    KEEL_CHECK(log.has("a:enter"));
    KEEL_CHECK(a.lastLocal == Point(10.0f, 10.0f));

    // Down captures the handler; moves outside still go to it in its own coordinates.
    scene.pointer(at(PointerKind::Down, 10.0f, 10.0f));
    KEEL_CHECK(scene.captured() == &a);
    KEEL_CHECK(a.pressed());
    scene.pointer(at(PointerKind::Move, 150.0f, 90.0f, PointerButton::None));
    KEEL_CHECK(scene.hovered() == &a); // hover frozen while captured
    KEEL_CHECK(a.lastLocal == Point(150.0f, 90.0f));
    KEEL_CHECK(!log.has("b:enter"));
    scene.pointer(at(PointerKind::Up, 150.0f, 90.0f));
    KEEL_CHECK(scene.captured() == nullptr);
    KEEL_CHECK(!a.pressed());
    KEEL_CHECK(log.has("a:up"));
    KEEL_CHECK(scene.hovered() == &scene.root()); // (150, 90) is empty space: the root is under the pointer
    KEEL_CHECK(log.has("a:unhover"));
    KEEL_CHECK(host.cursor == Cursor::Arrow);

    // Unconsumed events bubble to the parent (the root here, which ignores them) and do not capture.
    log.lines.clear();
    scene.pointer(at(PointerKind::Down, 50.0f, 10.0f));
    KEEL_CHECK(log.has("b:down"));
    KEEL_CHECK(scene.captured() == nullptr);
    KEEL_CHECK(!passive.pressed());
    scene.pointer(at(PointerKind::Wheel, 50.0f, 10.0f, PointerButton::None));
    KEEL_CHECK(log.has("b:wheel"));

    // Leaving the window clears hover; cancel releases capture.
    scene.pointer(at(PointerKind::Move, 10.0f, 10.0f, PointerButton::None));
    scene.pointer(at(PointerKind::Down, 10.0f, 10.0f));
    scene.pointer(at(PointerKind::Cancel, 0.0f, 0.0f, PointerButton::None));
    KEEL_CHECK(scene.captured() == nullptr);
    KEEL_CHECK(scene.hovered() == nullptr);
    KEEL_CHECK(log.has("a:cancel"));
    // Disabled elements receive nothing and are not hit.
    a.setEnabled(false);
    log.lines.clear();
    scene.pointer(at(PointerKind::Move, 10.0f, 10.0f, PointerButton::None));
    KEEL_CHECK(scene.hovered() != &a);
    KEEL_CHECK(!log.has("a:move"));
}

KEEL_TEST(ui_scene_focus_and_keys) {
    Log log;
    Scene scene;
    scene.setSize({200.0f, 100.0f});
    Probe& a = scene.root().emplace<Probe>(log, "a");
    Probe& b = scene.root().emplace<Probe>(log, "b");
    Probe& c = scene.root().emplace<Probe>(log, "c");
    a.setFocusable(true);
    b.setFocusable(true);
    c.setFocusable(true);
    scene.layoutIfNeeded();
    KEEL_CHECK(scene.focused() == nullptr);
    KEEL_CHECK(scene.focusNext());
    KEEL_CHECK(scene.focused() == &a);
    KEEL_CHECK(a.focused());
    KEEL_CHECK(log.has("a:focus"));
    KeyEvent tab;
    tab.key = Key::Tab;
    scene.key(tab);
    KEEL_CHECK(scene.focused() == &b);
    KEEL_CHECK(log.has("a:blur"));
    tab.modifiers.shift = true;
    scene.key(tab);
    KEEL_CHECK(scene.focused() == &a);
    tab.modifiers.shift = false;
    scene.key(tab);
    scene.key(tab);
    scene.key(tab); // wraps
    KEEL_CHECK(scene.focused() == &a);
    // A disabled element is skipped; clicking focuses; a consumed Tab does not move focus.
    b.setEnabled(false);
    scene.key(tab);
    KEEL_CHECK(scene.focused() == &c);
    scene.pointer(at(PointerKind::Down, 10.0f, 10.0f));
    scene.pointer(at(PointerKind::Up, 10.0f, 10.0f));
    KEEL_CHECK(scene.focused() == &a);
    a.consumeKeys = true;
    scene.key(tab);
    KEEL_CHECK(scene.focused() == &a);
    KeyEvent text;
    text.kind = KeyKind::Text;
    text.text[0] = 'q';
    scene.key(text);
    KEEL_CHECK(log.has("a:text:q"));
    // Clicking empty space blurs; removing the focused element clears focus.
    scene.pointer(at(PointerKind::Down, 190.0f, 90.0f));
    KEEL_CHECK(scene.focused() == nullptr);
    scene.setFocus(&c);
    KEEL_CHECK(scene.focused() == &c);
    static_cast<void>(scene.root().remove(c));
    KEEL_CHECK(scene.focused() == nullptr);
    scene.setFocus(&b); // disabled: refused
    KEEL_CHECK(scene.focused() == nullptr);
}

KEEL_TEST(ui_scene_damage_carries_slack_for_overlay_ink) {
    Scene scene;
    scene.setSize({200.0f, 100.0f});
    Element& a = scene.root().emplace<Element>();
    a.layoutStyle().width = 50.0f;
    a.layoutStyle().height = 30.0f;
    a.layoutStyle().margin = Edges::uniform(20.0f);
    scene.layoutIfNeeded();
    DisplayList list;
    static_cast<void>(scene.paint(list));
    KEEL_CHECK(scene.damage().isEmpty());
    KEEL_CHECK_NEAR(scene.damageSlack(), 4.0f, 1e-6f);
    a.requestPaint();
    const Rect d = scene.damage();
    KEEL_CHECK_NEAR(d.x, 16.0f, 1e-4f);
    KEEL_CHECK_NEAR(d.y, 16.0f, 1e-4f);
    KEEL_CHECK_NEAR(d.width, 58.0f, 1e-4f);
    KEEL_CHECK_NEAR(d.height, 38.0f, 1e-4f);
    // A wider focus ring widens the slack; it never drops below four.
    Theme theme = Theme::defaultDark();
    theme.setMetric(theme::kMetricFocusRing, 6.0f);
    scene.setTheme(theme);
    KEEL_CHECK_NEAR(scene.damageSlack(), 8.0f, 1e-6f);
    theme.setMetric(theme::kMetricFocusRing, 1.0f);
    scene.setTheme(theme);
    KEEL_CHECK_NEAR(scene.damageSlack(), 4.0f, 1e-6f);
}

KEEL_TEST(ui_scene_animation_ticks_and_tweens) {
    Host host;
    Log log;
    Scene scene(nullptr, &host);
    scene.setSize({100.0f, 100.0f});
    Probe& a = scene.root().emplace<Probe>(log, "a");
    DisplayList list;
    static_cast<void>(scene.paint(list));
    KEEL_CHECK(!scene.animating());
    a.value.start(0.0f, 10.0f, 1.0, Easing::Linear, 0.0);
    a.setAnimating(true);
    KEEL_CHECK(scene.animating());
    KEEL_CHECK(scene.frame(0.5));
    KEEL_CHECK_EQ(a.ticks, 1);
    KEEL_CHECK_NEAR(a.value.value(0.5), 5.0f, 1e-5f);
    KEEL_CHECK(scene.needsPaint());
    static_cast<void>(scene.paint(list));
    KEEL_CHECK(scene.frame(1.0));
    // The step an element is ticked with is capped at Scene::kMaxFrameStep, however long it has been
    // since the last frame: a scene with nothing animating is never painted, and a host can throttle
    // an embedded editor, so the interval between frames is not a measure of how long anything has
    // been animating. Half a second between frames therefore ticks 0.1 s of animation.
    KEEL_CHECK_NEAR(a.lastDt, Scene::kMaxFrameStep, 1e-9);
    // A tween is a function of absolute time and is not affected: it still lands exactly at 1.0.
    KEEL_CHECK_NEAR(a.value.value(1.0), 10.0f, 1e-5f);
    KEEL_CHECK(!scene.animating()); // the tween settled and the probe deregistered
    static_cast<void>(scene.paint(list));
    KEEL_CHECK(!scene.frame(1.5));
    KEEL_CHECK_EQ(a.ticks, 2);
    // Easing curves start at 0 and end at 1.
    for (const Easing e : {Easing::Linear, Easing::EaseIn, Easing::EaseOut, Easing::EaseInOut, Easing::Overshoot}) {
        KEEL_CHECK_NEAR(ease(e, 0.0f), 0.0f, 1e-6f);
        KEEL_CHECK_NEAR(ease(e, 1.0f), 1.0f, 1e-6f);
    }
    KEEL_CHECK(ease(Easing::EaseIn, 0.5f) < 0.5f);
    KEEL_CHECK(ease(Easing::EaseOut, 0.5f) > 0.5f);
    Tween t;
    t.start(0.0f, 1.0f, 2.0, Easing::Linear, 10.0);
    t.retarget(0.0f, 11.0); // from 0.5 back to 0 over 2 s
    KEEL_CHECK_NEAR(t.value(11.0), 0.5f, 1e-6f);
    KEEL_CHECK_NEAR(t.value(12.0), 0.25f, 1e-6f);
    KEEL_CHECK_NEAR(t.value(13.0), 0.0f, 1e-6f);
    t.jump(3.0f);
    KEEL_CHECK(!t.running());
    KEEL_CHECK_NEAR(t.value(99.0), 3.0f, 1e-6f);
}

KEEL_TEST(ui_scene_routes_dropped_files_to_the_element_that_takes_them) {
    Host host;
    Log log;
    Scene scene(nullptr, &host);
    scene.setSize({200.0f, 100.0f});

    /// Takes a drag only when `takes` is set, and remembers what it was given.
    class Zone final : public Element {
    public:
        Zone(Log& log, std::string name, bool takes) : log_(&log), name_(std::move(name)), takes_(takes) { setId(name_); }
        Size measure(const BoxConstraints& constraints) override { return constraints.constrain({40.0f, 30.0f}); }
        bool onDrop(const DropEvent& e) override {
            const char* kind = e.kind == DropKind::Over ? "over" : e.kind == DropKind::Leave ? "leave" : "drop";
            log_->add(name_ + ":" + kind);
            local = e.position;
            if (e.kind == DropKind::Drop) {
                for (const std::string& p : e.paths) {
                    dropped.push_back(p);
                }
            }
            return takes_ && e.kind != DropKind::Leave;
        }
        std::vector<std::string> dropped;
        Point local;

    private:
        Log* log_;
        std::string name_;
        bool takes_;
    };

    Element& group = scene.root().emplace<Element>();
    group.setId("group");
    Zone& a = group.emplace<Zone>(log, "a", true);
    Zone& b = group.emplace<Zone>(log, "b", false);
    scene.layoutIfNeeded();
    KEEL_CHECK(a.bounds() == Rect(0.0f, 0.0f, 40.0f, 30.0f));
    KEEL_CHECK(b.bounds() == Rect(40.0f, 0.0f, 40.0f, 30.0f));

    const std::vector<std::string> files{"C:\\packs\\Bell.keelpreset", "C:\\packs\\Pad.keelpreset"};
    auto over = [&files](float x, float y) {
        DropEvent e;
        e.kind = DropKind::Over;
        e.scenePosition = {x, y};
        e.paths = files;
        return e;
    };

    // The element under the pointer takes the drag and becomes the target; its position is local.
    KEEL_CHECK(scene.drop(over(10.0f, 10.0f)));
    KEEL_CHECK(scene.dropTarget() == &a);
    KEEL_CHECK(a.dropHovered());
    KEEL_CHECK(log.has("a:over"));
    KEEL_CHECK(a.local == Point(10.0f, 10.0f));

    // An element that refuses bubbles to its parent; nothing here takes it, so there is no target
    // and the one that had it hears a Leave.
    KEEL_CHECK_FALSE(scene.drop(over(50.0f, 10.0f)));
    KEEL_CHECK(log.has("b:over"));
    KEEL_CHECK(scene.dropTarget() == nullptr);
    KEEL_CHECK_FALSE(a.dropHovered());
    KEEL_CHECK(log.has("a:leave"));

    // Back over the taker, and the drop delivers the paths and clears the target.
    KEEL_CHECK(scene.drop(over(5.0f, 5.0f)));
    KEEL_CHECK(scene.dropTarget() == &a);
    DropEvent drop = over(5.0f, 5.0f);
    drop.kind = DropKind::Drop;
    KEEL_CHECK(scene.drop(drop));
    KEEL_REQUIRE_EQ(a.dropped.size(), std::size_t{2});
    KEEL_CHECK(a.dropped[0] == "C:\\packs\\Bell.keelpreset");
    KEEL_CHECK(scene.dropTarget() == nullptr);
    KEEL_CHECK_FALSE(a.dropHovered());

    // A drop with nothing under it is refused, and a Leave with no target is harmless.
    DropEvent nowhere = drop;
    nowhere.scenePosition = {150.0f, 90.0f};
    KEEL_CHECK_FALSE(scene.drop(nowhere));
    DropEvent leave;
    leave.kind = DropKind::Leave;
    KEEL_CHECK_FALSE(scene.drop(leave));

    // A disabled element is not a candidate: the drag bubbles past it.
    a.setEnabled(false);
    KEEL_CHECK_FALSE(scene.drop(over(10.0f, 10.0f)));
    KEEL_CHECK(scene.dropTarget() == nullptr);
    a.setEnabled(true);

    // A target that leaves the tree stops being the target.
    KEEL_CHECK(scene.drop(over(10.0f, 10.0f)));
    KEEL_CHECK(scene.dropTarget() == &a);
    static_cast<void>(group.remove(a));
    KEEL_CHECK(scene.dropTarget() == nullptr);
}

KEEL_TEST(ui_scene_file_dialogs_go_to_the_host_and_outlive_nothing) {
    Host host;
    Log log;
    Scene scene(nullptr, &host);
    scene.setSize({200.0f, 100.0f});
    Probe& asker = scene.root().emplace<Probe>(log, "asker");
    KEEL_CHECK(scene.fileDialogsAvailable());

    FileDialogRequest request;
    request.kind = FileDialogKind::OpenFile;
    request.title = "Import preset";
    request.filters.push_back(FileFilter{"Keel presets", {"keelpreset"}});
    std::vector<std::string> chosen;
    KEEL_CHECK(scene.chooseFiles(asker, request, [&](const FileDialogResult& r) { chosen = r.paths; }));
    KEEL_REQUIRE_EQ(host.requests.size(), std::size_t{1});
    KEEL_CHECK(host.requests[0].title == "Import preset");
    KEEL_REQUIRE_EQ(host.requests[0].filters.size(), std::size_t{1});
    KEEL_CHECK(host.requests[0].filters[0].extensions[0] == "keelpreset");
    KEEL_CHECK_EQ(scene.pendingFileDialogs(), std::size_t{1});
    KEEL_CHECK(chosen.empty()); // nothing is delivered inside the call that asked

    host.answer({"C:\\packs\\Bell.keelpreset"});
    KEEL_REQUIRE_EQ(chosen.size(), std::size_t{1});
    KEEL_CHECK(chosen[0] == "C:\\packs\\Bell.keelpreset");
    KEEL_CHECK_EQ(scene.pendingFileDialogs(), std::size_t{0});

    // Cancelling gives no paths and is not an error.
    int answers = 0;
    KEEL_CHECK(scene.chooseFiles(request, [&](const FileDialogResult& r) {
        ++answers;
        KEEL_CHECK(r.cancelled());
        KEEL_CHECK(r.path().empty());
    }));
    host.answer({});
    KEEL_CHECK_EQ(answers, 1);

    // An element that leaves the scene before the user answers is not called back.
    int late = 0;
    KEEL_CHECK(scene.chooseFiles(asker, request, [&](const FileDialogResult&) { ++late; }));
    KEEL_CHECK_EQ(scene.pendingFileDialogs(), std::size_t{1});
    static_cast<void>(scene.root().remove(asker));
    host.answer({"C:\\packs\\Pad.keelpreset"});
    KEEL_CHECK_EQ(late, 0);
    KEEL_CHECK_EQ(scene.pendingFileDialogs(), std::size_t{0});

    // A host without dialogs refuses, and then the callback never runs.
    host.dialogs = false;
    int never = 0;
    KEEL_CHECK_FALSE(scene.fileDialogsAvailable());
    KEEL_CHECK_FALSE(scene.chooseFiles(request, [&](const FileDialogResult&) { ++never; }));
    KEEL_CHECK_EQ(never, 0);

    // So does a scene with no host at all.
    Scene alone;
    KEEL_CHECK_FALSE(alone.fileDialogsAvailable());
    KEEL_CHECK_FALSE(alone.chooseFiles(request, [&](const FileDialogResult&) { ++never; }));
    KEEL_CHECK_EQ(never, 0);
}

// Dragging a file out of the window (Bad Memory's rendered dream into Live, 2026-09-23): only the
// press that holds the pointer may start one, one at a time, the end is reported later and not to an
// element that has left, and while the scene's own files are in the air it takes no drop of them.
KEEL_TEST(ui_scene_drags_files_out_from_the_press_that_holds_the_pointer) {
    Host host;
    Log log;
    Scene scene(nullptr, &host);
    scene.setSize({200.0f, 100.0f});

    /// Takes every drag it is offered.
    class Taker final : public Element {
    public:
        Size measure(const BoxConstraints& constraints) override { return constraints.constrain({40.0f, 30.0f}); }
        bool onDrop(const DropEvent& e) override { return e.kind != DropKind::Leave; }
    };

    Element& row = scene.root().emplace<Element>();
    Probe& chip = row.emplace<Probe>(log, "chip");
    Taker& taker = row.emplace<Taker>();
    scene.layoutIfNeeded();
    KEEL_REQUIRE(taker.bounds() == Rect(40.0f, 0.0f, 40.0f, 30.0f));
    KEEL_CHECK(scene.fileDragsAvailable());
    const std::vector<std::string> render{"C:\\Renders\\Dream of Bell.wav"};
    DropEvent over;
    over.kind = DropKind::Over;
    over.scenePosition = {50.0f, 10.0f};
    over.paths = render;

    // No press holds the pointer, so there is no drag to start.
    KEEL_CHECK_FALSE(scene.dragFiles(chip, render));
    KEEL_CHECK(host.dragged.empty());

    // The chip's own press holds it; nothing to drag is refused, a file is handed to the host.
    scene.pointer(at(PointerKind::Down, 10.0f, 10.0f));
    KEEL_REQUIRE(scene.captured() == &chip);
    // Another element may not start a drag on the strength of the chip's press.
    KEEL_CHECK_FALSE(scene.dragFiles(taker, render));
    KEEL_CHECK(host.dragged.empty());
    std::vector<FileDragOutcome> ends;
    KEEL_CHECK_FALSE(scene.dragFiles(chip, {}, [&](FileDragOutcome o) { ends.push_back(o); }));
    KEEL_CHECK(scene.dragFiles(chip, render, [&](FileDragOutcome o) { ends.push_back(o); }));
    KEEL_REQUIRE_EQ(host.dragged.size(), std::size_t{1});
    KEEL_CHECK(host.dragged[0] == render);
    KEEL_CHECK_EQ(scene.pendingFileDrags(), std::size_t{1});
    KEEL_CHECK(ends.empty()); // nothing is reported inside the call that started it
    KEEL_CHECK_FALSE(scene.dragFiles(chip, render)); // one at a time
    KEEL_CHECK_EQ(host.dragged.size(), std::size_t{1});

    // Its own files let go over the window they came from are not a drop, even where an element
    // would take one; once the drag has ended, that element takes drops again.
    KEEL_CHECK_FALSE(scene.drop(over));
    KEEL_CHECK(scene.dropTarget() == nullptr);
    host.endDrag(FileDragOutcome::Dropped);
    KEEL_REQUIRE_EQ(ends.size(), std::size_t{1});
    KEEL_CHECK(ends[0] == FileDragOutcome::Dropped);
    KEEL_CHECK_EQ(scene.pendingFileDrags(), std::size_t{0});
    KEEL_CHECK(scene.drop(over));
    KEEL_CHECK(scene.dropTarget() == &taker);
    DropEvent leave = over;
    leave.kind = DropKind::Leave;
    static_cast<void>(scene.drop(leave));

    // A chip that leaves the scene while its files are in the air is not told how the drag ended.
    scene.pointer(at(PointerKind::Up, 10.0f, 10.0f));
    scene.pointer(at(PointerKind::Down, 10.0f, 10.0f));
    KEEL_REQUIRE(scene.captured() == &chip);
    int late = 0;
    KEEL_CHECK(scene.dragFiles(chip, render, [&](FileDragOutcome) { ++late; }));
    static_cast<void>(row.remove(chip));
    host.endDrag(FileDragOutcome::Cancelled);
    KEEL_CHECK_EQ(late, 0);
    KEEL_CHECK_EQ(scene.pendingFileDrags(), std::size_t{0});

    // A host that cannot drag refuses, and then nothing is ever reported.
    host.drags = false;
    int never = 0;
    Probe& second = row.emplace<Probe>(log, "second");
    scene.layoutIfNeeded();
    scene.pointer(at(PointerKind::Down, second.sceneBounds().x + 5.0f, 10.0f));
    KEEL_REQUIRE(scene.captured() == &second);
    KEEL_CHECK_FALSE(scene.fileDragsAvailable());
    KEEL_CHECK_FALSE(scene.dragFiles(second, render, [&](FileDragOutcome) { ++never; }));
    KEEL_CHECK_EQ(scene.pendingFileDrags(), std::size_t{0});

    // A drag whose host goes away unreported is forgotten with the host, so drops are not refused
    // for ever, and the old host's late report reaches nobody.
    host.drags = true;
    KEEL_CHECK(scene.dragFiles(second, render, [&](FileDragOutcome) { ++never; }));
    KEEL_CHECK_EQ(scene.pendingFileDrags(), std::size_t{1});
    scene.setHost(nullptr);
    KEEL_CHECK_EQ(scene.pendingFileDrags(), std::size_t{0});
    host.endDrag(FileDragOutcome::Dropped);
    KEEL_CHECK_EQ(never, 0);
    KEEL_CHECK_FALSE(scene.fileDragsAvailable());

    // And a scene with no host at all has nobody to ask.
    Scene alone;
    KEEL_CHECK_FALSE(alone.fileDragsAvailable());
}

KEEL_TEST(ui_scene_semantics_tree) {
    Log log;
    Scene scene;
    scene.setSize({200.0f, 100.0f});
    Element& group = scene.root().emplace<Element>(); // no role: transparent
    Probe& a = group.emplace<Probe>(log, "a");
    Probe& b = group.emplace<Probe>(log, "b");
    a.setFocusable(true);
    b.setVisible(false);
    scene.layoutIfNeeded();
    scene.setFocus(&a);
    SemanticTree tree;
    scene.semantics(tree);
    KEEL_REQUIRE_EQ(tree.nodes.size(), std::size_t{1});
    KEEL_CHECK(tree.nodes[0].role == SemanticRole::Button);
    KEEL_CHECK(tree.nodes[0].name == "a");
    KEEL_CHECK(tree.nodes[0].focused);
    KEEL_CHECK(tree.nodes[0].focusable);
    KEEL_CHECK_EQ(tree.nodes[0].parent, SemanticNode::kNoParent);
    KEEL_CHECK(tree.nodes[0].sceneBounds == a.sceneBounds());
}

KEEL_TEST(ui_scene_tooltips_show_after_a_rest_and_hide_on_input) {
    // The hovered element's tooltip shows near the pointer once frames have covered the delay, keeps
    // the scene framing until then, hides when the hover changes and on a key or a press, and names
    // an element for semantics when describe() leaves no name.
    Log log;
    Host host;
    Scene scene(nullptr, &host);
    scene.setSize({300.0f, 200.0f});
    Probe& a = scene.root().emplace<Probe>(log, "a", false);
    a.setTooltip("Gain in decibels");
    Probe& b = scene.root().emplace<Probe>(log, "b", false);
    static_cast<void>(b);
    Probe& c = scene.root().emplace<Probe>(log, "", false); // describes itself without a name
    c.setTooltip("Bypass");
    scene.layoutIfNeeded();
    static_cast<void>(scene.frame(0.0));
    KEEL_CHECK(!scene.animating());
    scene.pointer(at(PointerKind::Move, 20.0f, 15.0f, PointerButton::None));
    KEEL_CHECK(scene.hovered() == &a);
    KEEL_CHECK(scene.animating()); // pending: the host keeps framing
    KEEL_CHECK(!scene.tooltipVisible());
    static_cast<void>(scene.frame(0.3));
    KEEL_CHECK(!scene.tooltipVisible());
    KEEL_CHECK(scene.frame(0.7));
    KEEL_CHECK(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "Gain in decibels");
    const Rect tip = scene.tooltipRect();
    KEEL_CHECK(tip.x >= 20.0f);
    KEEL_CHECK(tip.y >= 15.0f);
    KEEL_CHECK(scene.bounds().contains(tip));
    KEEL_CHECK(!scene.animating());
    KEEL_CHECK(scene.needsPaint());
    DisplayList list;
    static_cast<void>(scene.paint(list));
    KEEL_CHECK(!scene.needsPaint());
    // Another element: hidden at once and not pending (no tooltip there); back: pending again.
    scene.pointer(at(PointerKind::Move, 60.0f, 15.0f, PointerButton::None));
    KEEL_CHECK(!scene.tooltipVisible());
    KEEL_CHECK(!scene.animating());
    scene.pointer(at(PointerKind::Move, 20.0f, 15.0f, PointerButton::None));
    static_cast<void>(scene.frame(1.0));
    KEEL_CHECK(!scene.tooltipVisible());
    static_cast<void>(scene.frame(1.7));
    KEEL_CHECK(scene.tooltipVisible());
    // A key hides it and ends the wait until the pointer rests on something else.
    KeyEvent k;
    k.kind = KeyKind::Down;
    k.key = Key::A;
    scene.key(k);
    KEEL_CHECK(!scene.tooltipVisible());
    static_cast<void>(scene.frame(3.0));
    KEEL_CHECK(!scene.tooltipVisible());
    KEEL_CHECK(!scene.animating());
    // A press does the same; the tooltip near the bottom right stays inside the scene.
    scene.pointer(at(PointerKind::Move, 60.0f, 15.0f, PointerButton::None));
    scene.pointer(at(PointerKind::Move, 20.0f, 15.0f, PointerButton::None));
    static_cast<void>(scene.frame(4.0));
    static_cast<void>(scene.frame(4.7));
    KEEL_CHECK(scene.tooltipVisible());
    scene.pointer(at(PointerKind::Down, 20.0f, 15.0f));
    KEEL_CHECK(!scene.tooltipVisible());
    scene.pointer(at(PointerKind::Up, 20.0f, 15.0f));
    KEEL_CHECK(!scene.animating());
    scene.pointer(at(PointerKind::Move, 100.0f, 15.0f, PointerButton::None)); // c: the third element
    KEEL_CHECK(scene.hovered() == &c);
    static_cast<void>(scene.frame(5.0));
    static_cast<void>(scene.frame(5.7));
    KEEL_CHECK(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "Bypass");
    // Semantics: the tooltip names an element that describes itself without a name.
    SemanticTree tree;
    scene.semantics(tree);
    bool named = false;
    for (const SemanticNode& node : tree.nodes) {
        named = named || node.name == "Bypass";
    }
    KEEL_CHECK(named);
}

KEEL_TEST(ui_scene_tooltips_can_be_switched_off_for_the_whole_scene) {
    // A product's help-layer switch: with tooltips off nothing shows however long the pointer rests,
    // anything visible hides at once, and the elements keep their strings so turning them back on
    // restores the lot. Asked for by Bad Memory (2026-09-19), which had been clearing every
    // element's tooltip text to get this.
    Log log;
    Host host;
    Scene scene(nullptr, &host);
    scene.setSize({300.0f, 200.0f});
    Probe& a = scene.root().emplace<Probe>(log, "a", false);
    a.setTooltip("Gain in decibels");
    scene.layoutIfNeeded();
    static_cast<void>(scene.frame(0.0));
    KEEL_CHECK(scene.tooltipsEnabled());

    // Visible, then switched off: hidden at once, and the scene stops asking for frames.
    scene.pointer(at(PointerKind::Move, 20.0f, 15.0f, PointerButton::None));
    static_cast<void>(scene.frame(0.7));
    KEEL_REQUIRE(scene.tooltipVisible());
    scene.setTooltipsEnabled(false);
    KEEL_CHECK(!scene.tooltipsEnabled());
    KEEL_CHECK(!scene.tooltipVisible());
    KEEL_CHECK(!scene.animating());

    // Off: resting on it again shows nothing, however many frames pass.
    scene.pointer(at(PointerKind::Move, 60.0f, 15.0f, PointerButton::None));
    scene.pointer(at(PointerKind::Move, 20.0f, 15.0f, PointerButton::None));
    KEEL_CHECK(!scene.animating()); // nothing pending, so no frames are asked for on its account
    static_cast<void>(scene.frame(1.4));
    static_cast<void>(scene.frame(2.1));
    KEEL_CHECK(!scene.tooltipVisible());
    KEEL_CHECK(a.tooltip() == "Gain in decibels"); // the string is untouched

    // On again: the same rest shows it.
    scene.setTooltipsEnabled(true);
    scene.pointer(at(PointerKind::Move, 60.0f, 15.0f, PointerButton::None));
    scene.pointer(at(PointerKind::Move, 20.0f, 15.0f, PointerButton::None));
    static_cast<void>(scene.frame(2.5));
    KEEL_CHECK(!scene.tooltipVisible());
    static_cast<void>(scene.frame(3.2));
    KEEL_CHECK(scene.tooltipVisible());
}

KEEL_TEST(ui_scene_tells_its_observers_when_the_system_preferences_change) {
    // What the person asks of every application through their system (docs/VISUAL_SYSTEM.md §15).
    // A scene starts asked nothing; its observers hear of a change and of nothing else.
    Scene scene;
    KEEL_CHECK(!scene.systemPreferences().highContrast);
    int told = 0;
    const Scene::SystemObserver counting = scene.addSystemObserver([&told] { ++told; });
    SystemPreferences asked;
    asked.highContrast = true;
    scene.setSystemPreferences(asked);
    KEEL_CHECK(scene.systemPreferences().highContrast);
    KEEL_CHECK_EQ(told, 1);
    scene.setSystemPreferences(asked); // the same again
    KEEL_CHECK_EQ(told, 1);
    scene.setSystemPreferences(SystemPreferences{});
    KEEL_CHECK_EQ(told, 2);
    scene.removeSystemObserver(counting);
    // An observer may remove another, which is then not called, or itself; one it adds waits for the
    // next change.
    int removed = 0;
    int added = 0;
    int once = 0;
    Scene::SystemObserver later = 0;
    Scene::SystemObserver self = 0;
    static_cast<void>(scene.addSystemObserver([&] {
        scene.removeSystemObserver(later);
        static_cast<void>(scene.addSystemObserver([&added] { ++added; }));
    }));
    later = scene.addSystemObserver([&removed] { ++removed; });
    self = scene.addSystemObserver([&] {
        ++once;
        scene.removeSystemObserver(self);
    });
    scene.setSystemPreferences(asked);
    KEEL_CHECK_EQ(removed, 0);
    KEEL_CHECK_EQ(added, 0);
    KEEL_CHECK_EQ(once, 1);
    scene.setSystemPreferences(SystemPreferences{});
    KEEL_CHECK_EQ(removed, 0);
    KEEL_CHECK_EQ(added, 1);
    KEEL_CHECK_EQ(once, 1);
    KEEL_CHECK_EQ(told, 2); // removed before these changes
}

KEEL_TEST(ui_scene_a_tooltip_wraps_and_its_box_stays_inside_the_scene) {
    // Until this, the scene laid every tooltip out as one line: the placement moved the box left
    // when it overflowed but never narrowed it, so a box wider than the window sat at x = 2 and ran
    // off the right edge whatever it did. Bad Memory measured six of its fifteen tooltips off the
    // window in a 749 px editor - the longest 1266 px, 1.7x the window - and the owner saw it
    // (2026-09-20). The property is theirs: for every tooltip, the laid-out box is contained by the
    // scene. On these lengths it could not hold before, and it cannot pass by accident.
    base::NonRealtime nrt;
    auto created = text::FontLibrary::create(nrt);
    KEEL_REQUIRE(created.ok());
    const std::unique_ptr<text::FontLibrary> fonts = std::move(created.value());
    Log log;
    Host host;
    Scene scene(fonts.get(), &host);
    scene.setSize({749.0f, 420.0f}); // Bad Memory's editor at its preferred width
    Probe& a = scene.root().emplace<Probe>(log, "a", false);
    a.preferred = {749.0f, 420.0f}; // the whole scene, so the pointer can rest anywhere in it
    scene.layoutIfNeeded();
    static_cast<void>(scene.frame(0.0));

    // Two sentences of help, written to the lengths Bad Memory measured (235, 216 and 188).
    const std::string nostalgia =
        "Withholds the newest seconds of the recording from every recall, so the plug-in reaches for "
        "something older than the note you have just played. Down for a slapback echo of the present, "
        "up for a memory that has had time to age.";
    const std::string aging =
        "How fast a remembered frame loses its detail once it has been stored: the highs go first, "
        "then the body, and what is left is a rumour of the take. At zero a memory is kept as it "
        "arrived, however old it gets.";
    const std::string recall =
        "Which part of the memory a phrase is taken from. Chronological walks the take in order, "
        "Recent prefers what was played last, and Old reaches for the oldest quarter of it.";
    KEEL_CHECK(nostalgia.size() > 200 && aging.size() > 200 && recall.size() > 150);

    double clock = 0.0;
    const auto rest = [&](const std::string& text, float x, float y) {
        a.setTooltip(text);
        scene.pointer(at(PointerKind::Move, -50.0f, -50.0f, PointerButton::None)); // off the element
        scene.pointer(at(PointerKind::Move, x, y, PointerButton::None));
        clock += 1.0;
        static_cast<void>(scene.frame(clock));
    };
    // What the scene actually drew: how many glyphs, and the scene-space box their origins span.
    // Nothing else in this scene paints text, so all of it is the tooltip's.
    struct Ink {
        std::size_t glyphs = 0;
        Rect bounds;
    };
    const auto inkDrawn = [&]() {
        DisplayList list;
        static_cast<void>(scene.paint(list));
        Ink ink;
        float left = 0.0f;
        float top = 0.0f;
        float right = 0.0f;
        float bottom = 0.0f;
        for (const Command& c : list.commands()) {
            if (c.kind != CommandKind::DrawGlyphs) {
                continue;
            }
            const GlyphRunRange& range = list.glyphRuns()[c.geometry];
            const Transform& transform = list.transforms()[c.transform];
            for (std::uint32_t i = 0; i < range.count; ++i) {
                const Point p = transform.apply(list.glyphs()[range.begin + i].position);
                left = ink.glyphs == 0 ? p.x : std::min(left, p.x);
                right = ink.glyphs == 0 ? p.x : std::max(right, p.x);
                top = ink.glyphs == 0 ? p.y : std::min(top, p.y);
                bottom = ink.glyphs == 0 ? p.y : std::max(bottom, p.y);
                ++ink.glyphs;
            }
        }
        ink.bounds = Rect::fromLTRB(left, top, right, bottom);
        return ink;
    };

    // The three long ones, at three corners of the scene: each wraps to several lines and each box
    // is inside the scene. The first is the one the owner saw run off.
    for (const std::string* text : {&nostalgia, &aging, &recall}) {
        for (const Point where : {Point{20.0f, 15.0f}, Point{735.0f, 405.0f}, Point{735.0f, 15.0f}}) {
            rest(*text, where.x, where.y);
            KEEL_REQUIRE(scene.tooltipVisible());
            KEEL_CHECK(scene.tooltipLineCount() > 1); // it wrapped rather than running on
            KEEL_CHECK(scene.bounds().contains(scene.tooltipRect()));
            KEEL_CHECK(scene.tooltipRect().width <= scene.theme().metric(theme::kMetricTooltipWidth) + 16.0f);
            // The ink is inside the box, which is the half a box clamped to the scene would not
            // give: a line laid out in one piece puts its glyphs far outside on this text.
            const Ink ink = inkDrawn();
            KEEL_CHECK(scene.tooltipRect().contains(ink.bounds));
        }
    }

    // Nothing is dropped by the wrapping: the box holds every glyph one long line would have.
    rest(nostalgia, 20.0f, 15.0f);
    KEEL_REQUIRE(scene.tooltipVisible());
    const std::size_t wrapped = inkDrawn().glyphs;
    const ThemeFont& role = scene.theme().font(theme::kFontSmall);
    const auto id = fonts->defaultFont();
    KEEL_REQUIRE(id.ok());
    GlyphRun oneLine;
    static_cast<void>(text::layoutLine(*fonts, {id.value(), role.sizePx, role.weight}, nostalgia, {0.0f, 0.0f}, oneLine));
    KEEL_CHECK_EQ(wrapped, oneLine.glyphs.size());

    // A short tooltip is what it always was: one line.
    rest("Gain in decibels", 20.0f, 15.0f);
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK_EQ(scene.tooltipLineCount(), std::size_t{1});
    KEEL_CHECK(scene.bounds().contains(scene.tooltipRect()));

    // One 500-character word with nowhere to break still fits: a word too long for a line is cut.
    rest(std::string(500, 'm'), 20.0f, 15.0f);
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipLineCount() > 1);
    KEEL_CHECK(scene.bounds().contains(scene.tooltipRect()));
    KEEL_CHECK(scene.tooltipRect().contains(inkDrawn().bounds));

    // A scene narrower than the theme's width wraps at what it can hold instead, and the box still
    // fits: this is the plug-in window resized down, not a wider one.
    scene.setSize({180.0f, 260.0f});
    a.preferred = {180.0f, 260.0f};
    scene.layoutIfNeeded();
    rest(nostalgia, 20.0f, 15.0f);
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipRect().width < scene.theme().metric(theme::kMetricTooltipWidth));
    KEEL_CHECK(scene.bounds().contains(scene.tooltipRect()));
    KEEL_CHECK(scene.tooltipRect().contains(inkDrawn().bounds));

    // The theme dials it: a product that wants narrower tooltips sets the metric and gets them.
    Theme narrow = Theme::defaultDark();
    narrow.setMetric(theme::kMetricTooltipWidth, 120.0f);
    scene.setSize({749.0f, 420.0f});
    a.preferred = {749.0f, 420.0f};
    scene.setTheme(narrow);
    scene.layoutIfNeeded();
    rest(nostalgia, 20.0f, 15.0f);
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipRect().width <= 120.0f + 16.0f);
    KEEL_CHECK(scene.bounds().contains(scene.tooltipRect()));
    const Ink narrowInk = inkDrawn();
    KEEL_CHECK_EQ(narrowInk.glyphs, oneLine.glyphs.size()); // still every glyph, in more lines
    KEEL_CHECK(scene.tooltipRect().contains(narrowInk.bounds));
}

KEEL_TEST(ui_scene_a_tooltip_is_the_nearest_one_at_or_above_the_pointer) {
    // A control's interactive parts are its parts: a field and its browse button inside a PathField,
    // a product's own panel with a button on it. The scene used to read the hovered element's own
    // tooltip and nothing else, so a control that described itself showed nothing wherever a child
    // took the pointer. Now the lookup walks up to the first tooltip at or above the pointer - the
    // pointer-transparent flag keeps a widget's ink out of the way, and this covers the parts that
    // must stay targets. Asked for by EARTHQUAKE (2026-09-20).
    Log log;
    Host host;
    Scene scene(nullptr, &host);
    scene.setSize({300.0f, 200.0f});
    Element& panel = scene.root().emplace<Element>();
    panel.setTooltip("What this panel is for");
    Probe& inner = panel.emplace<Probe>(log, "inner", false);
    Probe& outer = scene.root().emplace<Probe>(log, "outer", false); // no tooltip anywhere above it
    scene.layoutIfNeeded();
    static_cast<void>(scene.frame(0.0));
    double clock = 0.0;
    const auto rest = [&](Point p) {
        scene.pointer(at(PointerKind::Move, -50.0f, -50.0f, PointerButton::None));
        scene.pointer(at(PointerKind::Move, p.x, p.y, PointerButton::None));
        clock += 1.0;
        static_cast<void>(scene.frame(clock));
    };
    const auto centreOf = [](const Element& e) {
        const Rect b = e.sceneBounds();
        return Point{b.x + b.width * 0.5f, b.y + b.height * 0.5f};
    };

    // The child takes the pointer - it is a real target - and shows its panel's sentence.
    rest(centreOf(inner));
    KEEL_REQUIRE(scene.hovered() == &inner);
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "What this panel is for");

    // Its own wins when it has one, and comes back when it loses it.
    inner.setTooltip("What this control is for");
    rest(centreOf(inner));
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "What this control is for");
    inner.setTooltip("");
    rest(centreOf(inner));
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "What this panel is for");

    // Nothing above it, nothing shown, and no frames asked for on its account.
    rest(centreOf(outer));
    KEEL_REQUIRE(scene.hovered() == &outer);
    KEEL_CHECK(!scene.tooltipVisible());
    KEEL_CHECK(!scene.animating());
}

KEEL_TEST(ui_scene_a_disabled_control_still_shows_its_tooltip) {
    // Backlog row 136 (found 2026-09-25): the hit test skips a disabled element, so a disabled control
    // could not say what it needs - the preset browser's Load, Rename, Retag, Delete and Export, until
    // a user preset is selected. A tooltip is now looked for from the element under the pointer with
    // disabled ones kept in, while input passes a disabled control by as before: it is not hovered,
    // it takes no press, and the press goes to its parent.
    Log log;
    Host host;
    Scene scene(nullptr, &host);
    scene.setSize({300.0f, 200.0f});
    Probe& panel = scene.root().emplace<Probe>(log, "panel", false);
    panel.preferred = {200.0f, 100.0f};
    panel.setTooltip("What this panel is for");
    Probe& button = panel.emplace<Probe>(log, "button"); // takes presses when it may
    button.setTooltip("Delete the selected user preset");
    Probe& bare = panel.emplace<Probe>(log, "bare"); // nothing of its own to say
    button.setEnabled(false);
    bare.setEnabled(false);
    scene.layoutIfNeeded();
    static_cast<void>(scene.frame(0.0));
    double clock = 0.0;
    const auto centreOf = [](const Element& e) {
        const Rect b = e.sceneBounds();
        return Point{b.x + b.width * 0.5f, b.y + b.height * 0.5f};
    };
    const auto moveTo = [&](Point p) { scene.pointer(at(PointerKind::Move, p.x, p.y, PointerButton::None)); };
    const auto wait = [&](double seconds) {
        clock += seconds;
        static_cast<void>(scene.frame(clock));
    };
    KEEL_REQUIRE(button.sceneBounds() != bare.sceneBounds());
    KEEL_REQUIRE(panel.sceneBounds().contains(centreOf(button)) && panel.sceneBounds().contains(centreOf(bare)));

    // The disabled control shows its own sentence after the usual delay, and is not hovered.
    moveTo(centreOf(button));
    KEEL_CHECK(scene.hovered() == &panel);
    KEEL_CHECK(!button.hovered());
    KEEL_CHECK(!scene.tooltipVisible());
    wait(0.3);
    KEEL_CHECK(!scene.tooltipVisible());
    wait(0.5);
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "Delete the selected user preset");

    // A press there is the panel's, as before, and it hides the tooltip.
    log.lines.clear();
    scene.pointer(at(PointerKind::Down, centreOf(button).x, centreOf(button).y, PointerButton::Primary));
    scene.pointer(at(PointerKind::Up, centreOf(button).x, centreOf(button).y, PointerButton::Primary));
    KEEL_CHECK(log.has("panel:down"));
    KEEL_CHECK(!log.has("button:down"));
    KEEL_CHECK(!scene.tooltipVisible());

    // Another disabled element under the same hovered panel is another hover: the shown sentence goes
    // at once and the next waits its delay. One with nothing of its own says its parent's, as an
    // enabled one does.
    moveTo(centreOf(bare));
    wait(1.0);
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "What this panel is for");
    moveTo(centreOf(button));
    KEEL_CHECK(scene.hovered() == &panel);
    KEEL_CHECK(!scene.tooltipVisible());
    KEEL_CHECK(scene.animating());
    wait(1.0);
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "Delete the selected user preset");

    // Moving about inside it changes nothing.
    const Rect shown = scene.tooltipRect();
    moveTo({centreOf(button).x + 3.0f, centreOf(button).y + 2.0f});
    KEEL_CHECK(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipRect() == shown);

    // The pointer leaving the scene ends it.
    scene.pointer(at(PointerKind::Leave, -1.0f, -1.0f, PointerButton::None));
    KEEL_CHECK(!scene.tooltipVisible());
    wait(1.0);
    KEEL_CHECK(!scene.tooltipVisible());

    // Enabled, the same sentence comes from a control that is hovered and takes the press.
    button.setEnabled(true);
    moveTo(centreOf(button));
    KEEL_CHECK(scene.hovered() == &button);
    wait(1.0);
    KEEL_REQUIRE(scene.tooltipVisible());
    KEEL_CHECK(scene.tooltipText() == "Delete the selected user preset");
    log.lines.clear();
    scene.pointer(at(PointerKind::Down, centreOf(button).x, centreOf(button).y, PointerButton::Primary));
    scene.pointer(at(PointerKind::Up, centreOf(button).x, centreOf(button).y, PointerButton::Primary));
    KEEL_CHECK(log.has("button:down"));
    KEEL_CHECK(!log.has("panel:down"));

    // Disabled again and taken out of the scene while its tooltip waits: nothing shows, and nothing
    // is read from it once it has gone.
    button.setEnabled(false);
    moveTo(centreOf(bare));
    moveTo(centreOf(button));
    KEEL_CHECK(scene.animating());
    std::unique_ptr<Element> gone = panel.remove(button); // kept alive, so a stale pointer would show it
    KEEL_REQUIRE(gone != nullptr);
    wait(1.0);
    KEEL_CHECK(!scene.tooltipVisible());
}

namespace {

/// Takes wheel notches and counts them: a scroll container when it latches the wheel, a knob when it
/// does not. Its children stay where they are put, so a test plays the scroll that carries a control
/// under the pointer by moving the control.
class WheelTaker final : public Element {
public:
    explicit WheelTaker(std::string_view name) { setId(name); }
    void layoutChildren() override {}
    bool onPointer(const PointerEvent& e) override {
        if (e.kind == PointerKind::Down) {
            return grabs;
        }
        if (e.kind != PointerKind::Wheel || !takes || (upright && e.wheelY == 0.0f)) {
            return false;
        }
        ++notches;
        return true;
    }
    int notches = 0;
    bool takes = true;    ///< takes wheel notches at all
    bool upright = false; ///< takes only the upright wheel's notches, as a view that scrolls down only
    bool grabs = false;   ///< takes presses, and so holds the pointer through one
};

PointerEvent notchAt(Point p, double time, float wheelY = -1.0f, float wheelX = 0.0f) {
    PointerEvent e = at(PointerKind::Wheel, p.x, p.y, PointerButton::None);
    e.wheelY = wheelY;
    e.wheelX = wheelX;
    e.time = time;
    return e;
}

} // namespace

// The wheel latch (asked for by Spectral Scrambler, KEEL_AUDIT.md 2.8): a knob that a scroll carries
// under a resting pointer must not take the next notch, and the scroll must not keep the wheel once
// the person has stopped or moved on.
KEEL_TEST(ui_scene_a_scroll_keeps_the_wheel_until_it_rests_or_the_pointer_moves) {
    Scene scene;
    scene.setSize({400.0f, 300.0f});
    WheelTaker& view = scene.root().emplace<WheelTaker>("view");
    view.layoutStyle().width = 400.0f;
    view.layoutStyle().height = 300.0f;
    view.setLatchesWheel(true);
    WheelTaker& knob = view.emplace<WheelTaker>("knob");
    scene.layoutIfNeeded();
    const Point resting{50.0f, 50.0f};
    const auto away = [&knob] { knob.setBounds({200.0f, 200.0f, 40.0f, 40.0f}); };
    const auto under = [&knob] { knob.setBounds({30.0f, 30.0f, 40.0f, 40.0f}); }; // where a scroll brings it
    away();

    // A notch the view takes latches the wheel to it...
    scene.pointer(notchAt(resting, 1.0));
    KEEL_CHECK_EQ(view.notches, 1);
    KEEL_CHECK(scene.wheelLatch() == &view);
    // ...so the knob the scroll brings under the resting pointer does not take the next one...
    under();
    KEEL_REQUIRE(scene.hitTest(resting) == &knob);
    scene.pointer(notchAt(resting, 1.2));
    KEEL_CHECK_EQ(knob.notches, 0);
    KEEL_CHECK_EQ(view.notches, 2);
    // ...and every notch the view takes renews it: this one is 0.45 s after the last, 0.65 s after
    // the first.
    scene.pointer(notchAt(resting, 1.65));
    KEEL_CHECK_EQ(knob.notches, 0);
    KEEL_CHECK_EQ(view.notches, 3);
    // Once the wheel has rested for kWheelLatchSeconds, the notch is the knob's again.
    scene.pointer(notchAt(resting, 1.65 + Scene::kWheelLatchSeconds + 0.01));
    KEEL_CHECK_EQ(knob.notches, 1);
    KEEL_CHECK_EQ(view.notches, 3);
    KEEL_CHECK(scene.wheelLatch() == nullptr); // the knob does not latch

    // A hand on the mouse moves it a little while the wheel turns, and that keeps the latch...
    away();
    scene.pointer(notchAt(resting, 3.0));
    under();
    const Point nudged{resting.x + 3.0f, resting.y};
    scene.pointer(at(PointerKind::Move, nudged.x, nudged.y, PointerButton::None));
    scene.pointer(notchAt(nudged, 3.1));
    KEEL_CHECK_EQ(knob.notches, 1);
    KEEL_CHECK(scene.wheelLatch() == &view);
    // ...but a move further than kWheelLatchSlop from where the scroll began ends it,
    const Point moved{resting.x + Scene::kWheelLatchSlop + 2.0f, resting.y};
    scene.pointer(at(PointerKind::Move, moved.x, moved.y, PointerButton::None));
    KEEL_CHECK(scene.wheelLatch() == nullptr);
    scene.pointer(notchAt(moved, 3.2));
    KEEL_CHECK_EQ(knob.notches, 2);
    // and so does a notch that far away with no move before it, as a posted message arrives.
    away();
    scene.pointer(notchAt(resting, 4.0));
    under();
    scene.pointer(notchAt({resting.x, resting.y + Scene::kWheelLatchSlop + 1.0f}, 4.1));
    KEEL_CHECK_EQ(knob.notches, 3);

    // A press ends the scroll, and so does the pointer leaving the window.
    away();
    scene.pointer(notchAt(resting, 5.0));
    under();
    scene.pointer(at(PointerKind::Down, resting.x, resting.y));
    scene.pointer(at(PointerKind::Up, resting.x, resting.y));
    KEEL_CHECK(scene.wheelLatch() == nullptr);
    scene.pointer(notchAt(resting, 5.1));
    KEEL_CHECK_EQ(knob.notches, 4);
    away();
    scene.pointer(notchAt(resting, 6.0));
    under();
    scene.pointer(at(PointerKind::Leave, -1.0f, -1.0f, PointerButton::None));
    KEEL_CHECK(scene.wheelLatch() == nullptr);
    scene.pointer(notchAt(resting, 6.1));
    KEEL_CHECK_EQ(knob.notches, 5);
    // A clock that runs backwards is no scroll in progress.
    away();
    scene.pointer(notchAt(resting, 7.0));
    under();
    scene.pointer(notchAt(resting, 6.9));
    KEEL_CHECK_EQ(knob.notches, 6);

    // Nothing latches unless it opts in: the same scroll with the view left alone is what every
    // scroll was before the latch existed.
    view.setLatchesWheel(false);
    away();
    scene.pointer(notchAt(resting, 8.0));
    KEEL_CHECK(scene.wheelLatch() == nullptr);
    under();
    scene.pointer(notchAt(resting, 8.1));
    KEEL_CHECK_EQ(knob.notches, 7);
    KEEL_CHECK_EQ(view.notches, 10);
}

KEEL_TEST(ui_scene_a_latched_notch_passes_up_and_never_to_what_the_scroll_brought) {
    Scene scene;
    scene.setSize({400.0f, 300.0f});
    WheelTaker& outer = scene.root().emplace<WheelTaker>("outer"); // scrolls both ways
    outer.layoutStyle().width = 400.0f;
    outer.layoutStyle().height = 300.0f;
    outer.setLatchesWheel(true);
    WheelTaker& inner = outer.emplace<WheelTaker>("inner"); // scrolls down only, inside it
    inner.setLatchesWheel(true);
    inner.upright = true;
    WheelTaker& knob = inner.emplace<WheelTaker>("knob");
    scene.layoutIfNeeded();
    inner.setBounds({0.0f, 0.0f, 200.0f, 200.0f});
    const Point resting{50.0f, 50.0f};
    const auto away = [&knob] { knob.setBounds({150.0f, 150.0f, 40.0f, 40.0f}); };
    const auto under = [&knob] { knob.setBounds({30.0f, 30.0f, 40.0f, 40.0f}); };
    const auto tilt = [&resting](double time) { return notchAt(resting, time, 0.0f, 1.0f); };
    away();

    // The inner view takes an upright notch and latches. A tilt it cannot scroll passes up to the
    // outer view, which takes the latch over, and the knob now under the pointer never hears it.
    scene.pointer(notchAt(resting, 1.0));
    KEEL_CHECK(scene.wheelLatch() == &inner);
    under();
    scene.pointer(tilt(1.1));
    KEEL_CHECK_EQ(inner.notches, 1);
    KEEL_CHECK_EQ(outer.notches, 1);
    KEEL_CHECK_EQ(knob.notches, 0);
    KEEL_CHECK(scene.wheelLatch() == &outer);
    // From then on the outer view has the upright notches too, not the inner view under the pointer.
    scene.pointer(notchAt(resting, 1.2));
    KEEL_CHECK_EQ(outer.notches, 2);
    KEEL_CHECK_EQ(inner.notches, 1);
    KEEL_CHECK_EQ(knob.notches, 0);

    // An ancestor that takes the notch without latching ends the latch.
    outer.setLatchesWheel(false);
    away();
    scene.pointer(notchAt(resting, 2.0));
    KEEL_CHECK(scene.wheelLatch() == &inner);
    under();
    scene.pointer(tilt(2.1));
    KEEL_CHECK_EQ(outer.notches, 3);
    KEEL_CHECK(scene.wheelLatch() == nullptr);
    scene.pointer(notchAt(resting, 2.2));
    KEEL_CHECK_EQ(knob.notches, 1);
    outer.setLatchesWheel(true);

    // While the latch holds, a notch that nothing on the way up takes goes nowhere - never down to
    // the knob - and the latch runs out on the time of the last notch the view took.
    outer.takes = false;
    away();
    scene.pointer(notchAt(resting, 3.0));
    KEEL_CHECK(scene.wheelLatch() == &inner);
    under();
    scene.pointer(tilt(3.1));
    KEEL_CHECK_EQ(knob.notches, 1);
    KEEL_CHECK(scene.wheelLatch() == &inner);
    scene.pointer(tilt(3.0 + Scene::kWheelLatchSeconds + 0.01));
    KEEL_CHECK_EQ(knob.notches, 2);
    outer.takes = true;

    // A container that is hidden, or has moved from under the pointer, lets go of the wheel.
    away();
    scene.pointer(notchAt(resting, 4.0));
    KEEL_CHECK(scene.wheelLatch() == &inner);
    inner.setVisible(false);
    scene.pointer(notchAt(resting, 4.1));
    KEEL_CHECK_EQ(inner.notches, 4);
    KEEL_CHECK_EQ(outer.notches, 4);
    inner.setVisible(true);
    scene.pointer(notchAt(resting, 5.0));
    KEEL_CHECK(scene.wheelLatch() == &inner);
    inner.setBounds({250.0f, 0.0f, 100.0f, 200.0f});
    scene.pointer(notchAt(resting, 5.1));
    KEEL_CHECK_EQ(inner.notches, 5);
    KEEL_CHECK_EQ(outer.notches, 5);
    inner.setBounds({0.0f, 0.0f, 200.0f, 200.0f});

    // So does one behind a modal scope that opens meanwhile: the sheet over it takes the notch.
    WheelTaker& sheet = scene.root().emplace<WheelTaker>("sheet");
    sheet.layoutStyle().position = Positioning::Absolute;
    sheet.layoutStyle().width = 400.0f;
    sheet.layoutStyle().height = 300.0f;
    sheet.setVisible(false);
    sheet.setFocusScope(FocusScope::Modal);
    scene.layoutIfNeeded();
    scene.pointer(notchAt(resting, 6.0));
    KEEL_CHECK(scene.wheelLatch() == &inner);
    sheet.setVisible(true);
    scene.layoutIfNeeded();
    scene.pointer(notchAt(resting, 6.1));
    KEEL_CHECK_EQ(inner.notches, 6);
    KEEL_CHECK_EQ(sheet.notches, 1);
    sheet.setVisible(false);

    // A container that leaves the scene takes the latch with it.
    scene.pointer(notchAt(resting, 7.0));
    KEEL_CHECK(scene.wheelLatch() == &inner);
    std::unique_ptr<Element> gone = outer.remove(inner);
    KEEL_CHECK(scene.wheelLatch() == nullptr);

    // A notch during a press goes to the element holding it, and latches nothing.
    outer.grabs = true;
    scene.pointer(at(PointerKind::Down, resting.x, resting.y));
    KEEL_REQUIRE(scene.captured() == &outer);
    scene.pointer(notchAt(resting, 8.0));
    KEEL_CHECK_EQ(outer.notches, 6);
    KEEL_CHECK(scene.wheelLatch() == nullptr);
    scene.pointer(at(PointerKind::Up, resting.x, resting.y));
}
