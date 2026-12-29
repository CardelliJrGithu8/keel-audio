#pragma once

#include <keel/ui/core/element.hpp>
#include <keel/ui/core/files.hpp>
#include <keel/ui/text/font.hpp>
#include <keel/ui/widgets/controls.hpp>

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// A file a product needs from the user (docs/UI_DESIGN.md §11): the path it has now, shown from
// the right so the name stays legible, and a button that asks the scene's host for a native
// dialog. Files dragged onto it from the desktop are taken as well, if they match its filters, so
// both ways of naming a file reach the same callback. Where the host has no dialogs the button is
// disabled and dropping still works. Threads: Control (UI thread).

namespace keel::ui {

using PathCallback = std::function<void(std::string_view)>;

class PathField : public Element {
public:
    explicit PathField(std::string path = {});

    /// Sets the path without firing the callback.
    void setPath(std::string_view path);
    [[nodiscard]] const std::string& path() const noexcept { return path_; }
    /// Shown muted while there is no path; also the field's accessible name.
    void setPlaceholder(std::string_view text);
    [[nodiscard]] const std::string& placeholder() const noexcept { return placeholder_; }
    /// What the button says ("Browse" by default).
    void setButtonText(std::string_view text);

    /// What the dialog asks for; also decides which dropped files are taken.
    void setFilters(std::vector<FileFilter> filters);
    [[nodiscard]] const std::vector<FileFilter>& filters() const noexcept { return filters_; }
    void setDialogKind(FileDialogKind kind) noexcept { kind_ = kind; }
    [[nodiscard]] FileDialogKind dialogKind() const noexcept { return kind_; }
    /// The dialog's caption; empty takes the placeholder.
    void setDialogTitle(std::string_view title);
    /// SaveFile: what the name field starts with.
    void setSuggestedName(std::string_view name);
    /// Where the dialog opens when the field has no path yet.
    void setStartDirectory(std::string_view directory);

    /// Fires when the user chooses a path, from the dialog or from a dropped file.
    void setOnChoose(PathCallback callback) { onChoose_ = std::move(callback); }

    /// Opens the dialog, as the button does. Does nothing when the host has none.
    void browse();
    [[nodiscard]] Button& browseButton() noexcept { return *browse_; }
    /// Whether `path` is one this field would take (its filters decide; no filters take anything).
    [[nodiscard]] bool accepts(std::string_view path) const;
    /// The box the path is drawn in, in local coordinates.
    [[nodiscard]] Rect textBox() const noexcept;

    Size measure(const BoxConstraints& constraints) override;
    void layoutChildren() override;
    void paint(Painter& painter) override;
    bool onDrop(const DropEvent& event) override;
    void onThemeChanged() override;
    void onAttached() override;
    void describe(SemanticNode& node) const override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "PathField"; }

    /// The width the field asks for when its style fixes none.
    static constexpr float kPreferredWidth = 260.0f;

private:
    LookScratch lookScratch_; ///< the paths a look records the box into
    [[nodiscard]] text::FontSpec fontSpec() const;
    void reshape();
    void invalidateShape() noexcept { shaped_ = false; }
    void chosen(std::string path);
    void updateButton();

    std::string path_;
    std::string placeholder_;
    std::string dialogTitle_;
    std::string suggestedName_;
    std::string startDirectory_;
    std::string shown_; ///< the path as it is drawn: elided from the left when it does not fit
    std::vector<FileFilter> filters_;
    FileDialogKind kind_ = FileDialogKind::OpenFile;
    Button* browse_;
    bool shaped_ = false;
    float shapedWidth_ = -1.0f;
    GlyphRun run_;
    std::vector<text::ShapedGlyph> scratch_;
    text::FontMetrics metrics_;
    PathCallback onChoose_;
};

} // namespace keel::ui
