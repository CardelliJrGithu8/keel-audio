#include <keel/ui/widgets/label.hpp>

#include <keel/ui/core/layout.hpp>
#include <keel/ui/core/scene.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace keel::ui {

Label::Label(std::string text, ThemeKey font, ThemeKey color)
    : text_(std::move(text)), fontRole_(font), colorToken_(color) {}

void Label::setText(std::string_view text) {
    if (text == text_) {
        return;
    }
    text_ = text;
    const float oldAdvance = advance_;
    const bool wasShaped = shaped_;
    invalidateShape();
    ensureShaped();
    // A fixed-width label (value readouts) or an unchanged advance needs no relayout.
    const bool fixedWidth = layout().width.has_value();
    if (!wasShaped || (!fixedWidth && advance_ != oldAdvance)) {
        requestLayout();
    }
    requestPaint();
}

void Label::setFont(ThemeKey role) {
    fontRole_ = role;
    invalidateShape();
    requestLayout();
}

void Label::setColor(ThemeKey token) {
    colorToken_ = token;
    requestPaint();
}

void Label::setAlign(TextAlign align) {
    align_ = align;
    requestPaint();
}

text::FontSpec Label::fontSpec() const {
    const ThemeFont& role = theme().font(fontRole_);
    if (scene() != nullptr) return scene()->resolveFont(role);
    text::FontSpec spec;
    spec.sizePx = role.sizePx;
    spec.weight = role.weight;
    if (text::FontLibrary* library = fonts()) {
        auto id = library->defaultFont();
        spec.font = id.ok() ? id.value() : text::kNoFont;
    }
    return spec;
}

void Label::ensureShaped() {
    if (shaped_) {
        return;
    }
    text::FontLibrary* library = fonts();
    const text::FontSpec spec = fontSpec();
    if (library == nullptr || spec.font == text::kNoFont) {
        run_.clear();
        advance_ = 0.0f;
        metrics_ = {};
        return; // no library yet: try again when attached
    }
    // The role's treatment (docs/VISUAL_SYSTEM.md §6): capitals before shaping, so the shaper sees
    // the letters it draws; tracking after, between letters and never inside one (a letter's glyphs
    // share a cluster and move together).
    const ThemeFont& role = theme().font(fontRole_);
    std::string_view shown = text_;
    if (role.upper) {
        caseScratch_.assign(text_);
        for (char& c : caseScratch_) {
            if (c >= 'a' && c <= 'z') {
                c = static_cast<char>(c - 'a' + 'A');
            }
        }
        shown = caseScratch_;
    }
    advance_ = text::layoutLine(*library, spec, shown, {0.0f, 0.0f}, run_, shapeScratch_);
    const float tracking = std::isfinite(role.tracking) ? std::clamp(role.tracking, -0.5f, 2.0f) * spec.sizePx : 0.0f;
    if (tracking != 0.0f && run_.glyphs.size() == shapeScratch_.size() && !run_.glyphs.empty()) {
        float shift = 0.0f;
        std::uint32_t cluster = shapeScratch_.front().cluster;
        for (std::size_t i = 0; i < run_.glyphs.size(); ++i) {
            if (shapeScratch_[i].cluster != cluster) {
                cluster = shapeScratch_[i].cluster;
                shift += tracking;
            }
            run_.glyphs[i].position.x += shift;
        }
        advance_ += shift;
        run_.bounds = run_.bounds.unionWith(run_.bounds.translated(shift, 0.0f));
    }
    glow_ = std::isfinite(role.glow) ? std::clamp(role.glow, 0.0f, 32.0f) : 0.0f;
    metrics_ = library->metrics(spec);
    shaped_ = true;
}

float Label::textWidth() {
    ensureShaped();
    return advance_;
}

float Label::lineHeight() {
    ensureShaped();
    return metrics_.lineHeight();
}

Size Label::measure(const BoxConstraints& constraints) {
    ensureShaped();
    const Edges& p = layout().padding;
    const Size content{advance_ + p.horizontal(), metrics_.ascent + metrics_.descent + p.vertical()};
    return layout::applySizeStyle(layout(), content, constraints);
}

Rect Label::textBounds() {
    ensureShaped();
    const Rect box = contentBounds();
    float x = box.x;
    if (align_ == TextAlign::Center) {
        x = box.x + (box.width - advance_) * 0.5f;
    } else if (align_ == TextAlign::End) {
        x = box.right() - advance_;
    }
    const float textHeight = metrics_.ascent + metrics_.descent;
    return {x, box.y + (box.height - textHeight) * 0.5f, advance_, textHeight};
}

void Label::paint(Painter& painter) {
    ensureShaped();
    if (run_.glyphs.empty()) {
        return;
    }
    const Rect line = textBounds();
    painter.save();
    painter.translate(line.x, line.y + metrics_.ascent);
    if (glow_ > 0.0f) {
        // The letters bloom in their own colour; the outset keeps the bloom repainted with them.
        setInkOutset(3.0f * glow_ + 1.0f);
        painter.saveLayer(run_.bounds, 1.0f, LayerEffect::glow(glow_, Color::transparent(), 1.2f));
        painter.drawGlyphs(run_, theme().color(colorToken_));
        painter.restore();
    } else {
        setInkOutset(0.0f);
        painter.drawGlyphs(run_, theme().color(colorToken_));
    }
    painter.restore();
}

void Label::onThemeChanged() {
    invalidateShape();
    requestLayout();
}

void Label::onAttached() {
    Element::onAttached();
    invalidateShape();
}

void Label::describe(SemanticNode& node) const {
    // A label with nothing in it is not a place to stop: a status line that has nothing to say
    // should be silent rather than an empty stop a reader has to step over. It comes back the
    // moment it has text.
    if (text_.empty() && accessibleName().empty()) {
        return;
    }
    node.role = SemanticRole::Label;
    node.name = text_;
}

} // namespace keel::ui
