#include <keel/ui/bind/preset_bar.hpp>

#include <keel/presets/bank.hpp>
#include <keel/processor/control_bridge.hpp>
#include <keel/ui/core/layout.hpp>
#include <keel/ui/core/scene.hpp>

#include <algorithm>
#include <cctype>

namespace keel::ui {
namespace {

// Keep the public Label accessor and its text sizing, while giving the name the same
// activation routes as a button. Every product using PresetBar gets this bank opener.
class PresetName final : public Label {
public:
    explicit PresetName(PresetBar& bar) : bar_(&bar) {
        setFocusable(true);
        setCursor(Cursor::Hand);
        layoutStyle().alignSelf = Align::Stretch;
        applyHeight();
    }

    void onAttached() override {
        applyHeight();
        Label::onAttached();
    }

    void onThemeChanged() override {
        applyHeight();
        Label::onThemeChanged();
    }

    bool onPointer(const PointerEvent& event) override {
        if (!enabled()) {
            return false;
        }
        if (event.kind == PointerKind::Down) {
            return event.button == PointerButton::Primary;
        }
        if (event.kind == PointerKind::Move) {
            return pressed();
        }
        if (event.kind == PointerKind::Up && event.button == PointerButton::Primary && pressed()) {
            if (localBounds().contains(event.position)) {
                bar_->openBrowser();
            }
            return true;
        }
        return false;
    }

    bool onKey(const KeyEvent& event) override {
        if (enabled() && event.kind == KeyKind::Down && !event.repeat &&
            (event.key == Key::Enter || event.key == Key::Space)) {
            bar_->openBrowser();
            return true;
        }
        return false;
    }

    void paint(Painter& painter) override {
        if (enabled() && (hovered() || pressed())) {
            painter.fillRoundedRect({localBounds(), theme().metric(theme::kMetricRadius, 6.0f)},
                                    theme().color(pressed() ? theme::kColorPressed : theme::kColorHover));
        }
        Label::paint(painter);
    }

    void paintOverlay(Painter& painter) override {
        if (focused()) {
            StrokeStyle stroke;
            stroke.width = theme().metric(theme::kMetricFocusRing, 2.0f);
            painter.strokeRoundedRect({localBounds().inset(stroke.width * 0.5f, stroke.width * 0.5f),
                                       theme().metric(theme::kMetricRadius, 6.0f)},
                                      stroke, theme().color(theme::kColorFocus));
        }
    }

    void onHoverChanged(bool) override { requestPaint(); }

    void describe(SemanticNode& node) const override {
        node.role = SemanticRole::Button;
        node.name = text();
        if (enabled()) {
            node.actions.add(SemanticAction::Invoke);
        }
    }

    base::Status perform(const SemanticRequest& request) override {
        if (request.action != SemanticAction::Invoke) {
            return Label::perform(request);
        }
        if (enabled()) {
            bar_->openBrowser();
        }
        return base::Status::success();
    }

private:
    void applyHeight() { layoutStyle().minHeight = theme().metric(theme::kMetricControlHeight, 24.0f); }
    PresetBar* bar_;
};

[[nodiscard]] bool sameNoCase(std::string_view a, std::string_view b) noexcept {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

/// A path's last part: the file a message names.
[[nodiscard]] std::string fileNameOf(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

/// The file's name without its extension: what a bank written to it calls itself.
[[nodiscard]] std::string stemOf(const std::string& path) {
    std::string name = fileNameOf(path);
    const std::size_t dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        name.resize(dot);
    }
    return name;
}

/// The room a child takes in the bar's row, as the flex layout reckons it: its measured width held
/// to its own limits, and its margins.
[[nodiscard]] float rowRoomOf(Element& child) {
    const LayoutStyle& s = child.layout();
    const float measured = child.measure(BoxConstraints{}).width;
    float lowest = s.minWidth.value_or(0.0f);
    float highest = s.maxWidth.value_or(BoxConstraints::kUnbounded);
    if (s.width.has_value()) {
        lowest = highest = *s.width;
    }
    return std::max(lowest, std::min(s.basis.value_or(measured), highest)) + s.margin.horizontal();
}

} // namespace

PresetBar::PresetBar(processor::Instance& instance, presets::Library::Config config)
    : instance_(&instance), library_(nrt_, instance, std::move(config)) {
    LayoutStyle& style = layoutStyle();
    style.direction = FlexDirection::Row;
    style.alignItems = Align::Center;
    style.gap = kGap;
    // A row with room to spare gives it to the bar first, up to the room of every button (measure()
    // sets that maximum), and a row short of room takes it from the bar first, so that the bar folds
    // before a title beside it is clipped.
    style.grow = kGrow;
    style.shrink = kShrink;
    previous_ = &emplace<Button>("<");
    name_ = &emplace<PresetName>(*this);
    name_->setAlign(TextAlign::Center);
    name_->layoutStyle().minWidth = 150.0f; // the arrows stay put while names of any length come and go
    next_ = &emplace<Button>(">");
    browse_ = &emplace<Button>("Browse");
    save_ = &emplace<Button>("Save");
    keep_ = &emplace<Button>("KEEP");
    exportBank_ = &emplace<Button>("EXPORT BANK");
    importBank_ = &emplace<Button>("IMPORT BANK");
    more_ = &emplace<Button>("...");
    // The three after the preset buttons stand apart from them and from each other, as High Wired
    // Nerves' header spaced them.
    for (Button* apart : {keep_, exportBank_, importBank_, more_}) {
        apart->layoutStyle().margin.left = kGroupGap - kGap;
    }
    more_->setVisible(false);
    // What every button does, said by the bar so that each product's help layer covers it, as the
    // browser's controls do; a product may say it in its own words.
    previous_->setTooltip("Loads the previous preset in the list.");
    next_->setTooltip("Loads the next preset in the list.");
    name_->setTooltip("Opens your preset bank. A * means you have changed the sound since it was loaded or saved.");
    browse_->setTooltip("Opens your presets: search, filter by category, load, save as, rename, retag, delete, and "
                        "import or export one preset.");
    save_->setTooltip("Saves your changes into the current preset; a factory preset, or none, is saved as a copy. "
                      "Browse saves under a new name.");
    keep_->setAccessibleName("Keep this sound as a favourite preset");
    keep_->setTooltip("Saves the sound you are hearing as a new preset in Favourites, named after the preset it "
                      "started from. Rename or retag it under Browse.");
    exportBank_->setAccessibleName("Export every one of your presets as one bank file");
    exportBank_->setTooltip("Writes every one of your presets into one bank file, to back up, share or sell. "
                            "Anyone with this plug-in can import it.");
    importBank_->setAccessibleName("Import the presets of a bank file");
    importBank_->setTooltip("Adds every preset in a bank file to yours. Presets you already have are skipped, and "
                            "a bank made for another plug-in is refused.");
    more_->setAccessibleName("More preset actions");
    more_->setTooltip("Keep this sound, or export or import a bank of presets.");
    // Stepping through presets replaces the sound, so it is a step; Save writes a file, which no
    // snapshot could take back (docs/UNDO.md).
    previous_->setOnClick([this] {
        processor::History::Edit step;
        if (history_ != nullptr) {
            step = history_->edit("Previous preset");
        }
        if (library_.previous().ok() && step.active()) {
            static_cast<void>(step.commit());
        }
        refresh();
    });
    next_->setOnClick([this] {
        processor::History::Edit step;
        if (history_ != nullptr) {
            step = history_->edit("Next preset");
        }
        if (library_.next().ok() && step.active()) {
            static_cast<void>(step.commit());
        }
        refresh();
    });
    browse_->setOnClick([this] {
        if (browserOpen()) {
            closeBrowser();
        } else {
            openBrowser();
        }
    });
    save_->setOnClick([this] {
        static_cast<void>(library_.save());
        refresh();
    });
    keep_->setOnClick([this] { static_cast<void>(keep()); });
    exportBank_->setOnClick([this] { exportBank(); });
    importBank_->setOnClick([this] { importBank(); });
    more_->setOnClick([this] {
        if (moreOpen()) {
            closeMore();
        } else {
            openMore();
        }
    });
    library_.setOnChange([this] {
        refresh();
        if (browserOpen()) {
            browser_->refresh();
        }
    });
    instance_->bridge().addListener(this);
    refresh();
}

PresetBar::~PresetBar() {
    instance_->bridge().removeListener(this);
    library_.setOnChange({});
    if (browser_ != nullptr) {
        browser_->setOnDetached({});
        browser_->detachLibrary();
    }
    if (morePopup_ != nullptr) {
        morePopup_->setOnClose({});
        morePopup_->setOnDetached({});
    }
    if (moreMenu_ != nullptr) {
        moreMenu_->setOnActivate({});
        moreMenu_->setOnDismiss({});
    }
}

void PresetBar::refresh() {
    std::string text;
    if (const presets::Entry* entry = library_.currentEntry()) {
        text = entry->name;
    } else {
        text = library_.size() == 0 ? "No presets" : "(no preset)";
    }
    if (library_.modified()) {
        text += " *";
    }
    if (text != shown_) {
        shown_ = text;
        name_->setText(text);
    }
}

// The browser lives under the scene root (the last child, so it paints over the editor) and is
// only ever hidden, never destroyed by the bar: closing from inside an event stays safe. Either
// side may leave the scene first; each tells the other.
void PresetBar::setHistory(processor::History* history) noexcept {
    history_ = history;
    if (browser_ != nullptr) {
        browser_->setHistory(history);
    }
}

void PresetBar::openBrowser() {
    Scene* s = scene();
    if (s == nullptr) {
        return;
    }
    if (!browserOpen()) {
        browserReturnToName_ = s->focused() == name_;
    }
    if (browser_ == nullptr) {
        browser_ = &s->root().emplace<PresetBrowser>(library_);
        browser_->setHistory(history_);
        browser_->setOnClose([this] {
            if (Scene* sc = scene()) {
                sc->setFocus(browserReturnToName_ ? static_cast<Element*>(name_) : static_cast<Element*>(browse_));
            }
        });
        browser_->setOnDetached([this] { browser_ = nullptr; });
    }
    browser_->setAnchor(sceneBounds());
    browser_->refresh();
    browser_->setVisible(true);
    s->setFocus(&browser_->list());
}

void PresetBar::closeBrowser() {
    if (browser_ != nullptr) {
        browser_->close();
    }
}

bool PresetBar::browserOpen() const noexcept { return browser_ != nullptr && browser_->visible(); }

// ---- KEEP and the banks --------------------------------------------------------------------------

bool PresetBar::keep() {
    // A kept sound that is still the sound kept is kept already: a second press, or a double click,
    // would only make a copy of it. The library compares the sound itself, whoever changed it; until
    // 2026-10-05 this asked the dirty flag, which only a person's edits set, and a favourite the host's
    // automation alone had moved was never kept (LODESTONE, docs/PRESETS.md §4).
    if (const presets::Entry* current = library_.currentEntry();
        current != nullptr && current->origin == presets::Origin::User &&
        std::any_of(current->tags.begin(), current->tags.end(),
                    [](const std::string& tag) { return sameNoCase(tag, kFavourites); }) &&
        library_.matchesCurrent()) {
        report("\"" + current->name + "\" is kept already.");
        return false;
    }
    Keeping kept = keeping_ ? keeping_() : defaultKeeping();
    if (kept.name.empty()) {
        kept.name = "Kept sound";
    }
    auto saved = library_.saveNew(kept.name, {}, {}, kept.tags);
    refresh();
    if (!saved.ok()) {
        report(std::string("Could not keep the sound: ") + saved.error().message + ".");
        return false;
    }
    // The label names the kept preset already; a product with a status line hears it too.
    report("Kept \"" + library_.entries()[saved.value()].name + "\" in " + std::string(kFavourites) + ".", true);
    return true;
}

PresetBar::Keeping PresetBar::defaultKeeping() const {
    const auto taken = [this](std::string_view name) {
        const std::span<const presets::Entry> entries = library_.entries();
        return std::any_of(entries.begin(), entries.end(),
                           [name](const presets::Entry& entry) { return sameNoCase(entry.name, name); });
    };
    Keeping kept;
    const presets::Entry* current = library_.currentEntry();
    std::string base = current != nullptr ? current->name : std::string("Kept sound");
    // A kept preset kept again counts on from its original: "Pad 2" gives "Pad 3", not "Pad 2 2".
    // Only when the original is there, so that a "Studio 54" stays itself.
    if (const std::size_t space = base.find_last_of(' ');
        space != std::string::npos && space + 1 < base.size() &&
        std::all_of(base.begin() + static_cast<std::ptrdiff_t>(space) + 1, base.end(),
                    [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }) &&
        taken(std::string_view(base).substr(0, space))) {
        base.resize(space);
    }
    // Numbered past every preset's name, a factory preset's included, so that the kept one never
    // shares the name of the preset it came from.
    kept.name = base;
    for (int n = 2; n < 10000 && taken(kept.name); ++n) {
        kept.name = base + " " + std::to_string(n);
    }
    kept.tags.emplace_back(kFavourites);
    if (current != nullptr && !current->category.empty() && !sameNoCase(current->category, kFavourites)) {
        kept.tags.push_back(current->category);
    }
    return kept;
}

std::vector<FileFilter> PresetBar::bankFilters() const {
    FileFilter filter;
    filter.name = std::string(instance_->spec().name) + " preset banks";
    filter.extensions.emplace_back(presets::bank::kExtension.substr(1));
    return {std::move(filter)};
}

void PresetBar::exportBank() {
    Scene* s = scene();
    if (s == nullptr) {
        return;
    }
    FileDialogRequest request;
    request.kind = FileDialogKind::SaveFile;
    request.title = "Export your preset bank";
    request.suggestedName = std::string(instance_->spec().name) + " bank" + std::string(presets::bank::kExtension);
    request.filters = bankFilters();
    request.defaultExtension = std::string(presets::bank::kExtension.substr(1));
    // The scene drops the answer if the bar has gone by the time the person gives one.
    if (!s->chooseFiles(*this, request, [this](const FileDialogResult& result) {
            if (result.cancelled()) {
                return;
            }
            const std::string& path = result.path();
            auto exported = presets::bank::exportFile(nrt_, library_, path.c_str(), stemOf(path));
            if (!exported.ok()) {
                report(std::string("Could not export the bank: ") + exported.error().message + ".");
                return;
            }
            report(presets::bank::describe(exported.value(), fileNameOf(path)) + ".");
        })) {
        report("This host gives the plug-in no file dialogs, so a bank cannot be exported here.");
    }
}

void PresetBar::importBank() {
    Scene* s = scene();
    if (s == nullptr) {
        return;
    }
    FileDialogRequest request;
    request.kind = FileDialogKind::OpenFile;
    request.title = "Import a preset bank";
    request.filters = bankFilters();
    if (!s->chooseFiles(*this, request, [this](const FileDialogResult& result) {
            if (result.cancelled()) {
                return;
            }
            // The import rescans the library, whose announcement refreshes the label and the browser.
            auto imported = presets::bank::importFile(nrt_, library_, result.path().c_str());
            if (!imported.ok()) {
                report(std::string("Could not import the bank: ") + imported.error().message + ".");
                return;
            }
            report(presets::bank::describe(imported.value()) + ".");
        })) {
        report("This host gives the plug-in no file dialogs, so a bank cannot be imported here.");
    }
}

void PresetBar::report(std::string_view text, bool quiet) {
    if (onReport_) {
        onReport_(text);
        return;
    }
    if (quiet) {
        return;
    }
    openBrowser();
    if (browser_ != nullptr) {
        browser_->statusLabel().setText(text);
    }
}

// ---- the "..." menu ------------------------------------------------------------------------------

void PresetBar::openMore() {
    Scene* s = scene();
    if (s == nullptr) {
        return;
    }
    if (morePopup_ == nullptr) {
        // Under the scene root so it covers the whole editor, as a dropdown's list does; created
        // once, then shown and hidden (an element is never destroyed from inside its own event).
        morePopup_ = &s->root().emplace<Popup>();
        morePopup_->content().layoutStyle().padding = Edges::uniform(4.0f);
        moreMenu_ = &morePopup_->content().emplace<Menu>();
        moreMenu_->layoutStyle().grow = 1.0f;
        std::vector<MenuItem> items(3);
        items[0].text = "Keep";
        items[1].text = "Export bank";
        items[2].text = "Import bank";
        moreMenu_->setItems(std::move(items));
        moreMenu_->setOnActivate([this](std::size_t index) {
            closeMore();
            if (index == 0) {
                static_cast<void>(keep());
            } else if (index == 1) {
                exportBank();
            } else if (index == 2) {
                importBank();
            }
        });
        moreMenu_->setOnDismiss([this] { closeMore(); });
        morePopup_->setOnClose([this] {
            if (Scene* sc = scene()) {
                sc->setFocus(more_);
            }
        });
        morePopup_->setOnDetached([this] {
            morePopup_ = nullptr;
            moreMenu_ = nullptr;
        });
    }
    // The popup is a scene-root sibling, so carry the bar's appearance across.
    morePopup_->setThemeOverride(theme());
    const Size size = moreMenu_->measure(BoxConstraints::loose(s->size()));
    morePopup_->setContentSize({size.width + 8.0f, size.height + 8.0f});
    morePopup_->setAnchor(more_->sceneBounds());
    morePopup_->open();
    moreMenu_->setHighlighted(0);
    s->setFocus(moreMenu_);
}

void PresetBar::closeMore() {
    if (morePopup_ != nullptr) {
        morePopup_->close();
    }
}

bool PresetBar::moreOpen() const noexcept { return morePopup_ != nullptr && morePopup_->isOpen(); }

// ---- the fold ------------------------------------------------------------------------------------

float PresetBar::rowWidth(Fold fold) {
    float width = 0.0f;
    float shown = 0.0f;
    const auto take = [&width, &shown](Element& child) {
        width += rowRoomOf(child);
        shown += 1.0f;
    };
    take(*previous_);
    take(*name_);
    take(*next_);
    take(*browse_);
    take(*save_);
    if (fold == Fold::None) {
        take(*keep_);
        take(*exportBank_);
        take(*importBank_);
    } else if (fold == Fold::Menu) {
        take(*more_);
    }
    return width + layout().gap * (shown - 1.0f);
}

void PresetBar::applyFold(Fold fold) {
    fold_ = fold;
    keep_->setVisible(fold == Fold::None);
    exportBank_->setVisible(fold == Fold::None);
    importBank_->setVisible(fold == Fold::None);
    more_->setVisible(fold == Fold::Menu);
}

Size PresetBar::measure(const BoxConstraints& constraints) {
    const LayoutStyle& s = layout();
    Element* const buttons[] = {previous_, name_, next_, browse_, save_, keep_, exportBank_, importBank_};
    float height = 0.0f;
    for (Element* child : buttons) {
        height = std::max(height, child->measure(BoxConstraints{}).height + child->layout().margin.vertical());
    }
    // The room of every button is the most the bar grows to, which the parent reads straight after
    // this - unless a product has set a maximum of its own.
    const float every = rowWidth(Fold::None) + s.padding.horizontal();
    if (!s.maxWidth.has_value() || (autoMaxWidth_.has_value() && *s.maxWidth == *autoMaxWidth_)) {
        layoutStyle().maxWidth = every;
        autoMaxWidth_ = every;
    }
    const Size asked{rowWidth(preferredFold_) + s.padding.horizontal(), height + s.padding.vertical()};
    return layout::applySizeStyle(layout(), asked, constraints);
}

void PresetBar::setPreferredFold(Fold fold) {
    if (preferredFold_ != fold) {
        preferredFold_ = fold;
        requestLayout();
    }
}

void PresetBar::layoutChildren() {
    const float room = contentBounds().width + 0.5f; // the parent's arithmetic rounds
    applyFold(room >= rowWidth(Fold::None) ? Fold::None : room >= rowWidth(Fold::Menu) ? Fold::Menu : Fold::Hidden);
    Element::layoutChildren();
    if (fold_ != Fold::Menu && moreOpen()) {
        closeMore(); // its button has gone
    }
    if (browserOpen()) {
        browser_->setAnchor(sceneBounds()); // the bar's own bounds are final at this point
    }
}

void PresetBar::onDetached() {
    if (browser_ != nullptr) {
        browser_->setOnDetached({});
        browser_->detachLibrary();
        browser_ = nullptr;
    }
    if (morePopup_ != nullptr) {
        // The popup stays under the root, inert, until the root drops it.
        morePopup_->setOnClose({});
        morePopup_->setOnDetached({});
        morePopup_->close();
        if (moreMenu_ != nullptr) {
            moreMenu_->setOnActivate({});
            moreMenu_->setOnDismiss({});
        }
        morePopup_ = nullptr;
        moreMenu_ = nullptr;
    }
}

void PresetBar::parameterChanged(std::uint32_t, float, params::EditSource) { refresh(); }

} // namespace keel::ui
