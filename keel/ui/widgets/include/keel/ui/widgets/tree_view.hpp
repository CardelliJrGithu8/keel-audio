#pragma once

#include <keel/ui/widgets/list_view.hpp>

#include <cstdint>
#include <functional>
#include <span>
#include <optional>
#include <string>
#include <vector>

// A tree of rows (docs/UI_DESIGN.md §11): a modulation routing by source, a sample library by
// folder, a preset library by category. The shape is data the view owns and flattens into the rows
// a ListView already knows how to paint, scroll, select and hand to an assistive technology, so a
// tree is a list that knows which rows are inside which. Threads: Control.

namespace keel::ui {

/// One node. `children` may be filled when the node is opened rather than up front, which is what
/// makes a tree over something expensive - a folder, a database - affordable.
struct TreeNode {
    std::string text;
    std::string detail;
    std::vector<TreeNode> children;
    bool expanded = false;
    /// A node that says it has children before it has them: the disclosure appears, and opening it
    /// asks onExpand for them. Nodes with children already are expandable whatever this says.
    bool expandsLazily = false;
    /// The product's own handle on this node, carried through selection and expansion untouched.
    std::uint64_t tag = 0;
};

/// The path from the roots to a node: the index at each level.
using TreePath = std::vector<std::uint32_t>;

class TreeView final : public Element {
public:
    TreeView();

    /// Replaces the whole tree. The selection survives when its path still names a visible node.
    void setNodes(std::vector<TreeNode> nodes);
    [[nodiscard]] std::span<const TreeNode> nodes() const noexcept { return nodes_; }
    /// The node at a path, or null when the path names nothing.
    [[nodiscard]] const TreeNode* at(const TreePath& path) const noexcept;
    [[nodiscard]] TreeNode* at(const TreePath& path) noexcept;

    /// Opens or closes a node. Opening one whose children are not there yet asks onExpand first,
    /// so a product can fill it in and the view rebuilds around what came back.
    void setExpanded(const TreePath& path, bool expanded);
    /// Opens every node down to `path`, so a selection deep in a closed tree can be shown.
    void reveal(const TreePath& path);

    [[nodiscard]] const TreePath& selected() const noexcept { return selectedPath_; }
    [[nodiscard]] bool hasSelection() const noexcept { return !selectedPath_.empty(); }
    void setSelected(const TreePath& path);
    /// Called when the person changes the selection, never when the product does.
    void setOnSelect(std::function<void(const TreePath&)> callback) { onSelect_ = std::move(callback); }
    void setOnActivate(std::function<void(const TreePath&)> callback) { onActivate_ = std::move(callback); }
    /// Called before a node with no children of its own is opened; fill it and return true, or
    /// return false to leave it closed. A node that already has children never asks.
    void setOnExpand(std::function<bool(const TreePath&, TreeNode&)> callback) { onExpand_ = std::move(callback); }

    /// The list underneath, for a product that wants its metrics or its scroll position.
    [[nodiscard]] ListView& list() noexcept { return *list_; }

    Size measure(const BoxConstraints& constraints) override;
    void describe(SemanticNode& node) const override;
    [[nodiscard]] std::string_view typeName() const noexcept override { return "TreeView"; }

private:
    /// One visible row: which node it is and how deep.
    struct Flat {
        TreePath path;
    };
    void rebuild();
    void flatten(const std::vector<TreeNode>& nodes, TreePath& prefix, std::uint16_t depth, std::vector<ListRow>& out);
    void rowSelected(std::optional<std::size_t> row);
    [[nodiscard]] std::optional<std::size_t> rowOf(const TreePath& path) const noexcept;

    std::vector<TreeNode> nodes_;
    std::vector<Flat> flat_;
    ListView* list_;
    TreePath selectedPath_;
    std::function<void(const TreePath&)> onSelect_;
    std::function<void(const TreePath&)> onActivate_;
    std::function<bool(const TreePath&, TreeNode&)> onExpand_;
    bool reflecting_ = false;
};

} // namespace keel::ui
