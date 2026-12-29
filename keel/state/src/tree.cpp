#include <keel/state/tree.hpp>

#include <keel/base/assert.hpp>

#include <algorithm>
#include <utility>

namespace keel::state {

namespace {

/// Index of an alternative in Value::Storage. Kept in lock-step with ValueType so that
/// `static_cast<ValueType>(storage_.index())` is exact.
static_assert(static_cast<std::size_t>(ValueType::Null) == 0);
static_assert(static_cast<std::size_t>(ValueType::Tree) + 1 == kValueTypeCount);

}  // namespace

const char* toString(ValueType type) noexcept
{
    switch (type) {
        case ValueType::Null: return "null";
        case ValueType::Bool: return "bool";
        case ValueType::Int: return "int";
        case ValueType::Double: return "double";
        case ValueType::String: return "string";
        case ValueType::Blob: return "blob";
        case ValueType::Array: return "array";
        case ValueType::Tree: return "tree";
    }
    return "unknown";
}

// --- Value -------------------------------------------------------------------------------

Value::Value() noexcept : storage_() {}

Value::~Value() = default;

Value::Value(const Value& other)
    : storage_(std::visit(
          [](const auto& held) -> Storage {
              using Held = std::decay_t<decltype(held)>;
              if constexpr (std::is_same_v<Held, std::unique_ptr<Array>>) {
                  return Storage(std::in_place_type<std::unique_ptr<Array>>,
                                 held ? std::make_unique<Array>(*held) : nullptr);
              } else if constexpr (std::is_same_v<Held, std::unique_ptr<Tree>>) {
                  return Storage(std::in_place_type<std::unique_ptr<Tree>>,
                                 held ? std::make_unique<Tree>(*held) : nullptr);
              } else {
                  return Storage(std::in_place_type<Held>, held);
              }
          },
          other.storage_))
{
}

Value::Value(Value&& other) noexcept : storage_(std::move(other.storage_))
{
    other.storage_.emplace<std::monostate>();
}

Value& Value::operator=(const Value& other)
{
    if (this != &other) {
        Value copy(other);
        storage_ = std::move(copy.storage_);
    }
    return *this;
}

Value& Value::operator=(Value&& other) noexcept
{
    if (this != &other) {
        storage_ = std::move(other.storage_);
        other.storage_.emplace<std::monostate>();
    }
    return *this;
}

Value::Value(bool value) noexcept : storage_(std::in_place_type<bool>, value) {}

Value::Value(std::string value) : storage_(std::in_place_type<std::string>, std::move(value)) {}

Value::Value(std::string_view value) : storage_(std::in_place_type<std::string>, value) {}

Value::Value(const char* value)
    : storage_(std::in_place_type<std::string>, value != nullptr ? std::string(value) : std::string())
{
}

Value::Value(Blob value) : storage_(std::in_place_type<Blob>, std::move(value)) {}

Value::Value(Array value)
    : storage_(std::in_place_type<std::unique_ptr<Array>>, std::make_unique<Array>(std::move(value)))
{
}

Value::Value(Tree value)
    : storage_(std::in_place_type<std::unique_ptr<Tree>>, std::make_unique<Tree>(std::move(value)))
{
}

ValueType Value::type() const noexcept
{
    return static_cast<ValueType>(static_cast<std::uint8_t>(storage_.index()));
}

bool Value::isNull() const noexcept
{
    return storage_.index() == 0;
}

const bool* Value::asBool() const noexcept
{
    return std::get_if<bool>(&storage_);
}

const std::int64_t* Value::asInt() const noexcept
{
    return std::get_if<std::int64_t>(&storage_);
}

const double* Value::asDouble() const noexcept
{
    return std::get_if<double>(&storage_);
}

const std::string* Value::asString() const noexcept
{
    return std::get_if<std::string>(&storage_);
}

const Blob* Value::asBlob() const noexcept
{
    return std::get_if<Blob>(&storage_);
}

const Array* Value::asArray() const noexcept
{
    const auto* held = std::get_if<std::unique_ptr<Array>>(&storage_);
    return held != nullptr ? held->get() : nullptr;
}

const Tree* Value::asTree() const noexcept
{
    const auto* held = std::get_if<std::unique_ptr<Tree>>(&storage_);
    return held != nullptr ? held->get() : nullptr;
}

Array* Value::asArray() noexcept
{
    auto* held = std::get_if<std::unique_ptr<Array>>(&storage_);
    return held != nullptr ? held->get() : nullptr;
}

Tree* Value::asTree() noexcept
{
    auto* held = std::get_if<std::unique_ptr<Tree>>(&storage_);
    return held != nullptr ? held->get() : nullptr;
}

bool Value::operator==(const Value& other) const
{
    if (storage_.index() != other.storage_.index()) {
        return false;
    }
    switch (type()) {
        case ValueType::Null: return true;
        case ValueType::Bool: return *asBool() == *other.asBool();
        case ValueType::Int: return *asInt() == *other.asInt();
        // Bitwise-identical doubles compare equal; NaN != NaN as IEEE-754 says, so a tree
        // holding a NaN is never equal to itself. Codec round-trip tests compare the bits.
        case ValueType::Double: return *asDouble() == *other.asDouble();
        case ValueType::String: return *asString() == *other.asString();
        case ValueType::Blob: return *asBlob() == *other.asBlob();
        case ValueType::Array: {
            const Array* left = asArray();
            const Array* right = other.asArray();
            if (left == nullptr || right == nullptr) {
                return left == right;
            }
            return *left == *right;
        }
        case ValueType::Tree: {
            const Tree* left = asTree();
            const Tree* right = other.asTree();
            if (left == nullptr || right == nullptr) {
                return left == right;
            }
            return *left == *right;
        }
    }
    return false;
}

// --- Tree --------------------------------------------------------------------------------

Value* Tree::findMutable(std::string_view key) noexcept
{
    for (Entry& entry : entries_) {
        if (entry.key == key) {
            return &entry.value;
        }
    }
    return nullptr;
}

const Value* Tree::find(std::string_view key) const noexcept
{
    for (const Entry& entry : entries_) {
        if (entry.key == key) {
            return &entry.value;
        }
    }
    return nullptr;
}

Value* Tree::find(std::string_view key) noexcept
{
    return findMutable(key);
}

void Tree::setValue(std::string_view key, Value value)
{
    if (key.empty()) {
        return;
    }
    if (Value* existing = findMutable(key)) {
        *existing = std::move(value);
        return;
    }
    entries_.push_back(Entry{std::string(key), std::move(value)});
}

bool Tree::has(std::string_view key) const noexcept
{
    return find(key) != nullptr;
}

void Tree::erase(std::string_view key)
{
    const auto position = std::find_if(entries_.begin(), entries_.end(),
                                       [key](const Entry& entry) { return entry.key == key; });
    if (position != entries_.end()) {
        entries_.erase(position);
    }
}

Tree& Tree::child(std::string_view key)
{
    Value* existing = findMutable(key);
    if (existing == nullptr) {
        setValue(key, Value(Tree{}));
        existing = findMutable(key);
        KEEL_ASSERT(existing != nullptr);
    }
    if (existing->asTree() == nullptr) {
        *existing = Value(Tree{});
    }
    Tree* tree = existing->asTree();
    KEEL_ASSERT(tree != nullptr);
    return *tree;
}

Array& Tree::array(std::string_view key)
{
    Value* existing = findMutable(key);
    if (existing == nullptr) {
        setValue(key, Value(Array{}));
        existing = findMutable(key);
        KEEL_ASSERT(existing != nullptr);
    }
    if (existing->asArray() == nullptr) {
        *existing = Value(Array{});
    }
    Array* stored = existing->asArray();
    KEEL_ASSERT(stored != nullptr);
    return *stored;
}

const Tree* Tree::findChild(std::string_view key) const noexcept
{
    const Value* value = find(key);
    return value != nullptr ? value->asTree() : nullptr;
}

Tree* Tree::findChild(std::string_view key) noexcept
{
    Value* value = findMutable(key);
    return value != nullptr ? value->asTree() : nullptr;
}

const Array* Tree::findArray(std::string_view key) const noexcept
{
    const Value* value = find(key);
    return value != nullptr ? value->asArray() : nullptr;
}

Array* Tree::findArray(std::string_view key) noexcept
{
    Value* value = findMutable(key);
    return value != nullptr ? value->asArray() : nullptr;
}

void Tree::forEach(keel::base::FunctionRef<void(std::string_view, const Value&)> visitor) const
{
    for (const Entry& entry : entries_) {
        visitor(std::string_view(entry.key), entry.value);
    }
}

std::string_view Tree::keyAt(std::size_t index) const noexcept
{
    KEEL_ASSERT(index < entries_.size());
    return std::string_view(entries_[index].key);
}

const Value& Tree::valueAt(std::size_t index) const noexcept
{
    KEEL_ASSERT(index < entries_.size());
    return entries_[index].value;
}

namespace {

/// Depth of a value seen as a container, bounded by `limit`. `level` is the depth of the
/// value itself.
std::size_t depthOfValue(const Value& value, std::size_t level, std::size_t limit) noexcept;

std::size_t depthOfTree(const Tree& tree, std::size_t level, std::size_t limit) noexcept
{
    std::size_t deepest = level;
    if (level >= limit) {
        return limit;
    }
    for (std::size_t i = 0; i < tree.size(); ++i) {
        const std::size_t here = depthOfValue(tree.valueAt(i), level + 1, limit);
        if (here > deepest) {
            deepest = here;
        }
        if (deepest >= limit) {
            return limit;
        }
    }
    return deepest;
}

std::size_t depthOfValue(const Value& value, std::size_t level, std::size_t limit) noexcept
{
    if (const Tree* child = value.asTree()) {
        return depthOfTree(*child, level, limit);
    }
    if (const Array* elements = value.asArray()) {
        std::size_t deepest = level;
        if (level >= limit) {
            return limit;
        }
        for (const Value& element : *elements) {
            const std::size_t here = depthOfValue(element, level + 1, limit);
            if (here > deepest) {
                deepest = here;
            }
            if (deepest >= limit) {
                return limit;
            }
        }
        return deepest;
    }
    return level - 1;  // a scalar adds no nesting level of its own
}

}  // namespace

std::size_t treeDepth(const Tree& tree, std::size_t limit) noexcept
{
    if (limit == 0) {
        return 0;
    }
    return depthOfTree(tree, 1, limit);
}

bool Tree::operator==(const Tree& other) const
{
    if (entries_.size() != other.entries_.size()) {
        return false;
    }
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].key != other.entries_[i].key || !(entries_[i].value == other.entries_[i].value)) {
            return false;
        }
    }
    return true;
}

}  // namespace keel::state
