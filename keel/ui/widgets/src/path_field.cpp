#include <keel/ui/widgets/path_field.hpp>

#include <keel/ui/core/layout.hpp>
#include <keel/ui/core/scene.hpp>

#include "widget_paint.hpp"

#include <algorithm>
#include <cctype>

namespace keel::ui {

namespace {

constexpr float kInsetX = 8.0f;
constexpr float kGap = 6.0f;
constexpr char kEllipsis[] = "\xe2\x80\xa6"; // U+2026

[[nodiscard]] bool continuation(char c) noexcept { return (static_cast<unsigned char>(c) & 0xC0u) == 0x80u; }

/// Everything before the last separator, or empty when the path names no directory.
[[nodiscard]] std::string directoryOf(std::string_view path) {
    const std::size_t cut = path.find_last_of("/\\");
    if (cut == std::string_view::npos) {
        return {};
    }
    // Keep the separator of a root ("C:\", "/") so the platform still reads it as a directory.
    const std::size_t end = cut == 0 || (cut == 2 && path[1] == ':') ? cut + 1 : cut;
    return std::string(path.substr(0, end));
}

/// The extension without its dot, lower-cased; empty when the name has none.
[[nodiscard]] std::string extensionOf(std::string_view path) {
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string_view::npos) {
        return {};
    }
    const std::size_t slash = path.find_last_of("/\\");
    if (slash != std::string_view::npos && dot < slash) {
        return {}; // the dot belongs to a directory, not to the name
    }
    std::string out(path.substr(dot + 1));
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

} // namespace

PathField::PathField(std::string path) : path_(std::move(path)) {
    setCursor(Cursor::Arrow);
    browse_ = &emplace<Button>("Browse");
    browse_->setOnClick([this] { browse(); });
    invalidateShape();
}

// ---- state -------------------------------------------------------------------------------------

void PathField::setPath(std::string_view path) {
    if (path == path_) {
        return;
    }
    path_ = path;
    invalidateShape();
    setTooltip(path_);
    requestPaint();
}

void PathField::setPlaceholder(std::string_view text) {
    placeholder_ = text;
    invalidateShape();
    requestPaint();
}

void PathField::setButtonText(std::string_view text) { browse_->setText(text); }

void PathField::setFilters(std::vector<FileFilter> filters) { filters_ = std::move(filters); }

void PathField::setDialogTitle(std::string_view title) { dialogTitle_ = title; }

void PathField::setSuggestedName(std::string_view name) { suggestedName_ = name; }

void PathField::setStartDirectory(std::string_view directory) { startDirectory_ = directory; }

void PathField::chosen(std::string path) {
    setPath(path);
    if (onChoose_) {
        onChoose_(path_);
    }
}

bool PathField::accepts(std::string_view path) const {
    if (path.empty()) {
        return false;
    }
    if (filters_.empty()) {
        return true;
    }
    const std::string extension = extensionOf(path);
    for (const FileFilter& filter : filters_) {
        if (filter.extensions.empty()) {
            return true; // a filter that names no extension takes everything
        }
        for (const std::string& candidate : filter.extensions) {
            if (candidate.size() == extension.size() &&
                std::equal(candidate.begin(), candidate.end(), extension.begin(), [](char a, char b) {
                    return std::tolower(static_cast<unsigned char>(a)) == static_cast<unsigned char>(b);
                })) {
                return true;
            }
        }
    }
    return false;
}

void PathField::browse() {
    Scene* host = scene();
    if (host == nullptr || !enabled()) {
        return;
    }
    FileDialogRequest request;
    request.kind = kind_;
    request.title = dialogTitle_.empty() ? placeholder_ : dialogTitle_;
    request.filters = filters_;
    request.suggestedName = suggestedName_;
    // The dialog opens where the current path is, and otherwise wherever the product asked for.
    request.startDirectory = path_.empty() ? startDirectory_ : directoryOf(path_);
    // The scene drops the answer if this field has left the tree by the time it arrives.
    static_cast<void>(host->chooseFiles(*this, request, [this](const FileDialogResult& result) {
        if (!result.cancelled()) {
            chosen(result.path());
        }
    }));
}

void PathField::updateButton() {
    Scene* host = scene();
    browse_->setEnabled(host != nullptr && host->fileDialogsAvailable());
}

// ---- text --------------------------------------------------------------------------------------

text::FontSpec PathField::fontSpec() const {
    const ThemeFont& role = theme().font(theme::kFontLabel);
    text::FontSpec spec;
    spec.sizePx = role.sizePx;
    spec.weight = role.weight;
    if (text::FontLibrary* library = fonts()) {
        auto id = library->defaultFont();
        spec.font = id.ok() ? id.value() : text::kNoFont;
    }
    return spec;
}

void PathField::reshape() {
    const float width = textBox().width - 2.0f * kInsetX;
    if (shaped_ && shapedWidth_ == width) {
        return;
    }
    shapedWidth_ = width;
    shaped_ = true;
    text::FontLibrary* library = fonts();
    const text::FontSpec spec = fontSpec();
    const std::string& full = path_.empty() ? placeholder_ : path_;
    shown_ = full;
    if (library == nullptr || spec.font == text::kNoFont) {
        run_.clear();
        metrics_ = {};
        return;
    }
    metrics_ = library->metrics(spec);
    if (width <= 0.0f) {
        run_.clear();
        return;
    }
    float advance = text::layoutLine(*library, spec, shown_, {0.0f, 0.0f}, run_, scratch_);
    if (advance <= width || full.empty()) {
        return;
    }
    // Too long: the head goes, because the name at the end is what tells one file from another.
    // The first guess comes from the glyph that sits a box-width from the end, then the cut walks
    // forward until what is left fits beside the ellipsis.
    std::size_t cut = 0;
    for (const text::ShapedGlyph& g : scratch_) {
        if (advance - g.x <= width) {
            cut = g.cluster;
            break;
        }
    }
    for (;;) {
        shown_ = kEllipsis;
        shown_ += full.substr(cut);
        advance = text::layoutLine(*library, spec, shown_, {0.0f, 0.0f}, run_, scratch_);
        if (advance <= width || cut >= full.size()) {
            return;
        }
        ++cut;
        while (cut < full.size() && continuation(full[cut])) {
            ++cut;
        }
    }
}

// ---- element -----------------------------------------------------------------------------------

Rect PathField::textBox() const noexcept {
    const Rect box = contentBounds();
    const float taken = browse_->bounds().width + kGap;
    return {box.x, box.y, std::max(box.width - taken, 0.0f), box.height};
}

Size PathField::measure(const BoxConstraints& constraints) {
    const float height = theme().metric(theme::kMetricControlHeight, 24.0f);
    const Size button = browse_->measure(BoxConstraints::loose({constraints.maxWidth, height}));
    const Size wanted{kPreferredWidth + button.width + kGap, std::max(height, button.height)};
    return layout::applySizeStyle(layout(), wanted, constraints);
}

void PathField::layoutChildren() {
    // Asked again at every layout, not only when the field joins the scene: an editor's tree is built before
    // a window hosts it, and the window's first layout is when the question first has an answer (the review
    // of 2026-11-12, widgets F13). setEnabled with an unchanged answer does nothing.
    updateButton();
    const Rect box = contentBounds();
    const Size button = browse_->measure(BoxConstraints::loose({box.width, box.height}));
    const float width = std::min(button.width, box.width);
    browse_->setBounds({box.right() - width, box.y + std::max((box.height - button.height) * 0.5f, 0.0f), width,
                        std::min(button.height, box.height)});
    invalidateShape(); // the box the path is drawn in moved
}

void PathField::paint(Painter& painter) {
    const Theme& t = theme();
    const Rect box = textBox();
    if (box.isEmpty()) {
        return;
    }
    reshape();
    const bool inviting = dropHovered() && enabled();
    LookState look;
    look.hovered = hovered();
    look.focused = inviting; // a file held over the box: the box answers as a field in use does
    look.enabled = enabled();
    look.seed = detail::lookSeed("path", box.size());
    if (!detail::paintLook(*this, painter, LookPart::Field, box, look, lookScratch_)) {
        const float radius = t.metric(theme::kMetricRadius, 6.0f);
        Color fill = t.color(theme::kColorTrack);
        if (!enabled()) {
            fill = fill.scaledAlpha(0.5f);
        } else if (inviting) {
            fill = Color::lerp(fill, t.color(theme::kColorAccent), 0.25f);
        }
        painter.fillRoundedRect({box, radius}, fill);
        StrokeStyle stroke;
        stroke.width = t.metric(theme::kMetricBorder, 1.0f);
        if (inviting) {
            stroke.width = std::max(stroke.width * 2.0f, 2.0f);
        }
        painter.strokeRoundedRect({box.inset(stroke.width * 0.5f, stroke.width * 0.5f), radius}, stroke,
                                  t.color(inviting ? theme::kColorAccent : theme::kColorBorder));
    }
    if (run_.glyphs.empty()) {
        return;
    }
    const float textHeight = metrics_.ascent + metrics_.descent;
    const float baseline = box.y + (box.height - textHeight) * 0.5f + metrics_.ascent;
    painter.save();
    painter.clipRect(box);
    painter.translate(box.x + kInsetX, baseline);
    Color ink = t.color(path_.empty() ? theme::kColorTextMuted : theme::kColorText);
    if (!enabled()) {
        ink = t.color(theme::kColorTextMuted);
    }
    painter.drawGlyphs(run_, ink);
    painter.restore();
}

bool PathField::onDrop(const DropEvent& event) {
    if (!enabled() || event.kind == DropKind::Leave) {
        return false;
    }
    if (event.paths.empty() || !accepts(event.paths.front())) {
        return false;
    }
    if (event.kind == DropKind::Drop) {
        chosen(event.paths.front());
    }
    return true;
}

void PathField::onThemeChanged() {
    invalidateShape();
    requestLayout();
}

void PathField::onAttached() {
    Element::onAttached();
    invalidateShape();
    setTooltip(path_);
    updateButton();
}

void PathField::describe(SemanticNode& node) const {
    node.role = SemanticRole::TextField;
    node.name = placeholder_;
    node.value = path_;
}

} // namespace keel::ui
