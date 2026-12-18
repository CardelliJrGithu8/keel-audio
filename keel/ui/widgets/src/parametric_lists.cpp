// The parametric look's popups, lists, rows and scroll bars (docs/VISUAL_SYSTEM.md §14): the frame
// a menu opens in, the box a list shows its rows in, what tells one row from the next and marks the
// chosen one, and the bar that shows where the view is. The widgets draw their own text and keep
// their own geometry: a row's band and a scroll bar's thumb are where the widget hit-tests them.

#include "parametric_look.hpp"

#include <algorithm>
#include <cmath>

namespace keel::ui::detail {

namespace {

/// A hairline along the foot of `box`.
void footRule(Painter& p, const Rect& box, Color ink) {
    StrokeStyle hair;
    hair.width = 1.0f;
    hair.cap = LineCap::Butt;
    p.strokeLine({box.x, box.bottom() - 0.5f}, {box.right(), box.bottom() - 0.5f}, hair, ink);
}

} // namespace

// ---- popup ---------------------------------------------------------------------------------------

void paintPopup(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, const Theme& theme, LookScratch& scratch) {
    const float r = std::min(s.radius >= 0.0f ? s.radius : k.radius, std::min(box.width, box.height) * 0.5f);
    const RoundedRect shape{box, r};
    StrokeStyle edge;
    edge.width = std::max(k.border, 1.0f);
    switch (k.popupFrame) {
    case PopupFrame::Panel:
        // A panel like the editor's own: its surface, its edge, the theme's shadow.
        paintPanel(p, box, s, k, theme, scratch);
        break;
    case PopupFrame::Card: {
        // Lifted off the editor on a shadow of its own, whatever the theme's, with no outline.
        SoftShape cast;
        cast.sigma = kCardShadowSigma;
        cast.offset = {0.0f, kCardShadowOffset};
        p.fillSoftRoundedRect(shape, cast, k.shadowInk.withAlpha(0.35f));
        p.fillRoundedRect(shape, k.popup);
        break;
    }
    case PopupFrame::Glass: {
        // Frosted over the editor, with a rim catching the light along its top.
        castShadow(p, shape, k);
        p.fillBackdrop(shape, Backdrop{k.frost, panel::kGlassFrostSaturation, panel::kGlassFrostBrightness});
        p.fillRoundedRect(shape, k.popup.withAlpha(std::min(k.popup.a, 1.0f) * list::kGlassFace));
        StrokeStyle rim;
        rim.width = 1.0f;
        p.strokeRoundedRect({box.inset(0.5f, 0.5f), r}, rim,
                            Paint::linear({box.x, box.y}, {box.x, box.bottom()},
                                          {{0.0f, Color(1.0f, 1.0f, 1.0f, 0.2f + 0.4f * k.sheen)}, {1.0f, Color(1.0f, 1.0f, 1.0f, 0.06f)}}));
        break;
    }
    case PopupFrame::Outline: {
        // A face drawn round in the lit colour, glowing inward where the look is lit.
        castShadow(p, shape, k);
        p.fillRoundedRect(shape, k.popup);
        if (k.light > 0.0f) {
            SoftShape inner;
            inner.sigma = k.glowRadius;
            inner.inset = true;
            p.fillSoftRoundedRect(shape, inner, lightPaint(k.glow, 0.3f * k.light));
        }
        StrokeStyle line;
        line.width = std::max(edge.width, 1.5f);
        p.strokeRoundedRect({box.inset(line.width * 0.5f, line.width * 0.5f), r}, line, Paint(k.lit).withEmission(0.5f));
        break;
    }
    case PopupFrame::Sketch: {
        // Paper laid down a little off the line, and its outline drawn round it by a quick hand.
        Path& path = scratch.paths[0];
        p.fillRoundedRect({box.inset(1.0f, 1.0f).translated(wobble(s.seed, 11), wobble(s.seed, 12)), r}, k.popup);
        StrokeStyle ink;
        ink.width = 1.8f;
        ink.cap = LineCap::Round;
        sketchRect(path, box.inset(1.0f, 1.0f), 1.0f + 2.5f * k.roughness, s.seed);
        p.strokePath(path, ink, k.mark);
        break;
    }
    }
}

// ---- list ----------------------------------------------------------------------------------------

void paintList(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch) {
    // A list is a large well: it takes the field's shape, the rows sitting where a field's text
    // does. It does not answer to focus; the widget's focus ring does.
    const float h = box.height;
    Color face = k.well;
    if (!s.enabled) {
        face = face.scaledAlpha(0.5f);
    }
    StrokeStyle edge;
    edge.width = std::max(k.border, 1.0f);
    const float r = std::min(k.radius, h * 0.5f);
    switch (k.field) {
    case FieldShape::Box:
        p.fillRoundedRect({box, r}, face);
        p.strokeRoundedRect({box.inset(edge.width * 0.5f, edge.width * 0.5f), r}, edge, k.edge);
        break;
    case FieldShape::Underline:
        // No box: the rows lie on the panel, over a rule at the foot.
        footRule(p, box, k.edge);
        break;
    case FieldShape::Inset: {
        // Cut into the panel as a field is, but its shade kept to the margin above the first row:
        // shaded as deep as a field's, a high-contrast list's title stood 6.6:1 on its pixels.
        p.fillRoundedRect({box, r}, face);
        SoftShape shade;
        shade.sigma = 2.0f;
        shade.offset = {0.0f, 1.0f};
        shade.inset = true;
        p.fillSoftRoundedRect({box, r}, shade, k.shadowInk.withAlpha(0.45f));
        StrokeStyle rim;
        rim.width = 1.0f;
        p.strokeLine({box.x + r, box.bottom() - 0.5f}, {box.right() - r, box.bottom() - 0.5f}, rim, k.highlight.withAlpha(0.18f));
        break;
    }
    case FieldShape::Pill: {
        // Rounder than a box, but never a capsule: a tall list is not a pill.
        const float round = std::min(std::max(k.radius, 12.0f), h * 0.5f);
        p.fillRoundedRect({box, round}, face);
        p.strokeRoundedRect({box.inset(edge.width * 0.5f, edge.width * 0.5f), round}, edge, k.edge);
        break;
    }
    case FieldShape::Glass: {
        p.fillBackdrop({box, r}, Backdrop{k.frost, 1.15f, 1.04f});
        p.fillRoundedRect({box, r}, face.withAlpha(std::min(face.a, 1.0f) * 0.35f));
        StrokeStyle rim;
        rim.width = 1.0f;
        p.strokeRoundedRect({box.inset(0.5f, 0.5f), r}, rim,
                            Paint::linear({box.x, box.y}, {box.x, box.bottom()},
                                          {{0.0f, Color(1.0f, 1.0f, 1.0f, 0.2f + 0.4f * k.sheen)}, {1.0f, Color(1.0f, 1.0f, 1.0f, 0.08f)}}));
        break;
    }
    case FieldShape::Sketch: {
        Path& path = scratch.paths[0];
        p.fillRoundedRect({box.inset(1.0f, 1.0f).translated(wobble(s.seed, 5), wobble(s.seed, 6)), r}, face.scaledAlpha(0.9f));
        StrokeStyle ink;
        ink.width = 1.6f;
        ink.cap = LineCap::Round;
        sketchRect(path, box.inset(1.0f, 1.0f), 1.0f + 2.5f * k.roughness, s.seed);
        p.strokePath(path, ink, k.mark);
        break;
    }
    }
}

// ---- row -----------------------------------------------------------------------------------------

void paintRow(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch) {
    static_cast<void>(scratch);
    const float r = std::min(std::min(k.radius, 6.0f), box.height * 0.5f);
    if (s.header) {
        // Titles: over a rule, on a band of their own, or set plainly above the rows.
        switch (k.header) {
        case ListHeader::Rule:
            footRule(p, box, k.edge);
            break;
        case ListHeader::Band:
            p.fillRoundedRect({box, r}, k.text.withAlpha(list::kBand));
            footRule(p, box, k.edge);
            break;
        case ListHeader::Plain:
            break;
        }
        return;
    }
    switch (k.rows) {
    case ListRows::Plain:
        break;
    case ListRows::Stripes:
        if (s.index % 2u == 1u) {
            p.fillRoundedRect({box, r}, k.text.withAlpha(list::kStripe));
        }
        break;
    case ListRows::Rules:
        footRule(p, box, k.edge.scaledAlpha(list::kRule));
        break;
    }
    // The chosen row shows the same whether or not the list has the keys: the focus ring says that.
    if (s.checked) {
        paintHighlight(p, box, k, s.enabled ? k.light : 0.0f);
    } else if (s.hovered && s.enabled) {
        p.fillRoundedRect({box, r}, k.selection.scaledAlpha(list::kHover));
    }
}

// ---- scroll bar ----------------------------------------------------------------------------------

void paintScrollbar(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch) {
    // The thumb lies on the track where the widget hit-tests it: from origin to value along it.
    const bool vertical = s.vertical;
    const float length = vertical ? box.height : box.width;
    const float thickness = vertical ? box.width : box.height;
    const float from = std::clamp(std::min(s.origin, s.value), 0.0f, 1.0f) * length;
    const float to = std::clamp(std::max(s.origin, s.value), 0.0f, 1.0f) * length;
    const Rect thumb = vertical ? Rect{box.x, box.y + from, box.width, std::max(to - from, 1.0f)}
                                : Rect{box.x + from, box.y, std::max(to - from, 1.0f), box.height};
    const float round = thickness * 0.5f;
    const float light = s.enabled ? k.light : 0.0f;
    switch (k.scrollbar) {
    case ScrollbarStyle::Overlay:
        // A thin thumb floating over what scrolls, nothing behind it.
        p.fillRoundedRect({thumb, round}, k.scrollThumb.scaledAlpha(s.pressed ? list::kOverlayHeld : list::kOverlayRest));
        break;
    case ScrollbarStyle::Groove:
        // A slider's groove the length of the bar, the thumb lit in it.
        p.fillRoundedRect({box, round}, scrollGroove(k));
        p.fillRoundedRect({thumb, round}, k.scrollThumb);
        break;
    case ScrollbarStyle::Glow: {
        // A lit thumb and nothing else, glowing; brighter while it is held.
        const Point centre = thumb.center();
        const float half = std::max((vertical ? thumb.height : thumb.width) * 0.5f - round, 0.0f);
        const Point a = vertical ? Point{centre.x, centre.y - half} : Point{centre.x - half, centre.y};
        const Point b = vertical ? Point{centre.x, centre.y + half} : Point{centre.x + half, centre.y};
        glowLine(p, a, b, thickness, k, std::min(light * (s.pressed ? 1.4f : 1.0f), 1.0f));
        p.fillRoundedRect({thumb, round}, k.scrollThumb);
        break;
    }
    case ScrollbarStyle::Rail: {
        // A hairline rail the length of the bar, and a bar across it.
        StrokeStyle hair;
        hair.width = 1.0f;
        hair.cap = LineCap::Butt;
        const Point c = box.center();
        p.strokeLine(vertical ? Point{c.x, box.y} : Point{box.x, c.y}, vertical ? Point{c.x, box.bottom()} : Point{box.right(), c.y}, hair,
                     k.edge);
        p.fillRoundedRect({thumb, std::min(1.5f, round)}, k.scrollThumb);
        break;
    }
    case ScrollbarStyle::Sketch: {
        // The thumb drawn round by hand; pressed harder while it is held.
        Path& path = scratch.paths[2];
        StrokeStyle ink;
        ink.width = s.pressed ? 2.0f : 1.4f;
        ink.cap = LineCap::Round;
        sketchRect(path, thumb.inset(0.5f, 0.5f), 0.5f + 1.0f * k.roughness, s.seed);
        p.strokePath(path, ink, k.scrollThumb);
        break;
    }
    }
}

Color scrollGroove(const LookTokens& k) noexcept {
    const Color ground = panelGround(k);
    const float a = std::clamp(k.unlit.a, 0.0f, 1.0f);
    return {ground.r + (k.unlit.r - ground.r) * a, ground.g + (k.unlit.g - ground.g) * a, ground.b + (k.unlit.b - ground.b) * a, 1.0f};
}

} // namespace keel::ui::detail
