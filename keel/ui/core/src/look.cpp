#include <keel/ui/core/look.hpp>

#include <algorithm>
#include <array>
#include <atomic>

namespace keel::ui {

namespace {

/// A built-in look's slot: the name is published last, so a reader that sees it sees the look.
struct Builtin {
    std::atomic<ThemeKey> name{0};
    std::atomic<const Look*> look{nullptr};
};

/// Keel ships two built-in looks, the parametric look and the scenery; eight leave room for more
/// without a growing table.
constexpr std::size_t kMaxBuiltins = 8;
std::array<Builtin, kMaxBuiltins> gBuiltins;
std::atomic<std::size_t> gBuiltinCount{0};

} // namespace

void look::registerBuiltin(ThemeKey name, const Look* look) noexcept {
    if (name == 0) {
        return;
    }
    for (Builtin& b : gBuiltins) {
        if (b.name.load(std::memory_order_acquire) == name) {
            b.look.store(look, std::memory_order_release);
            return;
        }
    }
    const std::size_t slot = gBuiltinCount.fetch_add(1, std::memory_order_relaxed);
    if (slot >= gBuiltins.size()) {
        return; // full: Keel does not ship this many
    }
    gBuiltins[slot].look.store(look, std::memory_order_relaxed);
    gBuiltins[slot].name.store(name, std::memory_order_release);
}

const Look* look::builtin(ThemeKey name) noexcept {
    if (name == 0) {
        return nullptr;
    }
    for (const Builtin& b : gBuiltins) {
        if (b.name.load(std::memory_order_acquire) == name) {
            return b.look.load(std::memory_order_acquire);
        }
    }
    return nullptr;
}

const Look* look::resolve(const Theme& theme, const LookLibrary& library, LookPart part) noexcept {
    const auto find = [&](ThemeKey name) -> const Look* {
        if (name == 0) {
            return nullptr;
        }
        const Look* found = library.find(name);
        if (found == nullptr) {
            found = builtin(name);
        }
        return found != nullptr && found->paints(part) ? found : nullptr;
    };
    if (const Look* family = find(theme.nameKey(tokenFor(part)))) {
        return family;
    }
    // A ground is painted only by the look named for it: a look on "look.all" may predate grounds.
    return part == LookPart::Ground ? nullptr : find(theme.nameKey(kAll));
}

void LookLibrary::add(std::string_view name, std::shared_ptr<const Look> look) {
    const ThemeKey key = themeKey(name);
    const auto it = std::find_if(looks_.begin(), looks_.end(), [key](const Named& n) { return n.key == key; });
    if (look == nullptr) {
        if (it != looks_.end()) {
            looks_.erase(it);
        }
        return;
    }
    if (it != looks_.end()) {
        it->look = std::move(look);
        return;
    }
    looks_.push_back(Named{key, std::string(name), std::move(look)});
}

const Look* LookLibrary::find(ThemeKey name) const noexcept {
    for (const Named& n : looks_) {
        if (n.key == name) {
            return n.look.get();
        }
    }
    return nullptr;
}

} // namespace keel::ui
