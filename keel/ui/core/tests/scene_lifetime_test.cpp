// What the scene does when an element leaves it from inside a callback the scene itself is making: a
// press that closes and removes the popup handling it, a tab whose selection rebuilds its strip, a fade
// whose last tick removes its sheet. The scene keeps raw pointers across those callbacks, so each path
// here used to read or write an element after it had gone (found by reading, 2026-11-11). Reading what
// was destroyed is undefined and, without a sanitizer, usually silent - so most of the elements below
// recycle their storage: destroy one, make another, and the pointer the scene kept now points at the
// newcomer. A scene that still trusts the pointer then treats the newcomer as the one that left, which a
// test sees. Three paths only re-read or repaint the element and change nothing a test could see; their
// test uses elements that are freed for real, so that the AddressSanitizer leg sees the read (a recycled
// block is never freed, and a sanitizer sees nothing wrong with reading it).

#include <keel/testing/test.hpp>
#include <keel/ui/core/scene.hpp>

#include <cstddef>
#include <functional>
#include <memory>
#include <new>
#include <string>
#include <vector>

using namespace keel;
using namespace keel::ui;

namespace {

/// An element that does what it is told from outside. With `Recycle`, its storage goes to the next one
/// made (Recycled, below); without, it is allocated and freed as any element is (Plain).
template <bool Recycle>
class Scripted final : public Element {
public:
    using OnPointer = std::function<bool(Scripted&, const PointerEvent&)>;
    using OnKey = std::function<bool(Scripted&, const KeyEvent&)>;
    using OnTick = std::function<void(Scripted&)>;
    using OnChange = std::function<void(Scripted&, bool)>;

    static void* operator new(std::size_t size) {
        if constexpr (Recycle) {
            if (spare != nullptr) {
                void* block = spare;
                spare = nullptr;
                return block;
            }
        }
        return ::operator new(size);
    }
    static void operator delete(void* block) noexcept {
        if constexpr (Recycle) {
            if (spare == nullptr) {
                spare = block; // the next one made lives exactly here
                return;
            }
        }
        ::operator delete(block);
    }
    /// Gives the spare block back, so a test leaves nothing behind for the next one.
    static void drain() noexcept {
        ::operator delete(spare);
        spare = nullptr;
    }

    explicit Scripted(std::vector<std::string>* log = nullptr, std::string name = {}) : log_(log), name_(std::move(name)) {}

    Size measure(const BoxConstraints& constraints) override { return constraints.constrain(Size{40.0f, 30.0f}); }
    void paint(Painter&) override {}
    bool onPointer(const PointerEvent& e) override {
        if (e.kind == PointerKind::Enter || e.kind == PointerKind::Leave) {
            return false;
        }
        note(e.kind == PointerKind::Down ? "down" : e.kind == PointerKind::Up ? "up" : e.kind == PointerKind::Move ? "move" : "other");
        // The handlers live in the test, not in this object: one of them may destroy the object while
        // it runs, and nothing of the object is touched after it returns.
        const OnPointer* handler = pointer;
        return handler != nullptr ? (*handler)(*this, e) : consume;
    }
    bool onKey(const KeyEvent& e) override {
        note("key");
        const OnKey* handler = key;
        return handler != nullptr ? (*handler)(*this, e) : false;
    }
    void tick(double, double) override {
        ++ticks;
        const OnTick* handler = ticked;
        if (handler != nullptr) {
            (*handler)(*this);
        }
    }
    void onFocusChanged(bool focused) override {
        const OnChange* handler = focusChanged;
        if (handler != nullptr) {
            (*handler)(*this, focused);
        }
    }
    void onHoverChanged(bool hovered) override {
        const OnChange* handler = hoverChanged;
        if (handler != nullptr) {
            (*handler)(*this, hovered);
        }
    }

    const OnPointer* pointer = nullptr;
    const OnKey* key = nullptr;
    const OnTick* ticked = nullptr;
    const OnChange* focusChanged = nullptr;
    const OnChange* hoverChanged = nullptr;
    bool consume = false;
    int ticks = 0;

private:
    void note(const char* what) {
        if (log_ != nullptr) {
            log_->push_back(name_ + ":" + what);
        }
    }
    static inline void* spare = nullptr;
    std::vector<std::string>* log_;
    std::string name_;
};

using Recycled = Scripted<true>;
using Plain = Scripted<false>;

struct Drain {
    ~Drain() { Recycled::drain(); }
};

class Host final : public SceneHost {
public:
    void requestFrame() override {}
    void cursorChanged(Cursor) override {}
};

PointerEvent at(PointerKind kind, Point where, PointerButton button = PointerButton::Primary) {
    PointerEvent e;
    e.kind = kind;
    e.scenePosition = where;
    e.button = button;
    return e;
}

bool has(const std::vector<std::string>& log, std::string_view line) {
    for (const std::string& l : log) {
        if (l == line) {
            return true;
        }
    }
    return false;
}

/// The middle of an element, in the scene: where a press lands on it.
Point middle(const Element& element) {
    const Rect box = element.localBounds();
    return element.toScene({box.width * 0.5f, box.height * 0.5f});
}

} // namespace

KEEL_TEST(ui_scene_a_press_whose_handler_left_inside_its_own_callback_captures_nothing) {
    const Drain drain;
    Host host;
    Scene scene(nullptr, &host);
    scene.setSize({200.0f, 100.0f});

    // Popup::onPointer's shape: the press closes it, the owner's callback removes and destroys it, and
    // it answers "handled". Another element is made at once and lands in the storage it left.
    Recycled* newcomer = nullptr;
    bool sameStorage = false;
    const Recycled::OnPointer leave = [&](Recycled& self, const PointerEvent& e) {
        if (e.kind != PointerKind::Down) {
            return true;
        }
        const void* was = &self;
        scene.root().remove(self).reset();
        newcomer = &scene.root().emplace<Recycled>();
        sameStorage = newcomer == was;
        return true;
    };
    Recycled& first = scene.root().emplace<Recycled>();
    first.pointer = &leave;
    scene.layoutIfNeeded();
    const Point where = middle(first);
    KEEL_REQUIRE(scene.hitTest(where) == &first);

    scene.pointer(at(PointerKind::Down, where));
    KEEL_REQUIRE(newcomer != nullptr);
    KEEL_REQUIRE(sameStorage); // or the checks below could not tell a kept pointer from a dropped one
    KEEL_CHECK(scene.captured() == nullptr);
    KEEL_CHECK(!newcomer->pressed());
    // Nothing that left hears the rest of the gesture.
    scene.layoutIfNeeded();
    scene.pointer(at(PointerKind::Move, where, PointerButton::None));
    scene.pointer(at(PointerKind::Up, where));
    KEEL_CHECK(scene.captured() == nullptr);
    KEEL_CHECK(!newcomer->pressed());
}

KEEL_TEST(ui_scene_an_event_stops_at_a_handler_that_took_its_ancestors_out_with_it) {
    const Drain drain;
    Host host;
    Scene scene(nullptr, &host);
    scene.setSize({200.0f, 100.0f});
    std::vector<std::string> log;

    // A panel that would take any press, and a child whose handler removes the panel - the child with
    // it - and answers "not mine". The owner keeps the panel alive, so nothing here is undefined: what
    // is checked is that an element no longer in the scene is neither asked nor captured.
    std::unique_ptr<Element> kept;
    Recycled* panelAddress = nullptr;
    const Recycled::OnPointer takePanel = [&](Recycled&, const PointerEvent& e) {
        if (e.kind == PointerKind::Down && kept == nullptr) {
            kept = scene.root().remove(*panelAddress);
        }
        return false;
    };
    Recycled& panel = scene.root().emplace<Recycled>(&log, "panel");
    panelAddress = &panel;
    panel.consume = true;
    Recycled& child = panel.emplace<Recycled>(&log, "child");
    child.pointer = &takePanel;
    scene.layoutIfNeeded();
    child.setBounds(panel.localBounds());
    const Point where = middle(child);
    KEEL_REQUIRE(scene.hitTest(where) == &child);

    scene.pointer(at(PointerKind::Down, where));
    KEEL_REQUIRE(kept != nullptr);
    KEEL_CHECK(has(log, "child:down"));
    KEEL_CHECK(!has(log, "panel:down"));
    KEEL_CHECK(scene.captured() == nullptr);
    KEEL_CHECK(!panel.pressed());
    scene.pointer(at(PointerKind::Up, where));

    // The same on a release: a captured handler that removes its panel in the Up and answers "not mine".
    log.clear();
    Recycled& again = static_cast<Recycled&>(scene.root().add(std::move(kept)));
    KEEL_REQUIRE(&again == &panel);
    const Recycled::OnPointer takeOnUp = [&](Recycled&, const PointerEvent& e) {
        if (e.kind == PointerKind::Up && kept == nullptr) {
            kept = scene.root().remove(*panelAddress);
            return false;
        }
        return true;
    };
    child.pointer = &takeOnUp;
    scene.layoutIfNeeded();
    child.setBounds(panel.localBounds());
    const Point there = middle(child);
    KEEL_REQUIRE(scene.hitTest(there) == &child);
    scene.pointer(at(PointerKind::Down, there));
    KEEL_CHECK(scene.captured() == &child);
    scene.pointer(at(PointerKind::Up, there));
    KEEL_REQUIRE(kept != nullptr);
    KEEL_CHECK(has(log, "child:up"));
    KEEL_CHECK(!has(log, "panel:up"));
    KEEL_CHECK(scene.captured() == nullptr);

    // And a key: the focused element closes the panel it is in and answers "not mine".
    log.clear();
    static_cast<void>(scene.root().add(std::move(kept)));
    const Recycled::OnKey takeOnKey = [&](Recycled&, const KeyEvent&) {
        if (kept == nullptr) {
            kept = scene.root().remove(*panelAddress);
        }
        return false;
    };
    child.pointer = nullptr;
    child.key = &takeOnKey;
    child.setFocusable(true);
    scene.layoutIfNeeded();
    scene.setFocus(&child);
    KEEL_REQUIRE(scene.focused() == &child);
    KeyEvent escape;
    escape.kind = KeyKind::Down;
    escape.key = Key::Escape;
    scene.key(escape);
    KEEL_REQUIRE(kept != nullptr);
    KEEL_CHECK(has(log, "child:key"));
    KEEL_CHECK(!has(log, "panel:key"));
    KEEL_CHECK(scene.focused() == nullptr);
}

KEEL_TEST(ui_scene_a_press_a_move_or_a_focus_whose_target_left_before_it_arrived_is_dropped) {
    const Drain drain;
    Host host;
    Scene scene(nullptr, &host);
    scene.setSize({200.0f, 100.0f});
    std::vector<std::string> log;
    std::unique_ptr<Element> kept;

    Recycled& field = scene.root().emplace<Recycled>(&log, "field");
    field.setFocusable(true);
    Recycled& panel = scene.root().emplace<Recycled>(&log, "panel");
    panel.consume = true;
    Recycled& target = panel.emplace<Recycled>(&log, "target");
    target.consume = true;
    auto arrange = [&] {
        scene.layoutIfNeeded();
        target.setBounds(panel.localBounds());
    };

    // A press elsewhere blurs the field, and the field's blur closes the panel the press was on: the
    // press is for nothing that is still there. The owner keeps the panel, so nothing is undefined.
    const Recycled::OnChange closeOnBlur = [&](Recycled&, bool focused) {
        if (!focused && kept == nullptr) {
            kept = scene.root().remove(panel);
        }
    };
    field.focusChanged = &closeOnBlur;
    arrange();
    scene.setFocus(&field);
    KEEL_REQUIRE(scene.focused() == &field);
    const Point where = middle(target);
    KEEL_REQUIRE(scene.hitTest(where) == &target);
    scene.pointer(at(PointerKind::Down, where));
    KEEL_REQUIRE(kept != nullptr);
    KEEL_CHECK(!has(log, "target:down"));
    KEEL_CHECK(!has(log, "panel:down"));
    KEEL_CHECK(scene.captured() == nullptr);
    KEEL_CHECK(scene.focused() == nullptr);
    scene.pointer(at(PointerKind::Up, where));

    // A move: the element the pointer leaves closes the panel the pointer arrived on.
    static_cast<void>(scene.root().add(std::move(kept)));
    field.focusChanged = nullptr;
    const Recycled::OnChange closeOnUnhover = [&](Recycled&, bool hovered) {
        if (!hovered && kept == nullptr) {
            kept = scene.root().remove(panel);
        }
    };
    arrange();
    scene.pointer(at(PointerKind::Move, middle(field), PointerButton::None));
    KEEL_REQUIRE(scene.hovered() == &field);
    field.hoverChanged = &closeOnUnhover;
    const Point there = middle(target);
    KEEL_REQUIRE(scene.hitTest(there) == &target);
    log.clear();
    scene.pointer(at(PointerKind::Move, there, PointerButton::None));
    KEEL_REQUIRE(kept != nullptr);
    KEEL_CHECK(!has(log, "target:move"));
    KEEL_CHECK(!has(log, "panel:move"));
    KEEL_CHECK(scene.hovered() == nullptr);
    KEEL_CHECK(!target.hovered());

    // A press, stopped one step earlier: the hover it brings removes the panel, so the press is dropped
    // before it moves the focus. The field the pointer left keeps the keyboard.
    static_cast<void>(scene.root().add(std::move(kept)));
    arrange();
    scene.setFocus(&field);
    scene.pointer(at(PointerKind::Move, middle(field), PointerButton::None));
    KEEL_REQUIRE(scene.hovered() == &field && scene.focused() == &field);
    log.clear();
    scene.pointer(at(PointerKind::Down, middle(target)));
    KEEL_REQUIRE(kept != nullptr);
    KEEL_CHECK(!has(log, "target:down"));
    KEEL_CHECK(scene.captured() == nullptr);
    KEEL_CHECK(scene.focused() == &field);
    scene.pointer(at(PointerKind::Up, middle(field)));

    // The focus itself: the blur of the element that had it removes the one about to take it. Nothing
    // is focused afterwards, and nothing believes it is.
    static_cast<void>(scene.root().add(std::move(kept)));
    field.hoverChanged = nullptr;
    field.focusChanged = &closeOnBlur;
    target.setFocusable(true);
    arrange();
    scene.setFocus(&field);
    KEEL_REQUIRE(scene.focused() == &field);
    scene.setFocus(&target);
    KEEL_REQUIRE(kept != nullptr);
    KEEL_CHECK(scene.focused() == nullptr);
    KEEL_CHECK(!target.focused());
    KEEL_CHECK(!field.focused());

    // And an element that leaves inside the callback that gives it the focus: a field that closes its
    // sheet the moment it is focused. The scene's own pointer to it is emptied by its leaving, and until
    // 2026-11-11 the scene repainted and revealed "the focused element" through that pointer next.
    static_cast<void>(scene.root().add(std::move(kept)));
    field.focusChanged = nullptr;
    const Recycled::OnChange closeOnFocus = [&](Recycled&, bool focused) {
        if (focused && kept == nullptr) {
            kept = scene.root().remove(panel);
        }
    };
    target.focusChanged = &closeOnFocus;
    arrange();
    scene.setFocus(&target);
    KEEL_REQUIRE(kept != nullptr);
    KEEL_CHECK(scene.focused() == nullptr);
    target.focusChanged = nullptr;
}

KEEL_TEST(ui_scene_an_element_may_destroy_itself_in_the_callbacks_that_tell_it_it_lost_something) {
    // Losing the focus, losing the pointer, a cancelled press: each is a moment a product's element may
    // close itself. The scene only repainted or re-read the element afterwards, so nothing a test can
    // observe separates right from wrong here. These elements are freed for real when they go, which is
    // what lets the AddressSanitizer leg see a read of one; on the other legs the test shows only that
    // the scene is left pointing at nothing that went.
    Host host;
    Scene scene(nullptr, &host);
    scene.setSize({200.0f, 100.0f});
    const Plain::OnChange destroyOnLoss = [&](Plain& self, bool has) {
        if (!has) {
            scene.root().remove(self).reset();
        }
    };
    const Plain::OnPointer destroyOnCancel = [&](Plain& self, const PointerEvent& e) {
        if (e.kind == PointerKind::Cancel) {
            scene.root().remove(self).reset();
        }
        return true;
    };

    Plain& other = scene.root().emplace<Plain>();
    other.setFocusable(true);
    other.consume = true;

    Plain& blurred = scene.root().emplace<Plain>();
    blurred.setFocusable(true);
    blurred.focusChanged = &destroyOnLoss;
    scene.layoutIfNeeded();
    scene.setFocus(&blurred);
    KEEL_REQUIRE(scene.focused() == &blurred);
    scene.setFocus(&other);
    KEEL_CHECK(scene.focused() == &other);
    KEEL_CHECK_EQ(scene.root().children().size(), std::size_t{1});

    Plain& left = scene.root().emplace<Plain>();
    left.hoverChanged = &destroyOnLoss;
    scene.layoutIfNeeded();
    scene.pointer(at(PointerKind::Move, middle(left), PointerButton::None));
    KEEL_REQUIRE(scene.hovered() == &left);
    scene.pointer(at(PointerKind::Move, middle(other), PointerButton::None));
    KEEL_CHECK(scene.hovered() == &other);
    KEEL_CHECK_EQ(scene.root().children().size(), std::size_t{1});

    Plain& cancelled = scene.root().emplace<Plain>();
    cancelled.pointer = &destroyOnCancel;
    scene.layoutIfNeeded();
    const Point where = middle(cancelled);
    scene.pointer(at(PointerKind::Down, where));
    KEEL_REQUIRE(scene.captured() == &cancelled);
    scene.pointer(at(PointerKind::Cancel, where, PointerButton::None));
    KEEL_CHECK(scene.captured() == nullptr);
    KEEL_CHECK_EQ(scene.root().children().size(), std::size_t{1});
    static_cast<void>(scene.frame(1.0));
}

KEEL_TEST(ui_scene_a_tick_that_destroys_another_animating_element_does_not_tick_what_took_its_place) {
    const Drain drain;
    Host host;
    Scene scene(nullptr, &host);
    scene.setSize({200.0f, 100.0f});

    // A fade whose last tick removes its sheet: the first element's tick destroys the second, which was
    // animating too and is still in the frame's list. Something new is made at once in its storage.
    Recycled& first = scene.root().emplace<Recycled>();
    Recycled& second = scene.root().emplace<Recycled>();
    Recycled* newcomer = nullptr;
    bool sameStorage = false;
    const Recycled::OnTick removeSecond = [&](Recycled&) {
        if (newcomer != nullptr) {
            return;
        }
        const void* was = &second;
        scene.root().remove(second).reset();
        newcomer = &scene.root().emplace<Recycled>();
        newcomer->setAnimating(true);
        sameStorage = newcomer == was;
    };
    first.ticked = &removeSecond;
    first.setAnimating(true);
    second.setAnimating(true);
    scene.layoutIfNeeded();

    static_cast<void>(scene.frame(1.0));
    KEEL_REQUIRE(newcomer != nullptr);
    KEEL_REQUIRE(sameStorage);
    KEEL_CHECK_EQ(first.ticks, 1);
    KEEL_CHECK_EQ(newcomer->ticks, 0); // it joined during this frame: its first tick is the next one
    static_cast<void>(scene.frame(1.1));
    KEEL_CHECK_EQ(first.ticks, 2);
    KEEL_CHECK_EQ(newcomer->ticks, 1);
}

KEEL_TEST(ui_scene_an_element_hidden_while_it_holds_the_focus_gives_it_up) {
    const Drain drain;
    Host host;
    Scene scene(nullptr, &host);
    scene.setSize({200.0f, 100.0f});
    std::vector<std::string> log;

    // A page with a field in it, as a tab strip keeps its pages: hidden, not removed.
    Recycled& page = scene.root().emplace<Recycled>(&log, "page");
    Recycled& field = page.emplace<Recycled>(&log, "field");
    field.setFocusable(true);
    Recycled& other = scene.root().emplace<Recycled>(&log, "other");
    other.setFocusable(true);
    scene.layoutIfNeeded();

    scene.setFocus(&field);
    KEEL_REQUIRE(scene.focused() == &field);
    page.setVisible(false);
    KEEL_CHECK(scene.focused() == nullptr);
    KEEL_CHECK(!field.focused());
    KeyEvent typed;
    typed.kind = KeyKind::Text;
    typed.text[0] = 'x';
    scene.key(typed);
    KEEL_CHECK(!has(log, "field:key"));
    KEEL_CHECK(!has(log, "page:key"));

    // The focused element itself, hidden; and hiding something else leaves the focus where it is.
    page.setVisible(true);
    scene.setFocus(&field);
    KEEL_REQUIRE(scene.focused() == &field);
    other.setVisible(false);
    KEEL_CHECK(scene.focused() == &field);
    field.setVisible(false);
    KEEL_CHECK(scene.focused() == nullptr);
    // Showing it again does not take the focus back: whoever shows it places it.
    field.setVisible(true);
    KEEL_CHECK(scene.focused() == nullptr);
}
