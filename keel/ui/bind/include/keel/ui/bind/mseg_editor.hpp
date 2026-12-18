#pragma once

#include <keel/base/result.hpp>
#include <keel/mod/surface.hpp>
#include <keel/ui/core/element.hpp>
#include <keel/ui/paint/path.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/label.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

// The MSEG editor (docs/MODULATION.md §6, docs/UI_DESIGN.md §12): MsegGraph draws one Mseg source of
// a mod::MatrixSurface as the runtime plays it (the same segment curves) and edits it with the
// pointer: a point drags in time between its neighbours and in level, a segment's handle drags its
// bend, a double click on the plot adds a point and one on a point removes it, Delete removes the
// selected point, the arrow keys select and nudge. MsegEditor is the graph with its controls: the
// sustain and loop markers on the selected point, the release mode ("From level": the release
// starts from the current level), Remove, the point's readout and the status. Every edit lands
// in the matrix at once through the surface and is committed
// when it is complete: a drag at its gesture's end, everything else at once. Threads: Control.

namespace keel::ui {

class MsegGraph final : public Element {
public:
    /// After a completed edit: what it was ("Moved", "Added", ...) and the commit's status.
    using CommitCallback = std::function<void(std::string_view what, const base::Status& status)>;
    using SelectCallback = std::function<void(std::optional<std::uint32_t> point)>;

    explicit MsegGraph(mod::MatrixSurface& surface);

    /// Binds the graph to a source of the surface; a source that is not an Mseg shows nothing.
    void setSource(std::optional<std::uint32_t> source);
    [[nodiscard]] std::optional<std::uint32_t> source() const noexcept { return source_; }
    /// The bound source's spec while it is an Mseg.
    [[nodiscard]] const mod::SourceSpec* spec() const noexcept;
    /// Re-reads the spec (after an edit made elsewhere) and refits the time span.
    void refresh();
    /// Forgets the surface (its owner is going away): every edit becomes a no-op.
    void detachSurface() noexcept;

    [[nodiscard]] std::optional<std::uint32_t> selectedPoint() const noexcept { return selected_; }
    /// Selects without reporting (the editor reflects); selectPoint reports.
    void setSelectedPoint(std::optional<std::uint32_t> point);
    void selectPoint(std::optional<std::uint32_t> point);
    void setOnCommit(CommitCallback callback) { onCommit_ = std::move(callback); }
    void setOnSelect(SelectCallback callback) { onSelect_ = std::move(callback); }

    // ---- geometry (local coordinates) --------------------------------------------------------
    [[nodiscard]] Rect plotRect() const noexcept;
    /// Seconds across the plot; refitted to the envelope at every completed edit.
    [[nodiscard]] double timeSpan() const noexcept { return span_; }
    void fit();
    [[nodiscard]] Point pointPosition(std::uint32_t point) const noexcept;
    /// The bend handle of the segment that ends on `point` (1 or later): the curve's mid-time.
    [[nodiscard]] Point handlePosition(std::uint32_t point) const noexcept;
    [[nodiscard]] float timeAt(float x) const noexcept;
    [[nodiscard]] float levelAt(float y) const noexcept;
    [[nodiscard]] std::optional<std::uint32_t> pointAt(Point local) const noexcept;
    [[nodiscard]] std::optional<std::uint32_t> handleAt(Point local) const noexcept;

    // ---- edits (what the pointer and keys do; tests call them) --------------------------------
    /// Moves a point (the surface clamps); no commit. True when it landed.
    bool movePoint(std::uint32_t point, float time, float level);
    /// Bends the segment that ends on `point`; no commit.
    bool bendSegment(std::uint32_t point, float bend);
    /// Adds a point at a plot position, selects it and commits.
    [[nodiscard]] base::Result<std::uint32_t> addPointAt(Point local);
    /// Removes the selected point (the surface refuses the first) and commits.
    bool removeSelected();
    /// Commits the surface and reports; the editor calls it after its own edits.
    void commit(std::string_view what);
    [[nodiscard]] bool dragging() const noexcept { return drag_ != Drag::None; }

    Size measure(const BoxConstraints& constraints) override;
    void paint(Painter& painter) override;
    void paintOverlay(Painter& painter) override;
    bool onPointer(const PointerEvent& event) override;
    bool onKey(const KeyEvent& event) override;
    void onHoverChanged(bool hovered) override;
    void describe(SemanticNode& node) const override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "MsegGraph"; }

    static constexpr float kPointRadius = 4.5f;
    static constexpr float kHandleRadius = 3.0f;
    static constexpr float kHitRadius = 8.0f;
    static constexpr float kBendPixels = 80.0f; ///< of vertical travel for a full bend sweep
    static constexpr double kMinSpan = 0.05;    ///< seconds
    static constexpr float kInset = 6.0f;

private:
    enum class Drag : std::uint8_t { None, Point, Bend };

    void endDrag();
    [[nodiscard]] float gridStep() const noexcept;

    mod::MatrixSurface* surface_;
    std::optional<std::uint32_t> source_;
    std::optional<std::uint32_t> selected_;
    std::optional<std::uint32_t> hoveredHandle_;
    double span_ = kMinSpan;
    Drag drag_ = Drag::None;
    std::uint32_t dragPoint_ = 0;
    Point dragStart_;
    float dragTime_ = 0.0f;
    float dragLevel_ = 0.0f;
    float dragBend_ = 0.0f;
    /// The last Move's position and whether it was fine (Shift): a change of Shift re-anchors the
    /// drag at the point as that Move left it.
    Point dragLast_;
    bool dragFine_ = false;
    bool dragChanged_ = false;
    CommitCallback onCommit_;
    SelectCallback onSelect_;
    Path scratch_;
};

class MsegEditor final : public Panel {
public:
    explicit MsegEditor(mod::MatrixSurface& surface);

    void setSource(std::optional<std::uint32_t> source);
    [[nodiscard]] std::optional<std::uint32_t> source() const noexcept { return graph_->source(); }
    /// Re-reads the source and reflects the controls.
    void refresh();
    /// Forgets the surface (its owner is going away).
    void detachSurface() noexcept;

    [[nodiscard]] MsegGraph& graph() noexcept { return *graph_; }
    [[nodiscard]] Label& titleLabel() noexcept { return *title_; }
    [[nodiscard]] Label& readoutLabel() noexcept { return *readout_; }
    [[nodiscard]] Label& statusLabel() noexcept { return *status_; }
    [[nodiscard]] Toggle& sustainToggle() noexcept { return *sustain_; }
    [[nodiscard]] Toggle& loopStartToggle() noexcept { return *loopStart_; }
    [[nodiscard]] Toggle& loopEndToggle() noexcept { return *loopEnd_; }
    [[nodiscard]] Toggle& fromLevelToggle() noexcept { return *fromLevel_; }
    [[nodiscard]] Button& removeButton() noexcept { return *remove_; }

    // ---- actions (what the controls do) ------------------------------------------------------
    /// Marks the selected point as the sustain point, or clears the marker when it is.
    void toggleSustain();
    /// Starts the loop at the selected point (ending at the next point when the loop had no end
    /// after it), or clears the loop when the point starts it.
    void toggleLoopStart();
    /// Ends the loop at the selected point (starting at the previous point when the loop had no
    /// start before it), or clears the loop when the point ends it.
    void toggleLoopEnd();
    void setReleaseFromLevel(bool fromLevel);

    void describe(SemanticNode& node) const override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "MsegEditor"; }

    static constexpr float kWidth = 560.0f;
    static constexpr float kHeight = 330.0f;

private:
    void reflect();
    void report(std::string_view what, const base::Status& status);

    mod::MatrixSurface* surface_;
    MsegGraph* graph_;
    Label* title_;
    Label* readout_;
    Label* status_;
    Toggle* sustain_;
    Toggle* loopStart_;
    Toggle* loopEnd_;
    Toggle* fromLevel_;
    Button* remove_;
    bool reflecting_ = false;
};

} // namespace keel::ui
