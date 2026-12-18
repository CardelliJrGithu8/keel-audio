#pragma once

#include <keel/mod/surface.hpp>
#include <keel/processor/history.hpp>
#include <keel/ui/bind/mseg_editor.hpp>
#include <keel/ui/core/element.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/label.hpp>
#include <keel/ui/widgets/list_view.hpp>
#include <keel/ui/widgets/sheet.hpp>

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

// The modulation matrix panel (docs/MODULATION.md §6, docs/UI_DESIGN.md §12): bound to a
// mod::MatrixSurface, it lists the sources, the destinations and the connections, connects the
// selected source to the selected destination, and edits the selected connection (depth,
// polarity, curve, enabled) or removes it. Every edit lands in the matrix at once and is
// committed through the surface (the product compiles and publishes) when it is complete: a
// button or toggle at once, a depth drag at the end of its gesture. Edit opens the MSEG editor
// (mseg_editor.hpp) in a sheet under the scene root for the selected MSEG source (M31).
// Threads: Control (UI thread).

namespace keel::ui {

class MatrixPanel final : public Panel {
public:
    explicit MatrixPanel(mod::MatrixSurface& surface);
    /// The history a committed edit records itself in (docs/UNDO.md). A panel with one refreshes
    /// itself when a step is taken back, because the surface it shows is the model's.
    void setHistory(processor::History* history) noexcept { history_ = history; }

    /// Rebuilds the three lists from the surface; the selections are kept by index.
    void refresh();
    [[nodiscard]] mod::MatrixSurface& surface() noexcept { return *surface_; }

    [[nodiscard]] ListView& sourceList() noexcept { return *sources_; }
    [[nodiscard]] ListView& destinationList() noexcept { return *destinations_; }
    [[nodiscard]] ListView& connectionList() noexcept { return *connections_; }
    [[nodiscard]] Slider& depthSlider() noexcept { return *depth_; }
    [[nodiscard]] Toggle& bipolarToggle() noexcept { return *bipolar_; }
    [[nodiscard]] Toggle& enabledToggle() noexcept { return *enabled_; }
    [[nodiscard]] Button& curveButton() noexcept { return *curve_; }
    [[nodiscard]] Button& connectButton() noexcept { return *connect_; }
    /// Binds the selected destination to the next controller a person moves. Present only when the
    /// product gave its surface a controller watch: without one there is nothing to listen to, and
    /// a button that cannot work is worse than no button.
    [[nodiscard]] Button& learnButton() noexcept { return *learn_; }
    /// Asks the surface whether a controller has moved, and refreshes when one has bound itself.
    /// The panel does this itself while it is listening - it animates for the duration, so the
    /// scene ticks it every frame - and a product has nothing to remember. Public because a
    /// headless test has no frames.
    void pollLearn();
    /// While listening, so the scene ticks the panel.
    void tick(double now, double dt) override;
    [[nodiscard]] Button& removeButton() noexcept { return *remove_; }
    [[nodiscard]] Button& editButton() noexcept { return *edit_; }
    /// The MSEG editor once it exists (null before the first editSelectedSource()); the scene root
    /// owns the sheet that holds it.
    [[nodiscard]] MsegEditor* msegEditor() const noexcept { return msegEditor_; }
    [[nodiscard]] Sheet* msegSheet() const noexcept { return sheet_; }
    [[nodiscard]] bool msegEditorOpen() const noexcept;
    [[nodiscard]] Label& statusLabel() noexcept { return *status_; }
    /// The matrix connection behind the selected connection row.
    [[nodiscard]] std::optional<std::uint32_t> selectedConnection() const noexcept;
    /// The table parameter behind the selected destination row.
    [[nodiscard]] std::optional<std::uint32_t> selectedDestination() const noexcept;
    [[nodiscard]] std::optional<std::uint32_t> selectedSource() const noexcept;

    // ---- actions (what the buttons do) -------------------------------------------------------
    void connectSelected();
    void learnSelected();
    void removeSelected();
    void cycleCurve();
    /// Opens the MSEG editor for the selected source when it is an MSEG.
    void editSelectedSource();
    void closeMsegEditor();

    bool onKey(const KeyEvent& event) override;
    void onDetached() override;
    void describe(SemanticNode& node) const override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "MatrixPanel"; }

    static constexpr float kSourceWidth = 150.0f;
    static constexpr float kListHeight = 140.0f;

private:
    void selectionChanged();
    void depthChanged(float normalized);
    void commit(std::string_view success);
    /// Opens a step before the surface is written. The surface writes the live matrix at once and
    /// only publishes the plan at commit, so the state before an edit is the state before the call
    /// that makes it, not before the commit that follows it (docs/UNDO.md).
    /// Opens the undo bracket of an action unless one is open (a depth drag in progress). True when
    /// this call opened it: an action that is then refused closes it again with refuseStep.
    [[nodiscard]] bool beginStep(std::string_view label);
    /// A refused action leaves no bracket behind. An open bracket keeps every parameter change in
    /// the editor from being recorded, so until 2026-11-12 one Backspace on an empty connection list
    /// stopped undo for the whole editor, and the next action that did succeed took everything since
    /// into one step under the refused action's name.
    void refuseStep(bool opened) noexcept;
    void report(const base::Status& status, std::string_view success);

    mod::MatrixSurface* surface_;
    processor::History* history_ = nullptr;
    processor::History::Edit pending_;
    ListView* sources_;
    ListView* destinations_;
    ListView* connections_;
    Slider* depth_;
    Toggle* bipolar_;
    Toggle* enabled_;
    Button* curve_;
    Button* connect_;
    Button* learn_;
    Button* remove_;
    Button* edit_;
    Label* status_;
    Sheet* sheet_ = nullptr;             ///< under the scene root, created on the first Edit
    MsegEditor* msegEditor_ = nullptr;   ///< inside the sheet
    std::vector<std::uint32_t> destinationRows_; ///< destination row -> table parameter
    bool reflecting_ = false;                    ///< controls being set from the matrix, not the user
};

} // namespace keel::ui
