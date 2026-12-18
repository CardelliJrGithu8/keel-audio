// The parametric look's text fields, dropdowns, tabs, menu rows and tooltips (docs/VISUAL_SYSTEM.md
// §10): what their text sits on and what marks them. The widgets draw their own text, so a choice
// here changes the picture around the words and never the words' place.

#include "parametric_look.hpp"

#include <keel/ui/widgets/dropdown.hpp>

#include <algorithm>
#include <cmath>

namespace keel::ui::detail {

namespace {

/// The widest square a dropdown's mark is drawn in. A mark reaches in from the box's right edge by
/// at most 0.66 of its square (half the square to its centre, 0.16 of it to its side) and half its
/// stroke (0.03 of it); the dropdown clips its text that far short of the edge.
constexpr float kMarkSquare = 46.0f;
static_assert(0.69f * kMarkSquare <= Dropdown::kChevronWidth + Dropdown::kPadX, "a dropdown's mark would reach its text");

Color brighten(Color c, float amount) { return Color::lerp(c, Color::white().withAlpha(c.a), std::clamp(amount, 0.0f, 1.0f)); }
Color darken(Color c, float amount) { return Color::lerp(c, Color::black().withAlpha(c.a), std::clamp(amount, 0.0f, 1.0f)); }

/// The lit colour as a control in state `s` shows it: dimmed when disabled.
Color accentOf(const LookState& s, const LookTokens& k) { return s.enabled ? k.lit : k.mark.scaledAlpha(0.35f); }

/// The box a text field's or a dropdown's text sits in, by the look's field shape. `active` is what
/// the box answers to - a field's focus, a dropdown open or held - by taking the lit colour.
void fieldBox(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch, bool active) {
    const float h = box.height;
    const float r = std::min(k.radius, h * 0.5f);
    Color face = k.well;
    if (s.enabled && s.hovered && !active) {
        face = brighten(face, 0.05f);
    }
    if (!s.enabled) {
        face = face.scaledAlpha(0.5f);
    }
    const Color accent = accentOf(s, k);
    const float light = s.enabled ? k.light : 0.0f;
    StrokeStyle edge;
    edge.width = std::max(k.border, 1.0f);
    if (active) {
        edge.width = std::max(edge.width, 1.5f);
    }
    switch (k.field) {
    case FieldShape::Box:
        p.fillRoundedRect({box, r}, face);
        p.strokeRoundedRect({box.inset(edge.width * 0.5f, edge.width * 0.5f), r}, edge, active ? accent : k.edge);
        break;
    case FieldShape::Underline: {
        // No box: the text sits on the panel over a rule, lit and thicker while active.
        StrokeStyle rule;
        rule.width = active ? std::max(2.0f, k.border * 2.0f) : std::max(1.0f, k.border);
        rule.cap = LineCap::Butt;
        const Point from{box.x, box.bottom() - rule.width * 0.5f};
        const Point to{box.right(), box.bottom() - rule.width * 0.5f};
        if (active) {
            glowLine(p, from, to, rule.width, k, light, LineCap::Butt);
        }
        p.strokeLine(from, to, rule, active ? accent : s.hovered ? k.mark.scaledAlpha(0.6f) : k.edge);
        break;
    }
    case FieldShape::Inset: {
        // Cut into the panel: in shadow along its top, catching the light along its bottom.
        p.fillRoundedRect({box, r}, face);
        SoftShape shade;
        shade.sigma = std::max(h * 0.12f, 1.5f);
        shade.offset = {0.0f, std::max(h * 0.08f, 1.0f)};
        shade.inset = true;
        p.fillSoftRoundedRect({box, r}, shade, k.shadowInk.withAlpha(0.45f));
        StrokeStyle rim;
        rim.width = 1.0f;
        p.strokeLine({box.x + r, box.bottom() - 0.5f}, {box.right() - r, box.bottom() - 0.5f}, rim, k.highlight.withAlpha(0.18f));
        if (active) {
            p.strokeRoundedRect({box.inset(edge.width * 0.5f, edge.width * 0.5f), r}, edge, accent);
        }
        break;
    }
    case FieldShape::Pill: {
        const float round = h * 0.5f;
        p.fillRoundedRect({box, round}, face);
        p.strokeRoundedRect({box.inset(edge.width * 0.5f, edge.width * 0.5f), round}, edge, active ? accent : k.edge);
        break;
    }
    case FieldShape::Glass: {
        p.fillBackdrop({box, r}, Backdrop{k.frost, 1.15f, 1.04f});
        p.fillRoundedRect({box, r}, face.withAlpha(std::min(face.a, 1.0f) * 0.35f));
        StrokeStyle rim;
        rim.width = active ? 1.5f : 1.0f;
        p.strokeRoundedRect({box.inset(rim.width * 0.5f, rim.width * 0.5f), r}, rim,
                            Paint::linear({box.x, box.y}, {box.x, box.bottom()},
                                          {{0.0f, Color(1.0f, 1.0f, 1.0f, 0.2f + 0.4f * k.sheen)},
                                           {1.0f, active ? accent : Color(1.0f, 1.0f, 1.0f, 0.08f)}}));
        break;
    }
    case FieldShape::Sketch: {
        // Paint laid on a little off the line, then the outline drawn by a quick hand.
        Path& path = scratch.paths[0];
        p.fillRoundedRect({box.inset(1.0f, 1.0f).translated(wobble(s.seed, 5), wobble(s.seed, 6)), r}, face.scaledAlpha(0.9f));
        StrokeStyle ink;
        ink.width = active ? 2.2f : 1.6f;
        ink.cap = LineCap::Round;
        sketchRect(path, box.inset(1.0f, 1.0f), 1.0f + 2.5f * k.roughness, s.seed);
        p.strokePath(path, ink, active ? accent : k.mark);
        break;
    }
    }
}

} // namespace

// ---- text field ----------------------------------------------------------------------------------

void paintField(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch) {
    fieldBox(p, box, s, k, scratch, s.enabled && s.focused);
}

// ---- dropdown ------------------------------------------------------------------------------------

void paintDropdown(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch) {
    fieldBox(p, box, s, k, scratch, s.enabled && (s.open || s.pressed));
    // The mark, in the square at the box's right end: pointing down, or up while the list shows.
    // The square grows with the box up to kMarkSquare, so the mark stays in the strip the dropdown
    // keeps its text out of, however tall the box.
    const float side = std::min({box.height, box.width, kMarkSquare});
    const Point c{box.right() - side * 0.5f, box.y + box.height * 0.5f};
    const float a = side * 0.16f; // half the mark's width
    const float down = s.open ? -1.0f : 1.0f;
    const Color ink = s.enabled ? k.mark : k.mark.scaledAlpha(0.45f);
    StrokeStyle st;
    st.width = std::max(1.4f, side * 0.06f);
    st.cap = LineCap::Round;
    st.join = LineJoin::Round;
    Path& path = scratch.paths[1];
    path.clear();
    switch (k.dropdownMark) {
    case DropdownMark::Chevron:
        path.moveTo({c.x - a, c.y - a * 0.5f * down});
        path.lineTo({c.x, c.y + a * 0.5f * down});
        path.lineTo({c.x + a, c.y - a * 0.5f * down});
        p.strokePath(path, st, ink);
        break;
    case DropdownMark::Triangle:
        path.moveTo({c.x - a, c.y - a * 0.45f * down});
        path.lineTo({c.x + a, c.y - a * 0.45f * down});
        path.lineTo({c.x, c.y + a * 0.55f * down});
        path.close();
        p.fillPath(path, ink);
        break;
    case DropdownMark::Arrows: {
        // Up and down together: a list that opens either way.
        const float gap = a * 0.45f;
        path.moveTo({c.x - a * 0.8f, c.y - gap});
        path.lineTo({c.x, c.y - gap - a * 0.7f});
        path.lineTo({c.x + a * 0.8f, c.y - gap});
        path.moveTo({c.x - a * 0.8f, c.y + gap});
        path.lineTo({c.x, c.y + gap + a * 0.7f});
        path.lineTo({c.x + a * 0.8f, c.y + gap});
        p.strokePath(path, st, ink);
        break;
    }
    }
}

// ---- tab -----------------------------------------------------------------------------------------

void paintTab(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch) {
    const bool selected = s.checked;
    const bool hover = s.enabled && s.hovered && !selected;
    const float h = box.height;
    const float r = std::min(k.radius, h * 0.5f);
    const Color accent = accentOf(s, k);
    const float light = s.enabled ? k.light : 0.0f;
    StrokeStyle edge;
    edge.width = std::max(k.border, 1.0f);
    switch (k.tab) {
    case TabStyle::Underline: {
        // The title on the panel, the selected one marked by a lit bar beneath it.
        StrokeStyle bar;
        bar.width = std::max(2.0f, k.scaleWidth * 0.7f);
        bar.cap = LineCap::Round;
        const Point from{box.x + 6.0f, box.bottom() - bar.width * 0.5f};
        const Point to{box.right() - 6.0f, box.bottom() - bar.width * 0.5f};
        if (selected) {
            glowLine(p, from, to, bar.width, k, light);
            p.strokeLine(from, to, bar, accent);
        } else if (hover) {
            p.strokeLine(from, to, bar, k.mark.scaledAlpha(0.25f));
        }
        break;
    }
    case TabStyle::Pill: {
        const Rect pill = box.inset(1.0f, 2.0f);
        const float round = pill.height * 0.5f;
        if (selected) {
            p.fillRoundedRect({pill, round}, k.key);
            p.strokeRoundedRect({pill.inset(edge.width * 0.5f, edge.width * 0.5f), round}, edge, k.edge);
        } else if (hover) {
            p.fillRoundedRect({pill, round}, k.key.scaledAlpha(0.4f));
        }
        break;
    }
    case TabStyle::Box:
        if (selected) {
            castShadow(p, {box, r}, k, 0.5f);
            p.fillRoundedRect({box, r}, k.key);
            p.strokeRoundedRect({box.inset(edge.width * 0.5f, edge.width * 0.5f), r}, edge, k.edge);
        } else if (hover) {
            p.fillRoundedRect({box, r}, k.key.scaledAlpha(0.35f));
        }
        break;
    case TabStyle::Folder: {
        // A file folder's tab: rounded along its top and open along its bottom into the page, the
        // selected one standing taller than the rest.
        const float drop = selected ? 0.0f : 3.0f;
        const Rect body{box.x, box.y + drop, box.width, box.height - drop + 1.0f};
        const float round = std::min(r, body.height * 0.5f);
        p.fillRoundedRect({body, Corners(round, round, 0.0f, 0.0f)},
                          selected ? k.key : darken(k.key, hover ? kFolderIdleShade * 0.5f : kFolderIdleShade));
        Path& path = scratch.paths[0];
        const float half = edge.width * 0.5f;
        path.clear();
        path.moveTo({body.x + half, body.bottom()});
        path.lineTo({body.x + half, body.y + round});
        path.quadTo({body.x + half, body.y + half}, {body.x + round, body.y + half});
        path.lineTo({body.right() - round, body.y + half});
        path.quadTo({body.right() - half, body.y + half}, {body.right() - half, body.y + round});
        path.lineTo({body.right() - half, body.bottom()});
        p.strokePath(path, edge, k.edge);
        break;
    }
    case TabStyle::Segmented: {
        // One segment of a connected control: rounded at the strip's two ends and straight where
        // segments meet, each reaching across the strip's gap to its neighbour.
        const bool first = s.index == 0;
        const bool last = s.count == 0 || s.index + 1 >= s.count;
        const float left = first ? 0.0f : 1.0f;
        const float right = last ? 0.0f : 1.0f;
        const Rect segment{box.x - left, box.y + 2.0f, box.width + left + right, std::max(box.height - 4.0f, 1.0f)};
        const float round = std::min(r, segment.height * 0.5f);
        const Corners corners(first ? round : 0.0f, last ? round : 0.0f, last ? round : 0.0f, first ? round : 0.0f);
        p.fillRoundedRect({segment, corners}, selected ? k.key : hover ? brighten(k.well, 0.05f) : k.well);
        StrokeStyle hair;
        hair.width = 1.0f;
        p.strokeRoundedRect({segment.inset(0.5f, 0.5f), corners}, hair, k.edge);
        if (selected) {
            StrokeStyle bar;
            bar.width = 2.0f;
            bar.cap = LineCap::Butt;
            p.strokeLine({segment.x + round, segment.bottom() - 1.5f}, {segment.right() - round, segment.bottom() - 1.5f}, bar, accent);
        }
        break;
    }
    }
}

// ---- menu row ------------------------------------------------------------------------------------

void paintHighlight(Painter& p, const Rect& band, const LookTokens& k, float light) {
    const float r = std::min(std::min(k.radius, 6.0f), band.height * 0.5f);
    switch (k.menuHighlight) {
    case MenuHighlight::Fill:
        p.fillRoundedRect({band, r}, k.selection);
        break;
    case MenuHighlight::Bar: {
        // A faint band with a lit bar along its left edge.
        p.fillRoundedRect({band, r}, k.selection.scaledAlpha(list::kBarBand));
        StrokeStyle bar;
        bar.width = 3.0f;
        bar.cap = LineCap::Round;
        const float inset = std::min(4.0f, band.height * 0.25f);
        const Point from{band.x + 2.5f, band.y + inset};
        const Point to{band.x + 2.5f, band.bottom() - inset};
        glowLine(p, from, to, bar.width, k, light);
        p.strokeLine(from, to, bar, k.lit);
        break;
    }
    case MenuHighlight::Outline: {
        p.fillRoundedRect({band, r}, k.selection.scaledAlpha(list::kOutlineBand));
        StrokeStyle line;
        line.width = 1.2f;
        p.strokeRoundedRect({band.inset(0.6f, 0.6f), r}, line, k.lit);
        break;
    }
    }
}

void paintMenuItem(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch) {
    static_cast<void>(scratch);
    if (s.separator) {
        StrokeStyle hair;
        hair.width = 1.0f;
        const float y = box.y + box.height * 0.5f;
        p.strokeLine({box.x + 10.0f, y}, {box.right() - 10.0f, y}, hair, k.edge);
        return;
    }
    const float light = s.enabled ? k.light : 0.0f;
    if (s.hovered) {
        paintHighlight(p, Rect{box.x + 2.0f, box.y, std::max(box.width - 4.0f, 1.0f), box.height}, k, light);
    }
    if (!s.checked) {
        return;
    }
    // The check, in the column the menu keeps for it before the text.
    const Color ink = s.enabled ? k.mark : k.mark.scaledAlpha(0.45f);
    const float cx = box.x + 14.0f;
    const float cy = box.y + box.height * 0.5f;
    switch (k.menuCheck) {
    case MenuCheck::Tick: {
        StrokeStyle mark;
        mark.width = 2.0f;
        mark.cap = LineCap::Round;
        p.strokeLine({cx, cy}, {cx + 3.5f, cy + 3.5f}, mark, ink);
        p.strokeLine({cx + 3.5f, cy + 3.5f}, {cx + 9.0f, cy - 4.0f}, mark, ink);
        break;
    }
    case MenuCheck::Dot:
        if (light > 0.0f) {
            SoftShape halo;
            halo.sigma = k.glowRadius * 0.6f;
            p.fillSoftCircle({cx + 4.5f, cy}, 3.5f, halo, lightPaint(k.glow, light));
        }
        p.fillCircle({cx + 4.5f, cy}, 3.5f, s.enabled ? k.lit : ink);
        break;
    case MenuCheck::Bar: {
        StrokeStyle bar;
        bar.width = 3.0f;
        bar.cap = LineCap::Round;
        const Point from{cx + 4.5f, cy - box.height * 0.26f};
        const Point to{cx + 4.5f, cy + box.height * 0.26f};
        glowLine(p, from, to, bar.width, k, light);
        p.strokeLine(from, to, bar, s.enabled ? k.lit : ink);
        break;
    }
    }
}

// ---- tooltip -------------------------------------------------------------------------------------

void paintTooltip(Painter& p, const Rect& box, const LookState& s, const LookTokens& k, LookScratch& scratch) {
    const float r = std::min(std::min(k.radius, 8.0f), box.height * 0.5f);
    StrokeStyle edge;
    edge.width = std::max(k.border, 1.0f);
    switch (k.tooltip) {
    case TooltipShape::Box:
        p.fillRoundedRect({box, r}, k.tip);
        p.strokeRoundedRect({box.inset(edge.width * 0.5f, edge.width * 0.5f), r}, edge, k.edge);
        break;
    case TooltipShape::Pill: {
        const float round = std::min(box.height * 0.5f, 14.0f);
        p.fillRoundedRect({box, round}, k.tip);
        p.strokeRoundedRect({box.inset(edge.width * 0.5f, edge.width * 0.5f), round}, edge, k.edge);
        break;
    }
    case TooltipShape::Glass: {
        p.fillBackdrop({box, r}, Backdrop{k.frost, 1.15f, 1.04f});
        p.fillRoundedRect({box, r}, k.tip.withAlpha(std::min(k.tip.a, 1.0f) * 0.55f));
        StrokeStyle rim;
        rim.width = 1.0f;
        p.strokeRoundedRect({box.inset(0.5f, 0.5f), r}, rim,
                            Paint::linear({box.x, box.y}, {box.x, box.bottom()},
                                          {{0.0f, Color(1.0f, 1.0f, 1.0f, 0.25f + 0.45f * k.sheen)}, {1.0f, Color(1.0f, 1.0f, 1.0f, 0.06f)}}));
        break;
    }
    case TooltipShape::Sketch: {
        Path& path = scratch.paths[0];
        p.fillRoundedRect({box.inset(1.0f, 1.0f).translated(wobble(s.seed, 8), wobble(s.seed, 9)), r}, k.tip);
        StrokeStyle ink;
        ink.width = 1.6f;
        ink.cap = LineCap::Round;
        sketchRect(path, box.inset(1.0f, 1.0f), 1.0f + 2.5f * k.roughness, s.seed);
        p.strokePath(path, ink, k.mark);
        break;
    }
    case TooltipShape::Card: {
        // A card lifted off the editor: a shadow of its own, and no outline.
        SoftShape cast;
        cast.sigma = kCardShadowSigma;
        cast.offset = {0.0f, kCardShadowOffset};
        p.fillSoftRoundedRect({box, r}, cast, k.shadowInk.withAlpha(0.35f));
        p.fillRoundedRect({box, r}, k.tip);
        break;
    }
    }
}

} // namespace keel::ui::detail
