#include <keel/ui/widgets/sheet.hpp>

namespace keel::ui {

Sheet::Sheet() {
    setScrim(true);
    content().setId("sheet");
    setContentSize({520.0f, 360.0f});
}

void Sheet::describe(SemanticNode& node) const {
    node.role = SemanticRole::Group;
    node.name = "Sheet";
}

} // namespace keel::ui
