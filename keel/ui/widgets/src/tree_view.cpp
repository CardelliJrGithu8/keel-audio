#include <keel/ui/widgets/tree_view.hpp>

#include <utility>

namespace keel::ui {

TreeView::TreeView() {
    LayoutStyle s;
    s.direction = FlexDirection::Column;
    s.alignItems = Align::Stretch;
    setLayout(s);
    list_ = &emplace<ListView>();
    list_->layoutStyle().grow = 1.0f;
    list_->setOnSelect([this](std::optional<std::size_t> row) { rowSelected(row); });
    list_->setOnActivate([this](std::size_t row) {
        if (onActivate_ && row < flat_.size()) {
            // A copy: the product's callback may rebuild the rows, and its argument must stay good for the
            // whole call (the review of 2026-11-12, widgets F6).
            const TreePath path = flat_[row].path;
            onActivate_(path);
        }
    });
    list_->setOnToggle([this](std::size_t row, bool expanded) {
        if (row < flat_.size()) {
            const TreePath path = flat_[row].path;
            setExpanded(path, expanded);
        }
    });
}

const TreeNode* TreeView::at(const TreePath& path) const noexcept {
    return const_cast<TreeView*>(this)->at(path);
}

TreeNode* TreeView::at(const TreePath& path) noexcept {
    if (path.empty()) {
        return nullptr;
    }
    std::vector<TreeNode>* level = &nodes_;
    TreeNode* node = nullptr;
    for (const std::uint32_t index : path) {
        if (index >= level->size()) {
            return nullptr;
        }
        node = &(*level)[index];
        level = &node->children;
    }
    return node;
}

void TreeView::setNodes(std::vector<TreeNode> nodes) {
    nodes_ = std::move(nodes);
    // A selection whose node has gone is dropped rather than moved to whatever took its place: the
    // person chose a thing, not a position.
    if (at(selectedPath_) == nullptr) {
        selectedPath_.clear();
    }
    rebuild();
}

void TreeView::setExpanded(const TreePath& path, bool expanded) {
    TreeNode* node = at(path);
    if (node == nullptr) {
        return;
    }
    if (expanded && node->children.empty()) {
        // Nothing to open yet: ask, and leave it closed if the answer is no. A product filling the
        // node here is the whole point of a lazy tree. The product is given a path of its own, and the node
        // is looked up again afterwards: a callback that replaced the tree left the old node behind.
        const TreePath own = path;
        if (!node->expandsLazily || !onExpand_ || !onExpand_(own, *node)) {
            return;
        }
        node = at(own);
        if (node == nullptr) {
            return;
        }
    }
    node->expanded = expanded;
    rebuild();
}

void TreeView::reveal(const TreePath& path) {
    if (at(path) == nullptr) {
        return;
    }
    // Every ancestor, outermost first, so a lazily filled branch is there before the next step
    // looks for it.
    TreePath walk;
    for (std::size_t i = 0; i + 1 < path.size(); ++i) {
        walk.push_back(path[i]);
        setExpanded(walk, true);
    }
    if (const std::optional<std::size_t> row = rowOf(path); row.has_value()) {
        list_->scrollIntoView(*row);
    }
}

void TreeView::setSelected(const TreePath& path) {
    if (at(path) == nullptr) {
        selectedPath_.clear();
        reflecting_ = true;
        list_->setSelected(std::nullopt);
        reflecting_ = false;
        return;
    }
    selectedPath_ = path;
    reveal(path);
    reflecting_ = true;
    list_->setSelected(rowOf(path));
    reflecting_ = false;
}

void TreeView::rowSelected(std::optional<std::size_t> row) {
    if (reflecting_) {
        return;
    }
    selectedPath_ = row.has_value() && *row < flat_.size() ? flat_[*row].path : TreePath{};
    if (onSelect_) {
        onSelect_(selectedPath_);
    }
}

std::optional<std::size_t> TreeView::rowOf(const TreePath& path) const noexcept {
    for (std::size_t i = 0; i < flat_.size(); ++i) {
        if (flat_[i].path == path) {
            return i;
        }
    }
    return std::nullopt;
}

void TreeView::flatten(const std::vector<TreeNode>& nodes, TreePath& prefix, std::uint16_t depth,
                       std::vector<ListRow>& out) {
    for (std::uint32_t i = 0; i < nodes.size(); ++i) {
        const TreeNode& node = nodes[i];
        prefix.push_back(i);
        ListRow row;
        row.text = node.text;
        row.detail = node.detail;
        row.depth = depth;
        row.expandable = !node.children.empty() || node.expandsLazily;
        row.expanded = node.expanded && !node.children.empty();
        out.push_back(std::move(row));
        flat_.push_back(Flat{prefix});
        if (node.expanded && !node.children.empty()) {
            flatten(node.children, prefix, static_cast<std::uint16_t>(depth + 1), out);
        }
        prefix.pop_back();
    }
}

void TreeView::rebuild() {
    flat_.clear();
    std::vector<ListRow> rows;
    TreePath prefix;
    flatten(nodes_, prefix, 0, rows);
    reflecting_ = true;
    list_->setRows(std::move(rows));
    list_->setSelected(rowOf(selectedPath_));
    reflecting_ = false;
}

Size TreeView::measure(const BoxConstraints& constraints) { return Element::measure(constraints); }

void TreeView::describe(SemanticNode& node) const {
    // The list underneath carries the rows as items, so the tree itself is the group around them
    // rather than a second place a reader would have to look.
    node.role = SemanticRole::Group;
}

} // namespace keel::ui
