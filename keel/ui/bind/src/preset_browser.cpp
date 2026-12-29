#include <keel/ui/bind/preset_browser.hpp>

#include <keel/base/file.hpp>
#include <keel/base/path.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/ui/core/scene.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <functional>
#include <system_error>

namespace keel::ui {

namespace {

[[nodiscard]] std::string trimmed(std::string_view text) {
    while (!text.empty() && text.front() == ' ') {
        text.remove_prefix(1);
    }
    while (!text.empty() && text.back() == ' ') {
        text.remove_suffix(1);
    }
    return std::string(text);
}

/// The corner grip: three short diagonal strokes that resize the panel they sit in. It takes the
/// pointer on a press, so a drag reaches it wherever the pointer goes and never the scrim that
/// closes the browser; a double click asks for the default size.
class ResizeGrip final : public Element {
public:
    std::function<void(Point)> onPress;
    std::function<void(Point)> onDrag;
    std::function<void()> onRelease;
    std::function<void()> onReset;

    ResizeGrip() {
        layoutStyle().position = Positioning::Absolute;
        layoutStyle().width = PresetBrowser::kGripSize;
        layoutStyle().height = PresetBrowser::kGripSize;
        setCursor(Cursor::ResizeDiagonalDown);
        setTooltip("Drag to resize the browser; double-click to return it to its usual size");
    }

    bool onPointer(const PointerEvent& event) override {
        switch (event.kind) {
        case PointerKind::Down:
            if (event.button == PointerButton::Primary) {
                if (event.clickCount >= 2) {
                    if (onReset) {
                        onReset();
                    }
                } else if (onPress) {
                    onPress(event.scenePosition);
                }
            }
            return true;
        case PointerKind::Move:
            if (pressed() && onDrag) {
                onDrag(event.scenePosition);
            }
            return pressed();
        case PointerKind::Up:
        case PointerKind::Cancel:
            if (onRelease) {
                onRelease();
            }
            return true;
        default:
            return false;
        }
    }

    void paint(Painter& painter) override {
        const Rect box = localBounds();
        const Color color = theme().color(theme::kColorTextMuted);
        for (const float inset : {3.0f, 6.5f, 10.0f}) {
            painter.strokeLine({box.right() - inset, box.bottom() - 1.5f}, {box.right() - 1.5f, box.bottom() - inset}, 1.2f,
                               color);
        }
    }

    [[nodiscard]] std::string_view typeName() const noexcept override { return "ResizeGrip"; }
};

} // namespace

PresetBrowser::PresetBrowser(presets::Library& library) : library_(&library) {
    layoutStyle().position = Positioning::Absolute;
    // Modal like a popup, though it is not one: while the browser is up, the editor behind it is
    // not somewhere the keyboard or an assistive technology should be able to wander.
    setFocusScope(FocusScope::Modal);

    panel_ = &emplace<Panel>();
    panel_->setId("preset-browser");
    LayoutStyle ps;
    ps.position = Positioning::Absolute;
    ps.direction = FlexDirection::Column;
    ps.alignItems = Align::Stretch;
    ps.padding = Edges::uniform(12.0f);
    ps.gap = 8.0f;
    panel_->setLayout(ps);

    // Every row but the lists keeps its measured height (shrink 0): when room is short only the lists
    // give way, down to kMinimumListRows rows, which layoutChildren sets as their floor.
    Element& header = panel_->emplace<Element>();
    header_ = &header;
    header.layoutStyle().alignItems = Align::Center;
    header.layoutStyle().gap = 8.0f;
    header.layoutStyle().shrink = 0.0f;
    header.emplace<Label>("Presets", theme::kFontTitle);
    Element& spacer = header.emplace<Element>();
    spacer.layoutStyle().grow = 1.0f;
    close_ = &header.emplace<Button>("Close");
    close_->setTooltip("Close the browser; Escape or a click outside it does the same");

    search_ = &panel_->emplace<TextField>();
    search_->setId("preset-search");
    search_->setPlaceholder("Search");
    search_->setTooltip("Show only the presets whose name, category, tags or author contain every word typed");
    search_->layoutStyle().shrink = 0.0f;

    Element& lists = panel_->emplace<Element>();
    lists_ = &lists;
    lists.layoutStyle().alignItems = Align::Stretch;
    lists.layoutStyle().gap = 8.0f;
    lists.layoutStyle().grow = 1.0f;
    categories_ = &lists.emplace<ListView>();
    categories_->setId("preset-categories");
    categories_->layoutStyle().width = kCategoryWidth;
    categories_->setTooltip("Categories and how many presets each holds; click one to list only its presets");
    // A list describes itself without a name, so its tooltip would be read out as one: each says
    // what it holds instead (docs/adr/0023).
    categories_->setAccessibleName("Categories");
    list_ = &lists.emplace<ListView>();
    list_->setId("preset-list");
    list_->layoutStyle().grow = 1.0f;
    list_->setTooltip("Factory presets, then user presets; click one to select it, double-click to load it");
    list_->setAccessibleName("Presets");

    Element& nameRow = panel_->emplace<Element>();
    nameRow_ = &nameRow;
    nameRow.layoutStyle().alignItems = Align::Center;
    nameRow.layoutStyle().gap = 8.0f;
    nameRow.layoutStyle().shrink = 0.0f;
    name_ = &nameRow.emplace<TextField>();
    name_->setPlaceholder("Preset name");
    name_->layoutStyle().grow = 1.0f;
    name_->setTooltip("The name Save as and Rename use; Enter saves the sound as a new preset");
    tags_ = &nameRow.emplace<TextField>();
    tags_->setId("preset-tags");
    tags_->setPlaceholder("Category, tags");
    tags_->layoutStyle().grow = 1.0f;
    tags_->setTooltip("Comma-separated tags for Save as and Retag; the first is the category, Enter retags");
    saveAs_ = &nameRow.emplace<Button>("Save as");

    Element& actions = panel_->emplace<Element>();
    actions_ = &actions;
    actions.layoutStyle().alignItems = Align::Center;
    actions.layoutStyle().gap = 8.0f;
    actions.layoutStyle().shrink = 0.0f;
    load_ = &actions.emplace<Button>("Load");
    load_->setTooltip("Load the selected preset; double-clicking it in the list does the same");
    rename_ = &actions.emplace<Button>("Rename");
    retag_ = &actions.emplace<Button>("Retag");
    retag_->setTooltip("Rewrite the selected preset's tags from the field; the first is its category");
    rename_->setTooltip("Rename the selected preset to the name field's text");
    saveAs_->setTooltip("Save the current sound as a new preset with the name and tags");
    delete_ = &actions.emplace<Button>("Delete");
    delete_->setTooltip("Delete the selected user preset from disk; press again to confirm");
    import_ = &actions.emplace<Button>("Import");
    import_->setTooltip("Copy a preset file into the library; a file dropped on the browser does the same");
    export_ = &actions.emplace<Button>("Export");
    export_->setTooltip("Write the selected user preset to a file of your choosing");
    status_ = &actions.emplace<Label>(std::string(), theme::kFontSmall, theme::kColorTextMuted);
    status_->layoutStyle().grow = 1.0f;
    status_->layoutStyle().minWidth = 10.0f;
    status_->setAlign(TextAlign::End);

    auto& grip = panel_->emplace<ResizeGrip>();
    grip_ = &grip;
    grip.onPress = [this](Point scene) { gripPressed(scene); };
    grip.onDrag = [this](Point scene) { gripDragged(scene); };
    grip.onRelease = [this] { gripReleased(); };
    grip.onReset = [this] { setChosenSize(std::nullopt); };
    loadChosenSize();

    search_->setOnChange([this](std::string_view) { refreshRows(); });
    categories_->setOnSelect([this](std::optional<std::size_t>) { refreshRows(); });
    list_->setOnSelect([this](std::optional<std::size_t>) { selectionChanged(); });
    list_->setOnActivate([this](std::size_t) { load(); });
    name_->setOnSubmit([this](std::string_view) { saveAs(); });
    name_->setOnChange([this](std::string_view) { disarmDelete(); });
    tags_->setOnSubmit([this](std::string_view) { retag(); });
    tags_->setOnChange([this](std::string_view) { disarmDelete(); });
    retag_->setOnClick([this] { retag(); });
    close_->setOnClick([this] { close(); });
    load_->setOnClick([this] { load(); });
    saveAs_->setOnClick([this] { saveAs(); });
    rename_->setOnClick([this] { rename(); });
    delete_->setOnClick([this] { remove(); });
    import_->setOnClick([this] { importPreset(); });
    export_->setOnClick([this] { exportPreset(); });
    refresh();
}

// ---- rows --------------------------------------------------------------------------------------

std::optional<std::size_t> PresetBrowser::entryAt(std::size_t row) const noexcept {
    return row < rowEntries_.size() ? rowEntries_[row] : std::nullopt;
}

std::optional<std::size_t> PresetBrowser::rowOf(std::size_t entry) const noexcept {
    for (std::size_t row = 0; row < rowEntries_.size(); ++row) {
        if (rowEntries_[row] == entry) {
            return row;
        }
    }
    return std::nullopt;
}

std::optional<std::size_t> PresetBrowser::selectedEntry() const noexcept {
    const std::optional<std::size_t> row = list_->selected();
    return row.has_value() ? entryAt(*row) : std::nullopt;
}

std::string PresetBrowser::selectedCategory() const {
    const std::optional<std::size_t> row = categories_->selected();
    return row.has_value() && *row < categoryRows_.size() ? categoryRows_[*row] : std::string();
}

void PresetBrowser::refresh() {
    if (library_ == nullptr) {
        categoryRows_.clear();
        categories_->setRows({});
        refreshRows();
        return;
    }
    // The pane: All, then the library's categories with their counts; the selection is kept by name.
    const std::string keepCategory = selectedCategory();
    const std::span<const presets::Entry> all = library_->entries();
    std::vector<ListRow> categoryRows;
    categoryRows_.clear();
    categoryRows.push_back(ListRow{"All", std::to_string(all.size()), false});
    categoryRows_.emplace_back();
    std::optional<std::size_t> selectCategory = 0;
    for (const std::string& category : library_->categories()) {
        std::size_t count = 0;
        for (const presets::Entry& e : all) {
            count += presets::matches(e, std::string_view(), category) ? 1 : 0;
        }
        if (category == keepCategory) {
            selectCategory = categoryRows.size();
        }
        categoryRows.push_back(ListRow{category, std::to_string(count), false});
        categoryRows_.push_back(category);
    }
    categories_->setRows(std::move(categoryRows));
    categories_->setSelected(selectCategory);
    refreshRows();
}

void PresetBrowser::refreshRows() {
    if (library_ == nullptr) {
        rowEntries_.clear();
        list_->setRows({});
        selectionChanged();
        return;
    }
    // Remember what to select by identity: the selected preset, else the library's current one.
    std::string keepName;
    presets::Origin keepOrigin = presets::Origin::User;
    bool keep = false;
    const std::span<const presets::Entry> entries = library_->entries();
    if (const std::optional<std::size_t> entry = selectedEntry(); entry.has_value() && *entry < entries.size()) {
        keep = true;
        keepName = entries[*entry].name;
        keepOrigin = entries[*entry].origin;
    } else if (const presets::Entry* current = library_->currentEntry()) {
        keep = true;
        keepName = current->name;
        keepOrigin = current->origin;
    }
    const std::string search = search_->text();
    const std::string category = selectedCategory();
    std::vector<ListRow> rows;
    rowEntries_.clear();
    bool factoryHeader = false;
    bool userHeader = false;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const presets::Entry& e = entries[i];
        if (!presets::matches(e, search, category)) {
            continue;
        }
        if (e.origin == presets::Origin::Factory && !factoryHeader) {
            rows.push_back(ListRow{"Factory", std::string(), true});
            rowEntries_.push_back(std::nullopt);
            factoryHeader = true;
        } else if (e.origin == presets::Origin::User && !userHeader) {
            rows.push_back(ListRow{"User", std::string(), true});
            rowEntries_.push_back(std::nullopt);
            userHeader = true;
        }
        rows.push_back(ListRow{e.name, e.category, false});
        rowEntries_.push_back(i);
    }
    if (rows.empty()) {
        rows.push_back(ListRow{entries.empty() ? "No presets" : "No matches", std::string(), true});
        rowEntries_.push_back(std::nullopt);
    }
    list_->setRows(std::move(rows));
    std::optional<std::size_t> select;
    if (keep) {
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].name == keepName && entries[i].origin == keepOrigin) {
                select = rowOf(i);
                break;
            }
        }
    }
    list_->setSelected(select);
    selectionChanged();
}

void PresetBrowser::selectionChanged() {
    const std::optional<std::size_t> entry = selectedEntry();
    const bool valid = entry.has_value() && library_ != nullptr && *entry < library_->entries().size();
    const bool user = valid && library_->entries()[*entry].origin == presets::Origin::User;
    if (valid) {
        const presets::Entry& selected = library_->entries()[*entry];
        name_->setText(selected.name);
        // The tags, or the category alone (a factory preset's table category, say) when there are none.
        std::string joined;
        for (const std::string& tag : selected.tags) {
            joined += (joined.empty() ? "" : ", ") + tag;
        }
        tags_->setText(joined.empty() ? selected.category : joined);
    }
    load_->setEnabled(valid);
    rename_->setEnabled(user);
    retag_->setEnabled(user);
    delete_->setEnabled(user);
    // Both dialogs need a host that has them; without one Import is dead and a dropped file is the
    // only way in (M38).
    const Scene* host = scene();
    const bool dialogs = host != nullptr && host->fileDialogsAvailable();
    import_->setEnabled(dialogs && library_ != nullptr);
    export_->setEnabled(dialogs && user);
    disarmDelete();
}

void PresetBrowser::disarmDelete() {
    if (!deleteArmed_) {
        return;
    }
    deleteArmed_ = false;
    delete_->setText("Delete");
}

void PresetBrowser::report(const base::Status& status, std::string_view success) {
    status_->setText(status.ok() ? success : std::string_view(status.error().message));
}

std::vector<std::string> PresetBrowser::tagsFromField() const {
    std::vector<std::string> tags;
    const std::string text = tags_->text();
    std::size_t begin = 0;
    while (begin <= text.size()) {
        const std::size_t comma = text.find(',', begin);
        const std::size_t end = comma == std::string::npos ? text.size() : comma;
        const std::string tag = trimmed(std::string_view(text).substr(begin, end - begin));
        if (!tag.empty() && std::find(tags.begin(), tags.end(), tag) == tags.end()) {
            tags.push_back(tag);
        }
        if (comma == std::string::npos) {
            break;
        }
        begin = comma + 1;
    }
    return tags;
}

std::string PresetBrowser::typedName() const {
    const std::string name = trimmed(name_->text());
    return name.empty() ? std::string("Preset") : name;
}

// ---- actions -----------------------------------------------------------------------------------

void PresetBrowser::load() {
    const std::optional<std::size_t> entry = selectedEntry();
    if (library_ == nullptr || !entry.has_value()) {
        return;
    }
    // One step, whatever the preset moved: the bracket takes the sound before and after.
    processor::History::Edit step;
    if (history_ != nullptr) {
        step = history_->edit("Load preset");
    }
    const base::Status loaded = library_->load(*entry);
    if (loaded.ok() && step.active()) {
        static_cast<void>(step.commit());
    }
    report(loaded, "Loaded");
}

void PresetBrowser::saveAs() {
    if (library_ == nullptr) {
        return;
    }
    // The tags field's tags become the preset's (the first its category); empty means none.
    const base::Result<std::size_t> saved = library_->saveAs(typedName(), {}, {}, tagsFromField());
    if (saved.ok()) {
        refresh();
        list_->setSelected(rowOf(saved.value()));
        selectionChanged();
    }
    report(saved.status(), "Saved");
}

void PresetBrowser::rename() {
    const std::optional<std::size_t> entry = selectedEntry();
    if (library_ == nullptr || !entry.has_value()) {
        return;
    }
    const base::Result<std::size_t> renamed = library_->rename(*entry, typedName());
    if (renamed.ok()) {
        refresh();
        list_->setSelected(rowOf(renamed.value()));
        selectionChanged();
    }
    report(renamed.status(), "Renamed");
}

void PresetBrowser::retag() {
    const std::optional<std::size_t> entry = selectedEntry();
    if (library_ == nullptr) {
        return;
    }
    if (!entry.has_value() || library_->entries()[*entry].origin != presets::Origin::User) {
        status_->setText("Select a user preset");
        return;
    }
    const base::Result<std::size_t> retagged = library_->retag(*entry, tagsFromField());
    if (retagged.ok()) {
        refresh();
        list_->setSelected(rowOf(retagged.value()));
        selectionChanged();
    }
    report(retagged.status(), "Retagged");
}

void PresetBrowser::remove() {
    const std::optional<std::size_t> entry = selectedEntry();
    if (library_ == nullptr || !entry.has_value()) {
        return;
    }
    if (!deleteArmed_) {
        deleteArmed_ = true;
        delete_->setText("Confirm");
        status_->setText("Press again to delete");
        return;
    }
    const base::Status removed = library_->remove(*entry);
    disarmDelete();
    refresh();
    report(removed, "Deleted");
}

// ---- element -----------------------------------------------------------------------------------

void PresetBrowser::setAnchor(const Rect& sceneRect) {
    if (sceneRect == anchor_) {
        return;
    }
    anchor_ = sceneRect;
    requestLayout();
}

void PresetBrowser::close() {
    if (!visible()) {
        return;
    }
    disarmDelete();
    dragging_ = false;
    heldOrigin_.reset(); // the next open places it from the bar again
    setVisible(false);
    if (onClose_) {
        onClose_();
    }
}

void PresetBrowser::detachLibrary() noexcept {
    library_ = nullptr;
    onClose_ = {};
    setVisible(false);
}

Size PresetBrowser::measure(const BoxConstraints& constraints) {
    // The scrim covers its parent: the parent's whole box, padding included.
    if (Element* p = parent()) {
        const Edges& padding = p->layout().padding;
        layoutStyle().offset = {-padding.left, -padding.top};
        return p->size();
    }
    return constraints.constrain(defaultPanelSize());
}

float PresetBrowser::listRowHeight() const noexcept { return std::max(list_->rowHeight(), categories_->rowHeight()); }

Size PresetBrowser::minimumPanelSize() {
    const LayoutStyle& ps = panel_->layoutStyle();
    const BoxConstraints loose = BoxConstraints::loose({BoxConstraints::kUnbounded, BoxConstraints::kUnbounded});
    float width = kCategoryWidth + lists_->layoutStyle().gap + kMinimumListWidth;
    float height = 0.0f;
    for (Element* row : {header_, static_cast<Element*>(search_), nameRow_, actions_}) {
        const Size natural = row->measure(loose);
        width = std::max(width, natural.width);
        height += natural.height;
    }
    height += static_cast<float>(kMinimumListRows) * listRowHeight() + 4.0f * ps.gap; // four gaps between five rows
    return {width + ps.padding.left + ps.padding.right, height + ps.padding.top + ps.padding.bottom};
}

Size PresetBrowser::defaultFor(Size minimum) const noexcept {
    return {std::max(kDefaultWidth, minimum.width),
            minimum.height + static_cast<float>(kDefaultListRows - kMinimumListRows) * listRowHeight()};
}

Size PresetBrowser::defaultPanelSize() { return defaultFor(minimumPanelSize()); }

void PresetBrowser::layoutChildren() {
    const Rect box = localBounds();
    const Point origin = toScene({0.0f, 0.0f});
    const Rect anchor{anchor_.x - origin.x, anchor_.y - origin.y, anchor_.width, anchor_.height};
    const float rowsFloor = static_cast<float>(kMinimumListRows) * listRowHeight();
    lists_->layoutStyle().minHeight = rowsFloor;
    const Size minimum = minimumPanelSize();
    const Size room{std::max(box.width - 2.0f * kMargin, 0.0f), std::max(box.height - 2.0f * kMargin, 0.0f)};
    Point at;
    Size size;
    if (dragging_) {
        at = dragOrigin_; // a held grip moves the far corner only
        size = dragSize_;
    } else {
        // The chosen size, or the default, fitted to the editor and no smaller than the minimum - unless
        // the editor cannot hold the minimum, when the panel fills it (below).
        const Size wanted = chosenSize_.value_or(defaultFor(minimum));
        size.width = std::min(std::max(minimum.width, std::min(wanted.width, room.width)), room.width);
        size.height = std::min(std::max(minimum.height, std::min(wanted.height, room.height)), room.height);
        if (heldOrigin_.has_value() && heldOrigin_->x + size.width <= box.width - kMargin + 0.01f &&
            heldOrigin_->y + size.height <= box.height - kMargin + 0.01f) {
            at = *heldOrigin_; // where the last drag left it
        } else {
            heldOrigin_.reset();
            at.x = std::clamp(anchor.x, kMargin, std::max(box.width - size.width - kMargin, kMargin));
            // Below the bar when it fits there; otherwise up just as far as it needs, and no higher than
            // the top margin.
            const float below = anchor.bottom() + 4.0f;
            at.y = below + size.height <= box.height - kMargin ? below : std::max(kMargin, box.height - kMargin - size.height);
        }
    }
    // An editor too short even for the minimum (none of the products today: COLLISION's, the
    // shortest, holds it with room to spare) keeps the fixed rows whole and gives the lists what is
    // left, rather than cut a row through its text; a panel cannot be taller than its editor.
    lists_->layoutStyle().minHeight = std::clamp(size.height - (minimum.height - rowsFloor), 0.0f, rowsFloor);
    LayoutStyle& style = panel_->layoutStyle();
    style.offset = at;
    style.width = size.width;
    style.height = size.height;
    // The grip sits in the panel's bottom-right corner, in its padding: an absolute child's offset is
    // taken from the content box.
    grip_->layoutStyle().offset = {size.width - style.padding.left - kGripSize - 2.0f,
                                   size.height - style.padding.top - kGripSize - 2.0f};
    Element::layoutChildren();
}

// ---- size ----------------------------------------------------------------------------------------

void PresetBrowser::setChosenSize(std::optional<Size> size) {
    dragging_ = false;
    heldOrigin_.reset();
    chosenSize_ = size;
    saveChosenSize();
    requestLayout();
}

void PresetBrowser::gripPressed(Point scene) {
    dragging_ = true;
    dragPointer_ = scene;
    const Rect panel = panel_->bounds();
    dragOrigin_ = {panel.x, panel.y};
    dragStartSize_ = {panel.width, panel.height};
    dragSize_ = dragStartSize_;
}

void PresetBrowser::gripDragged(Point scene) {
    if (!dragging_) {
        return;
    }
    const Rect box = localBounds();
    const Size minimum = minimumPanelSize();
    // Between the minimum and the editor's far edges; the panel's origin stays where the drag began.
    const float maxWidth = std::max(box.width - kMargin - dragOrigin_.x, 0.0f);
    const float maxHeight = std::max(box.height - kMargin - dragOrigin_.y, 0.0f);
    dragSize_ = {std::clamp(dragStartSize_.width + (scene.x - dragPointer_.x), std::min(minimum.width, maxWidth), maxWidth),
                 std::clamp(dragStartSize_.height + (scene.y - dragPointer_.y), std::min(minimum.height, maxHeight), maxHeight)};
    requestLayout();
}

void PresetBrowser::gripReleased() {
    if (!dragging_) {
        return;
    }
    dragging_ = false;
    // A press that did not move chooses nothing: the first click of a double click, or a click by
    // mistake, would otherwise pin today's default for good.
    if (dragSize_.width != dragStartSize_.width || dragSize_.height != dragStartSize_.height) {
        chosenSize_ = dragSize_;
        heldOrigin_ = dragOrigin_;
        saveChosenSize();
    }
    requestLayout();
}

void PresetBrowser::loadChosenSize() {
    if (library_ == nullptr || library_->userDirectory().empty()) {
        return;
    }
    const std::string path = base::utf8FromPath(base::pathFromUtf8(library_->userDirectory()) / base::pathFromUtf8(kSizeFile));
    const auto bytes = base::readFile(nrt_, path.c_str());
    if (!bytes.ok()) {
        return; // nothing chosen yet
    }
    const auto tree = state::json::decode(
        std::string_view(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()));
    if (!tree.ok()) {
        return;
    }
    const double width = tree.value().get<double>("width", 0.0);
    const double height = tree.value().get<double>("height", 0.0);
    const auto usable = [](double v) { return std::isfinite(v) && v >= 1.0 && v <= 100000.0; };
    if (usable(width) && usable(height)) {
        chosenSize_ = Size{static_cast<float>(width), static_cast<float>(height)};
    }
}

void PresetBrowser::saveChosenSize() {
    if (library_ == nullptr || library_->userDirectory().empty()) {
        return;
    }
    // No size written means the default, so a reset overwrites the file rather than deleting it.
    state::Tree tree;
    if (chosenSize_.has_value()) {
        tree.set("width", static_cast<double>(chosenSize_->width));
        tree.set("height", static_cast<double>(chosenSize_->height));
    }
    const std::string text = state::json::encode(tree, true);
    const std::filesystem::path directory = base::pathFromUtf8(library_->userDirectory());
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    const std::string path = base::utf8FromPath(directory / base::pathFromUtf8(kSizeFile));
    // Nowhere to write it (a read-only folder) leaves the size remembered for this editor only.
    static_cast<void>(base::writeFile(nrt_, path.c_str(), std::as_bytes(std::span<const char>(text.data(), text.size()))));
}

void PresetBrowser::paint(Painter& painter) {
    painter.fillRect(localBounds(), theme().color(theme::kColorScrim, Color(0.0f, 0.0f, 0.0f, 0.35f)));
}

bool PresetBrowser::onPointer(const PointerEvent& event) {
    if (event.kind == PointerKind::Enter || event.kind == PointerKind::Leave) {
        return false;
    }
    if (event.kind == PointerKind::Down && !panel_->bounds().contains(event.position)) {
        close();
    }
    return true; // nothing under the scrim reacts while it is up
}

bool PresetBrowser::onKey(const KeyEvent& event) {
    if (event.kind == KeyKind::Down && event.key == Key::Escape) {
        close();
        return true;
    }
    return false;
}

void PresetBrowser::onDetached() {
    if (onDetached_) {
        onDetached_();
    }
}

// ---- import and export (M38) ---------------------------------------------------------------------

bool PresetBrowser::isPresetPath(std::string_view path) noexcept {
    if (path.size() <= presets::kFileExtension.size()) {
        return false;
    }
    const std::string_view tail = path.substr(path.size() - presets::kFileExtension.size());
    return std::equal(tail.begin(), tail.end(), presets::kFileExtension.begin(), [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    });
}

namespace {

/// The file name without its directory or extension: what an imported preset is called when its
/// envelope carries no name of its own.
[[nodiscard]] std::string nameFromPath(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    const std::size_t dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        name.resize(dot);
    }
    return name;
}

/// The filter both dialogs use.
[[nodiscard]] std::vector<FileFilter> presetFilters() {
    FileFilter filter;
    filter.name = "Keel presets";
    filter.extensions.push_back(std::string(presets::kFileExtension.substr(1)));
    return {std::move(filter)};
}

} // namespace

void PresetBrowser::importFile(const std::string& path) {
    if (library_ == nullptr || path.empty()) {
        return;
    }
    auto bytes = base::readFile(nrt_, path.c_str());
    if (!bytes.ok()) {
        report(bytes.status(), {});
        return;
    }
    // A dropped path is untrusted input (docs/ARCHITECTURE.md): the decode is what decides whether
    // the file is a preset at all, before anything is loaded or written.
    auto decoded = presets::decode(bytes.value());
    if (!decoded.ok()) {
        report(decoded.status(), {});
        return;
    }
    processor::History::Edit step;
    if (history_ != nullptr) {
        step = history_->edit("Import preset");
    }
    const base::Status loaded = presets::loadBytes(library_->instance(), bytes.value());
    if (!loaded.ok()) {
        report(loaded, {});
        return;
    }
    if (step.active()) {
        static_cast<void>(step.commit());
    }
    const state::PresetMetadata& meta = decoded.value().meta;
    const std::string name = meta.name.empty() ? nameFromPath(path) : meta.name;
    auto saved = library_->saveAs(name, meta.author, meta.description, meta.tags);
    if (!saved.ok()) {
        report(saved.status(), {});
        return;
    }
    refresh();
    if (const auto row = rowOf(saved.value())) {
        list_->setSelected(*row);
    }
    selectionChanged();
    report({}, "Imported");
}

void PresetBrowser::importPreset() {
    Scene* host = scene();
    if (library_ == nullptr || host == nullptr) {
        return;
    }
    FileDialogRequest request;
    request.kind = FileDialogKind::OpenFile;
    request.title = "Import preset";
    request.filters = presetFilters();
    request.startDirectory = library_->userDirectory();
    // The scene drops the answer if the browser has gone by the time the user gives one.
    if (!host->chooseFiles(*this, request, [this](const FileDialogResult& result) {
            if (!result.cancelled()) {
                importFile(result.path());
            }
        })) {
        report(base::baseError(base::BaseError::Unsupported, "No file dialogs here"), {});
    }
}

void PresetBrowser::exportPreset() {
    Scene* host = scene();
    if (library_ == nullptr || host == nullptr) {
        return;
    }
    const auto entry = selectedEntry();
    if (!entry || library_->entries()[*entry].origin != presets::Origin::User) {
        status_->setText("Select a user preset");
        return;
    }
    const presets::Entry& chosen = library_->entries()[*entry];
    FileDialogRequest request;
    request.kind = FileDialogKind::SaveFile;
    request.title = "Export preset";
    request.filters = presetFilters();
    request.suggestedName = chosen.name + std::string(presets::kFileExtension);
    const std::string source = chosen.path;
    if (!host->chooseFiles(*this, request, [this, source](const FileDialogResult& result) {
            if (result.cancelled()) {
                return;
            }
            // Copy the file's own bytes: what is exported is the preset as it was saved, not a
            // re-encoding of whatever the instance holds now.
            auto bytes = base::readFile(nrt_, source.c_str());
            if (!bytes.ok()) {
                report(bytes.status(), {});
                return;
            }
            report(base::writeFile(nrt_, result.path().c_str(), bytes.value()), "Exported");
        })) {
        report(base::baseError(base::BaseError::Unsupported, "No file dialogs here"), {});
    }
}

bool PresetBrowser::onDrop(const DropEvent& event) {
    if (library_ == nullptr || !visible()) {
        return false;
    }
    // The whole browser takes a dropped preset, wherever over it the drag is let go.
    const auto file = std::find_if(event.paths.begin(), event.paths.end(),
                                   [](const std::string& path) { return isPresetPath(path); });
    if (file == event.paths.end()) {
        return false;
    }
    if (event.kind == DropKind::Drop) {
        importFile(*file);
    }
    return event.kind != DropKind::Leave;
}

void PresetBrowser::describe(SemanticNode& node) const {
    node.role = SemanticRole::Group;
    node.name = "Preset browser";
}

} // namespace keel::ui
