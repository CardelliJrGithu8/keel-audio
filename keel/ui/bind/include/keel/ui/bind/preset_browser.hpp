#pragma once

#include <keel/base/roles.hpp>
#include <keel/presets/library.hpp>
#include <keel/processor/history.hpp>
#include <keel/ui/core/element.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/list_view.hpp>
#include <keel/ui/widgets/text_field.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The preset browser (docs/PRESETS.md §4): a panel dropped below the preset bar over the bar's
// library, with a search field, a category pane ("All" and the library's categories) beside the
// preset list (the factory presets, then the user's, narrowed by both), a name field, a tags field
// (comma separated; the first tag is the category: a selected preset's tags, what Save as gives a
// new preset, what Retag rewrites for a user preset, M34) and the actions load, save as, rename,
// retag, delete, and import and export through the platform's file dialogs (M38: Import copies a
// preset file into the library, as dropping one on the browser does; Export writes the selected
// user preset wherever the user says). Every control carries a tooltip saying what it does, so a
// product's help layer (Scene::setTooltipsEnabled) covers the browser without setting any of its
// own; a product may still replace one through the accessors. The element itself is a scrim that
// covers its parent (the scene root, where the bar puts it): a press outside the panel or Escape
// closes it.
// Closing only hides the element and reports it, so it is safe from inside an event; the bar
// creates one on first use and shows it again later. Threads: Control (UI thread).
//
// Its size (since 2026-09-27; the owner, through COLLISION: "too small, and I'd like users to be
// able to adjust the size as they like"). Only the two lists give up height when room is short, down
// to kMinimumListRows rows: the header, search, name and action rows keep their measured height,
// where before every row shrank and the name fields and buttons were cut through their text. The
// panel opens at kDefaultWidth and kDefaultListRows rows where the editor has room, below the bar
// when it fits there and otherwise up just far enough. A grip in its bottom-right corner resizes it,
// between minimumPanelSize() and the editor's edges; dragging it never closes the browser, and a
// double click returns it to the default. The chosen size is in scene dip, so the editor's zoom
// scales it; the browser keeps it while it is closed, and writes it beside the user presets
// (kSizeFile) so the next editor opens at it. A panel is never larger than its editor: one too
// short for even the minimum keeps the fixed rows whole and gives the lists what is left.

namespace keel::ui {

class PresetBrowser final : public Element {
public:
    explicit PresetBrowser(presets::Library& library);

    /// Rebuilds the category pane and the rows from the library; the selected category is kept
    /// by name, the selected preset by name and origin (else the library's current preset), when
    /// the filters still show them.
    void refresh();
    /// Rebuilds the preset rows alone, for the search text and the selected category.
    void refreshRows();
    /// Where the panel drops from, in scene coordinates (the bar's bounds).
    void setAnchor(const Rect& sceneRect);
    /// Called after close() hid the browser (the bar returns the focus to its button).
    void setOnClose(Callback callback) { onClose_ = std::move(callback); }
    /// Called from onDetached (the owner drops its pointer).
    void setOnDetached(Callback callback) { onDetached_ = std::move(callback); }
    /// Hides the browser and reports it; nothing happens when it is hidden already.
    void close();
    /// Forgets the library (its owner is going away): every action becomes a no-op.
    void detachLibrary() noexcept;
    /// The history a preset load records itself in (docs/UNDO.md). Loading changes the sound, so
    /// it is one step; saving, renaming, retagging and deleting change files on disk, which no
    /// state snapshot could take back, so they are not.
    void setHistory(processor::History* history) noexcept { history_ = history; }
    [[nodiscard]] presets::Library* library() const noexcept { return library_; }

    [[nodiscard]] ListView& list() noexcept { return *list_; }
    [[nodiscard]] ListView& categoryList() noexcept { return *categories_; }
    [[nodiscard]] TextField& searchField() noexcept { return *search_; }
    [[nodiscard]] TextField& nameField() noexcept { return *name_; }
    /// The tags, comma separated: the selected preset's (its category alone when it has none).
    [[nodiscard]] TextField& tagsField() noexcept { return *tags_; }
    /// The field's tags: trimmed, empties dropped, duplicates dropped.
    [[nodiscard]] std::vector<std::string> tagsFromField() const;
    /// The category the pane filters by; empty for "All".
    [[nodiscard]] std::string selectedCategory() const;
    [[nodiscard]] Button& loadButton() noexcept { return *load_; }
    [[nodiscard]] Button& saveAsButton() noexcept { return *saveAs_; }
    [[nodiscard]] Button& renameButton() noexcept { return *rename_; }
    [[nodiscard]] Button& retagButton() noexcept { return *retag_; }
    [[nodiscard]] Button& deleteButton() noexcept { return *delete_; }
    [[nodiscard]] Button& importButton() noexcept { return *import_; }
    [[nodiscard]] Button& exportButton() noexcept { return *export_; }
    [[nodiscard]] Button& closeButton() noexcept { return *close_; }
    [[nodiscard]] Label& statusLabel() noexcept { return *status_; }
    [[nodiscard]] Element& panel() noexcept { return *panel_; }
    /// The library entry behind a list row, if the row is a preset (headers are not).
    [[nodiscard]] std::optional<std::size_t> entryAt(std::size_t row) const noexcept;
    /// The list row showing a library entry.
    [[nodiscard]] std::optional<std::size_t> rowOf(std::size_t entry) const noexcept;
    [[nodiscard]] std::optional<std::size_t> selectedEntry() const noexcept;
    /// True after one press on Delete; the next press deletes.
    [[nodiscard]] bool deleteArmed() const noexcept { return deleteArmed_; }

    // ---- actions (what the buttons do) -------------------------------------------------------
    void load();
    void saveAs();
    void rename();
    /// Rewrites the selected user preset's tags from the field.
    void retag();
    void remove();
    /// Asks for a preset file and copies it into the library (M38). Nothing happens where the host
    /// has no file dialogs; a dropped file takes the same path through importFile.
    void importPreset();
    /// Asks where to write the selected user preset and copies its file there. A factory preset or
    /// no selection reports "Select a user preset", as Retag does.
    void exportPreset();
    /// Reads a preset file, loads it and saves it as a user preset; the status says what happened.
    /// This is what Import and a dropped file both end in.
    void importFile(const std::string& path);

    Size measure(const BoxConstraints& constraints) override;
    void layoutChildren() override;
    void paint(Painter& painter) override;
    bool onPointer(const PointerEvent& event) override;
    bool onKey(const KeyEvent& event) override;
    bool onDrop(const DropEvent& event) override;
    void onDetached() override;
    void describe(SemanticNode& node) const override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "PresetBrowser"; }

    // ---- size ------------------------------------------------------------------------------------
    /// The size the person chose with the grip, in scene dip; none means the default.
    [[nodiscard]] std::optional<Size> chosenSize() const noexcept { return chosenSize_; }
    /// Sets the chosen size (none: the default) and remembers it as a drag does. Layout clamps it.
    void setChosenSize(std::optional<Size> size);
    /// The smallest the panel lays out at: the fixed rows at their measured size, the lists at
    /// kMinimumListRows rows, and wide enough for the widest fixed row and both lists.
    [[nodiscard]] Size minimumPanelSize();
    /// What it opens at when nobody chose a size: kDefaultWidth wide and kDefaultListRows rows tall
    /// (each at least the minimum); layout then fits it to the editor.
    [[nodiscard]] Size defaultPanelSize();
    /// The corner grip that resizes the panel.
    [[nodiscard]] Element& resizeGrip() noexcept { return *grip_; }

    static constexpr float kCategoryWidth = 120.0f;
    static constexpr float kMinimumListWidth = 160.0f;
    static constexpr float kDefaultWidth = 640.0f;
    static constexpr std::uint32_t kDefaultListRows = 10;
    static constexpr std::uint32_t kMinimumListRows = 3;
    static constexpr float kGripSize = 12.0f;
    static constexpr float kMargin = 8.0f;
    /// The file beside the user presets that keeps the chosen size.
    static constexpr std::string_view kSizeFile = "preset-browser.json";

private:
    void selectionChanged();
    [[nodiscard]] float listRowHeight() const noexcept;
    [[nodiscard]] Size defaultFor(Size minimum) const noexcept;
    void gripPressed(Point scene);
    void gripDragged(Point scene);
    void gripReleased();
    void loadChosenSize();
    void saveChosenSize();
    /// Whether `path` names a preset file this browser would take from a drop.
    [[nodiscard]] static bool isPresetPath(std::string_view path) noexcept;
    void disarmDelete();
    void report(const base::Status& status, std::string_view success);
    [[nodiscard]] std::string typedName() const;

    base::NonRealtime nrt_; ///< the import and export file I/O runs on the UI thread, as the library's does
    presets::Library* library_;
    processor::History* history_ = nullptr;
    Panel* panel_;
    Element* header_;
    Element* lists_;
    Element* nameRow_;
    Element* actions_;
    Element* grip_;
    TextField* search_;
    ListView* categories_;
    ListView* list_;
    TextField* name_;
    TextField* tags_;
    Button* load_;
    Button* saveAs_;
    Button* rename_;
    Button* retag_;
    Button* delete_;
    Button* import_;
    Button* export_;
    Button* close_;
    Label* status_;
    std::vector<std::optional<std::size_t>> rowEntries_; ///< list row -> library entry
    std::vector<std::string> categoryRows_;              ///< category row -> category ("" for All)
    Rect anchor_;
    bool deleteArmed_ = false;
    Callback onClose_;
    Callback onDetached_;
    std::optional<Size> chosenSize_;
    bool dragging_ = false;   ///< the grip is held: the panel keeps its origin and follows the pointer
    Point dragPointer_;       ///< where the drag began, scene dip
    Point dragOrigin_;        ///< the panel's origin when it began, in this element
    Size dragStartSize_;
    Size dragSize_;
    /// Where a drag left the panel: it stays there while the browser is open and the panel fits, so
    /// letting go never moves it (a close, a reset or an editor too small for it places it afresh).
    std::optional<Point> heldOrigin_;
};

} // namespace keel::ui
