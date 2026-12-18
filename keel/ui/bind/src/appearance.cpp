#include <keel/ui/bind/appearance.hpp>

#include <keel/base/file.hpp>
#include <keel/base/path.hpp>
#include <keel/presets/library.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/state/tree.hpp>
#include <keel/ui/widgets/visual_systems.hpp>

#include <algorithm>
#include <filesystem>
#include <mutex>
#include <span>
#include <system_error>

namespace keel::ui {

namespace {

/// The key the choice is kept under in the interface file, which may one day keep other choices.
constexpr std::string_view kKey = "appearance";
/// The key the choice made while the system asks for high contrast is kept under (§15).
constexpr std::string_view kContrastKey = "appearanceHighContrast";

constexpr std::size_t kNone = static_cast<std::size_t>(-1);

/// Where `id` is among `choices`, or kNone; an empty id is never offered.
std::size_t indexOf(const std::vector<Appearance::Choice>& choices, std::string_view id) noexcept {
    const auto found = std::find_if(choices.begin(), choices.end(), [&](const Appearance::Choice& c) { return !id.empty() && c.id == id; });
    return found != choices.end() ? static_cast<std::size_t>(found - choices.begin()) : kNone;
}

/// Every appearance that remembers a file: the open editors of each product, which follow one
/// another's choice. On the UI thread in practice; the lock keeps a test's stray thread honest.
std::mutex gMutex;
std::vector<Appearance*> gRemembering;
thread_local bool gSavingDefault = false;

struct DefaultSaveScope {
    DefaultSaveScope() { gSavingDefault = true; }
    ~DefaultSaveScope() { gSavingDefault = false; }
};

/// The file's contents as a tree, or an empty tree when it is missing, unreadable or not JSON.
state::Tree readTree(const base::NonRealtime& nrt, const std::string& file) {
    base::Result<std::vector<std::byte>> bytes = base::readFile(nrt, file.c_str());
    if (!bytes.ok()) {
        return {};
    }
    base::Result<state::Tree> tree =
        state::json::decode(std::string_view(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()));
    return tree.ok() ? std::move(tree.value()) : state::Tree{};
}

base::Result<state::Tree> readDefaultTree(const base::NonRealtime& nrt, const std::string& file) {
    base::Result<std::vector<std::byte>> bytes = base::readFile(nrt, file.c_str());
    if (!bytes.ok()) {
        if (bytes.error().is(base::BaseError::NotFound)) {
            return state::Tree{};
        }
        return bytes.error();
    }
    return state::json::decode(std::string_view(reinterpret_cast<const char*>(bytes.value().data()), bytes.value().size()));
}

/// The person's default goes through base::writeFileAtomic: a reader finds the old file or the new one,
/// whole. Until 2026-11-27 this file carried its own staged write and rename (Codex's offer a431642e, written
/// before main had writeFileAtomic); the framework's is the one every other preference and preset uses.
base::Status replaceDefaultFile(const base::NonRealtime& nrt, const std::string& file, std::string_view text) {
    const std::filesystem::path destination = base::pathFromUtf8(file);
    std::error_code error;
    if (!destination.parent_path().empty()) {
        std::filesystem::create_directories(destination.parent_path(), error);
        if (error) {
            return base::baseError(base::BaseError::Io, "appearance preference directory could not be created");
        }
    }
    return base::writeFileAtomic(nrt, file.c_str(),
                                 std::span<const std::byte>(reinterpret_cast<const std::byte*>(text.data()), text.size()));
}

} // namespace

Appearance::Appearance(Scene& scene) : scene_(&scene) {}

Appearance::~Appearance() {
    const std::lock_guard<std::mutex> lock(gMutex);
    gRemembering.erase(std::remove(gRemembering.begin(), gRemembering.end(), this), gRemembering.end());
}

void Appearance::offer(std::vector<Choice> choices) {
    const std::string was = current_ < choices_.size() ? choices_[current_].id : std::string();
    choices_ = std::move(choices);
    if (choices_.empty()) {
        current_ = 0;
        return;
    }
    // Following the system's high contrast: the choice kept for those times, or the product's own
    // for them. Otherwise the choice the person kept, then the one on the scene before, then the
    // product's default.
    std::size_t index = 0;
    if (followingHighContrast()) {
        index = keptChoice(true);
    } else if (const std::size_t kept = indexOf(choices_, kept_); kept != kNone) {
        index = kept;
    } else if (const std::size_t before = indexOf(choices_, was); before != kNone) {
        index = before;
    }
    apply(index);
}

bool Appearance::choose(std::size_t index) {
    if (index >= choices_.size()) {
        return false;
    }
    apply(index);
    // Kept in the slot for now: a choice made while the system asks for high contrast is for those
    // times, and leaves the person's other choice as it was.
    const bool contrast = followingHighContrast();
    const std::string id = choices_[index].id;
    (contrast ? keptContrast_ : kept_) = id;
    if (file_.empty() || explicitDefaults_) {
        return true;
    }
    const base::NonRealtime nrt;
    store(nrt, contrast);
    // Every other open editor of the product: what the person chose here, they see there.
    std::vector<Appearance*> peers;
    {
        const std::lock_guard<std::mutex> lock(gMutex);
        for (Appearance* other : gRemembering) {
            if (other != this && other->file_ == file_) {
                peers.push_back(other);
            }
        }
    }
    for (Appearance* other : peers) {
        other->take(contrast, id);
    }
    return true;
}

bool Appearance::choose(std::string_view id) {
    const auto found = std::find_if(choices_.begin(), choices_.end(), [&](const Choice& c) { return c.id == id; });
    return found != choices_.end() && choose(static_cast<std::size_t>(found - choices_.begin()));
}

void Appearance::setExplicitDefaults(bool enabled) noexcept { explicitDefaults_ = enabled; }

bool Appearance::explicitDefaults() const noexcept { return explicitDefaults_; }

base::Status Appearance::saveCurrentAsDefault(const base::NonRealtime& nrt) {
    if (gSavingDefault) {
        return base::baseError(base::BaseError::Busy, "appearance default save is already in progress");
    }
    const DefaultSaveScope saving;
    if (current_ >= choices_.size() || choices_[current_].id.empty()) {
        return base::baseError(base::BaseError::InvalidArgument, "no offered appearance is selected");
    }
    if (file_.empty()) {
        return base::baseError(base::BaseError::NotPrepared, "appearance preferences have no file");
    }
    const std::string id = choices_[current_].id;
    const bool contrast = followingHighContrast();
    std::vector<Appearance*> peers;
    {
        const std::lock_guard<std::mutex> lock(gMutex);
        base::Result<state::Tree> read = readDefaultTree(nrt, file_);
        if (!read.ok()) {
            return read.error();
        }
        state::Tree tree = std::move(read.value());
        tree.set(contrast ? kContrastKey : kKey, id);
        const std::string text = state::json::encode(tree, true);
        KEEL_TRY(replaceDefaultFile(nrt, file_, text));
        (contrast ? keptContrast_ : kept_) = id;
        for (Appearance* other : gRemembering) {
            if (other != this && other->file_ == file_) {
                peers.push_back(other);
            }
        }
    }
    for (Appearance* other : peers) {
        other->take(contrast, id);
    }
    return base::Status::success();
}

void Appearance::remember(const base::NonRealtime& nrt, std::string file) {
    {
        const std::lock_guard<std::mutex> lock(gMutex);
        if (std::find(gRemembering.begin(), gRemembering.end(), this) == gRemembering.end()) {
            gRemembering.push_back(this);
        }
    }
    file_ = std::move(file);
    if (file_.empty()) {
        return;
    }
    const state::Tree tree = readTree(nrt, file_);
    kept_ = tree.get<std::string>(kKey, std::string());
    keptContrast_ = tree.get<std::string>(kContrastKey, std::string());
    // The one kept for now, if it is offered.
    if (const std::size_t index = indexOf(choices_, followingHighContrast() ? keptContrast_ : kept_); index != kNone) {
        apply(index);
    }
}

void Appearance::followSystem(const SystemPreferences& preferences) {
    if (preferences.highContrast == asked_) {
        return;
    }
    const bool was = followingHighContrast();
    asked_ = preferences.highContrast;
    const bool now = followingHighContrast();
    if (now == was || choices_.empty()) {
        return;
    }
    // Into the choice kept for these times, or out of it to the person's other one.
    if (const std::size_t index = keptChoice(now); index != current_) {
        apply(index);
    }
}

bool Appearance::followingHighContrast() const noexcept {
    return asked_ && std::any_of(choices_.begin(), choices_.end(), [](const Choice& c) { return c.highContrast; });
}

std::size_t Appearance::keptChoice(bool contrast) const noexcept {
    if (const std::size_t kept = indexOf(choices_, contrast ? keptContrast_ : kept_); kept != kNone) {
        return kept;
    }
    if (contrast) {
        const auto marked = std::find_if(choices_.begin(), choices_.end(), [](const Choice& c) { return c.highContrast; });
        if (marked != choices_.end()) {
            return static_cast<std::size_t>(marked - choices_.begin());
        }
    }
    return 0;
}

void Appearance::take(bool contrast, const std::string& id) {
    (contrast ? keptContrast_ : kept_) = id;
    if (followingHighContrast() == contrast) {
        if (const std::size_t index = indexOf(choices_, id); index != kNone) {
            apply(index);
        }
    }
}

void Appearance::apply(std::size_t index) {
    current_ = index;
    scene_->setTheme(choices_[index].theme);
    // Copied first: an observer may add or remove observers.
    const std::vector<std::pair<Observer, std::function<void()>>> observers = observers_;
    for (const auto& [token, callback] : observers) {
        static_cast<void>(token);
        callback();
    }
}

void Appearance::walk(Size size, const std::function<void(const Choice&)>& visit) {
    if (choices_.empty()) {
        return;
    }
    const std::size_t was = current_;
    const Size before = scene_->size();
    scene_->setSize(size);
    // apply() alone: the walk is not a person's choice, so nothing is kept and no other editor hears.
    for (std::size_t i = 0; i < choices_.size(); ++i) {
        apply(i);
        scene_->layoutIfNeeded();
        visit(choices_[i]);
    }
    apply(was);
    scene_->setSize(before);
    scene_->layoutIfNeeded();
}

void Appearance::store(const base::NonRealtime& nrt, bool contrast) const {
    // Whatever else the file keeps stays as it was; only this choice is written.
    state::Tree tree = readTree(nrt, file_);
    tree.set(contrast ? kContrastKey : kKey, contrast ? keptContrast_ : kept_);
    const std::string text = state::json::encode(tree, true);
    const std::filesystem::path path = base::pathFromUtf8(file_);
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    // A file that cannot be written leaves the choice for this session: the person still sees it.
    static_cast<void>(base::writeFile(nrt, file_.c_str(), std::span<const std::byte>(reinterpret_cast<const std::byte*>(text.data()), text.size())));
}

Appearance::Observer Appearance::addObserver(std::function<void()> callback) {
    const Observer token = nextObserver_++;
    observers_.emplace_back(token, std::move(callback));
    return token;
}

void Appearance::removeObserver(Observer token) noexcept {
    observers_.erase(std::remove_if(observers_.begin(), observers_.end(), [token](const auto& o) { return o.first == token; }), observers_.end());
}

std::string interfacePreferencesFileFor(std::string_view vendor, std::string_view product) {
    const std::string presetsFolder = presets::defaultUserDirectory(vendor, product);
    if (presetsFolder.empty()) {
        return {};
    }
    return base::utf8FromPath(base::pathFromUtf8(presetsFolder).parent_path() / "Interface.json");
}

std::vector<Appearance::Choice> visualSystemChoices(Appearance::Choice own) {
    std::vector<Appearance::Choice> choices;
    choices.reserve(static_cast<std::size_t>(visual::System::Count) + 1);
    own.highContrast = false;
    Appearance::Choice contrast{"high-contrast", "High contrast", visual::highContrast(own.theme), true};
    for (int i = 0; i < static_cast<int>(visual::System::Count); ++i) {
        const auto system = static_cast<visual::System>(i);
        if (system == visual::System::Classic) {
            continue; // the product's own look stands in its place
        }
        Appearance::Choice choice{std::string(visual::systemId(system)), std::string(visual::systemName(system)),
                                  visual::systemTheme(system), false};
        // Only the product's own tokens. Keel's are the system's even where it leaves them to a fallback:
        // a product's near-black well filled into Art Brut put dark words on dark fields (Beef Up Down Low,
        // 2026-10-13).
        choice.theme.fillFrom(own.theme, [](ThemeKey key) noexcept { return !visual::isKeelToken(key); });
        choices.push_back(std::move(choice));
    }
    choices.insert(choices.begin(), std::move(own));
    choices.push_back(std::move(contrast));
    return choices;
}

AppearancePicker::AppearancePicker(Appearance& appearance, std::string_view title) : appearance_(&appearance) {
    dropdown_ = &emplace<Dropdown>();
    // Without a title shown - in a crowded header, say - it still says what it is.
    if (title.empty()) {
        dropdown_->setAccessibleName("Appearance");
    } else {
        dropdown_->setTitle(title);
    }
    dropdown_->setOnChange([this](std::size_t index) { static_cast<void>(appearance_->choose(index)); });
    // A choice made anywhere - this picker, a menu, another editor of the product - shows here.
    observer_ = appearance_->addObserver([this] { refresh(); });
    refresh();
}

AppearancePicker::~AppearancePicker() { appearance_->removeObserver(observer_); }

void AppearancePicker::refresh() {
    std::vector<std::string> names;
    names.reserve(appearance_->choices().size());
    for (const Appearance::Choice& choice : appearance_->choices()) {
        names.push_back(choice.name);
    }
    dropdown_->setOptions(std::move(names));
    dropdown_->setSelected(appearance_->current());
    setVisible(appearance_->choices().size() >= 2);
}

} // namespace keel::ui
