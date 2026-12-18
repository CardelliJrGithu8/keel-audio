#include <keel/state/diagnostics.hpp>

#include <string>

namespace keel::state {

const char* toString(DiagnosticKind kind) noexcept
{
    switch (kind) {
        case DiagnosticKind::UnknownKey: return "unknown-key";
        case DiagnosticKind::MissingKey: return "missing-key";
        case DiagnosticKind::TypeMismatch: return "type-mismatch";
        case DiagnosticKind::OutOfRange: return "out-of-range";
        case DiagnosticKind::Note: return "note";
    }
    return "unknown";
}

std::string joinPath(std::string_view base, std::string_view key)
{
    if (base.empty()) {
        return std::string(key);
    }
    std::string joined;
    joined.reserve(base.size() + key.size() + 1);
    joined.append(base);
    joined.push_back('/');
    joined.append(key);
    return joined;
}

const Tree& emptyTree() noexcept
{
    static const Tree tree;
    return tree;
}

// --- Diagnostics -------------------------------------------------------------------------

void Diagnostics::report(DiagnosticKind kind, std::string_view path, std::string_view detail)
{
    if (entries_.size() >= kMaxEntries) {
        truncated_ = true;
        return;
    }
    entries_.push_back(Diagnostic{kind, std::string(path), std::string(detail)});
}

void Diagnostics::unknownKey(std::string_view path)
{
    report(DiagnosticKind::UnknownKey, path, "key is not known to this build and was ignored");
}

void Diagnostics::missingKey(std::string_view path)
{
    report(DiagnosticKind::MissingKey, path, "key is absent; the default was used");
}

void Diagnostics::typeMismatch(std::string_view path, ValueType expected, ValueType actual)
{
    std::string detail = "expected ";
    detail += toString(expected);
    detail += ", found ";
    detail += toString(actual);
    report(DiagnosticKind::TypeMismatch, path, detail);
}

void Diagnostics::outOfRange(std::string_view path, std::string_view detail)
{
    report(DiagnosticKind::OutOfRange, path, detail);
}

std::size_t Diagnostics::count(DiagnosticKind kind) const noexcept
{
    std::size_t total = 0;
    for (const Diagnostic& entry : entries_) {
        if (entry.kind == kind) {
            ++total;
        }
    }
    return total;
}

bool Diagnostics::contains(DiagnosticKind kind, std::string_view path) const noexcept
{
    for (const Diagnostic& entry : entries_) {
        if (entry.kind == kind && entry.path == path) {
            return true;
        }
    }
    return false;
}

void Diagnostics::clear() noexcept
{
    entries_.clear();
    truncated_ = false;
}

// --- Reader ------------------------------------------------------------------------------

Reader::Reader(const Tree& tree, Diagnostics& diagnostics, std::string_view path)
    : tree_(&tree), diagnostics_(&diagnostics), path_(path), visited_(tree.size(), false)
{
}

void Reader::markVisited(std::string_view key)
{
    const std::size_t count = tree_->size() < visited_.size() ? tree_->size() : visited_.size();
    for (std::size_t i = 0; i < count; ++i) {
        if (tree_->keyAt(i) == key) {
            visited_[i] = true;
            return;
        }
    }
}

const Value* Reader::lookup(std::string_view key, bool required, ValueType expected)
{
    markVisited(key);
    const Value* value = tree_->find(key);
    if (value == nullptr) {
        if (required) {
            diagnostics_->missingKey(joinPath(path_, key));
        }
        return nullptr;
    }
    if (value->type() != expected) {
        diagnostics_->typeMismatch(joinPath(path_, key), expected, value->type());
        return nullptr;
    }
    return value;
}

Reader Reader::child(std::string_view key, bool required)
{
    markVisited(key);
    std::string childPath = joinPath(path_, key);
    const Value* value = tree_->find(key);
    if (value == nullptr) {
        if (required) {
            diagnostics_->missingKey(childPath);
        }
        return Reader(emptyTree(), *diagnostics_, childPath);
    }
    const Tree* childTree = value->asTree();
    if (childTree == nullptr) {
        diagnostics_->typeMismatch(childPath, ValueType::Tree, value->type());
        return Reader(emptyTree(), *diagnostics_, childPath);
    }
    return Reader(*childTree, *diagnostics_, childPath);
}

Reader Reader::child(std::string_view key)
{
    return child(key, true);
}

Reader Reader::optionalChild(std::string_view key)
{
    return child(key, false);
}

void Reader::reportUnknownKeys() const
{
    const std::size_t count = tree_->size() < visited_.size() ? tree_->size() : visited_.size();
    for (std::size_t i = 0; i < count; ++i) {
        if (!visited_[i]) {
            diagnostics_->unknownKey(joinPath(path_, tree_->keyAt(i)));
        }
    }
}

}  // namespace keel::state
