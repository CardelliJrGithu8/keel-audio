#include <keel/ui/bind/history_bar.hpp>

namespace keel::ui {

HistoryBar::HistoryBar(processor::History& history) : history_(&history) {
    layoutStyle().alignItems = Align::Center;
    layoutStyle().gap = 6.0f;
    undo_ = &emplace<Button>("Undo");
    redo_ = &emplace<Button>("Redo");
    undo_->setOnClick([this] {
        static_cast<void>(history_->undo());
        refresh();
    });
    redo_->setOnClick([this] {
        static_cast<void>(history_->redo());
        refresh();
    });
    // Anything that changes the history, from anywhere, brings the buttons up to date: a knob the
    // person turned somewhere else in the editor is a step this bar can take back. The token is
    // this bar's alone, so whatever else is listening keeps listening.
    observer_ = history_->addObserver([this] { refresh(); });
    refresh();
}

HistoryBar::~HistoryBar() { history_->removeObserver(observer_); }

void HistoryBar::refresh() {
    const bool canUndo = history_->canUndo();
    const bool canRedo = history_->canRedo();
    undo_->setEnabled(canUndo);
    redo_->setEnabled(canRedo);
    // The tooltip says what would happen, which is the only place the step's name is shown.
    undo_->setTooltip(canUndo ? "Undo " + std::string(history_->undoLabel()) : std::string("Nothing to undo"));
    redo_->setTooltip(canRedo ? "Redo " + std::string(history_->redoLabel()) : std::string("Nothing to redo"));
}

void HistoryBar::describe(SemanticNode& node) const {
    node.role = SemanticRole::Group;
    node.name = "History";
}

} // namespace keel::ui
