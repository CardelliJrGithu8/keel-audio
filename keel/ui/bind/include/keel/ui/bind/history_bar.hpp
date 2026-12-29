#pragma once

#include <keel/processor/history.hpp>
#include <keel/ui/core/element.hpp>
#include <keel/ui/widgets/controls.hpp>

#include <string>
#include <string_view>

// Undo and Redo for a product's editor (docs/UNDO.md): two buttons over the editor's history,
// disabled when there is nothing to take back or put again, each saying in its tooltip what it
// would do ("Undo Cutoff", "Redo Load preset"). The keyboard reaches the same history wherever the
// focus is, through the scene's shortcut handler, which `Editor` installs; this bar is what a
// person sees and points at. Threads: Control (UI thread).

namespace keel::ui {

class HistoryBar final : public Element {
public:
    explicit HistoryBar(processor::History& history);
    ~HistoryBar() override;

    /// Re-reads the history: what the buttons say and whether they are alive.
    void refresh();

    [[nodiscard]] Button& undoButton() noexcept { return *undo_; }
    [[nodiscard]] Button& redoButton() noexcept { return *redo_; }
    [[nodiscard]] processor::History& history() noexcept { return *history_; }

    void describe(SemanticNode& node) const override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "HistoryBar"; }

private:
    processor::History* history_;
    processor::History::Observer observer_ = 0;
    Button* undo_;
    Button* redo_;
};

} // namespace keel::ui
