#include <keel/ui/bind/mseg_editor.hpp>

#include <keel/ui/core/layout.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace keel::ui {

namespace {

constexpr std::uint32_t kCurveSteps = 24; ///< line segments per envelope segment

[[nodiscard]] float distance(Point a, Point b) noexcept {
    const float dx = a.x - b.x;
    const float dy = a.y - b.y;
    return std::sqrt(dx * dx + dy * dy);
}

} // namespace

// ---- MsegGraph ----------------------------------------------------------------------------------

MsegGraph::MsegGraph(mod::MatrixSurface& surface) : surface_(&surface) {
    setFocusable(true);
    setCursor(Cursor::Crosshair);
    layoutStyle().minHeight = 120.0f;
    layoutStyle().grow = 1.0f;
}

const mod::SourceSpec* MsegGraph::spec() const noexcept {
    return surface_ != nullptr && source_.has_value() ? surface_->mseg(*source_) : nullptr;
}

void MsegGraph::setSource(std::optional<std::uint32_t> source) {
    source_ = source;
    selected_ = std::nullopt;
    hoveredHandle_ = std::nullopt;
    drag_ = Drag::None;
    refresh();
}

void MsegGraph::refresh() {
    const mod::SourceSpec* s = spec();
    if (s == nullptr) {
        selected_ = std::nullopt;
    } else if (selected_.has_value() && *selected_ >= s->points.size()) {
        selected_ = std::nullopt;
    }
    fit();
    requestPaint();
}

void MsegGraph::detachSurface() noexcept {
    surface_ = nullptr;
    source_ = std::nullopt;
    selected_ = std::nullopt;
    drag_ = Drag::None;
    onCommit_ = {};
    onSelect_ = {};
}

void MsegGraph::setSelectedPoint(std::optional<std::uint32_t> point) {
    const mod::SourceSpec* s = spec();
    if (point.has_value() && (s == nullptr || *point >= s->points.size())) {
        point = std::nullopt;
    }
    if (point == selected_) {
        return;
    }
    selected_ = point;
    requestPaint();
}

void MsegGraph::selectPoint(std::optional<std::uint32_t> point) {
    setSelectedPoint(point);
    if (onSelect_) {
        onSelect_(selected_);
    }
}

// ---- geometry ----------------------------------------------------------------------------------

Rect MsegGraph::plotRect() const noexcept { return contentBounds().inset(kInset, kInset); }

void MsegGraph::fit() {
    const mod::SourceSpec* s = spec();
    const double last = s != nullptr && !s->points.empty() ? static_cast<double>(s->points.back().time) : 0.0;
    span_ = std::max(kMinSpan, last * 1.15);
}

Point MsegGraph::pointPosition(std::uint32_t point) const noexcept {
    const mod::SourceSpec* s = spec();
    if (s == nullptr || point >= s->points.size()) {
        return {};
    }
    const Rect plot = plotRect();
    const mod::MsegPoint& p = s->points[point];
    const float x = plot.x + static_cast<float>(std::clamp(static_cast<double>(p.time) / span_, 0.0, 1.0)) * plot.width;
    const float y = plot.bottom() - std::clamp(p.level, 0.0f, 1.0f) * plot.height;
    return {x, y};
}

Point MsegGraph::handlePosition(std::uint32_t point) const noexcept {
    const mod::SourceSpec* s = spec();
    if (s == nullptr || point == 0 || point >= s->points.size()) {
        return {};
    }
    const mod::MsegPoint& a = s->points[point - 1];
    const mod::MsegPoint& b = s->points[point];
    const Rect plot = plotRect();
    const double time = 0.5 * (static_cast<double>(a.time) + static_cast<double>(b.time));
    const float level = a.level + (b.level - a.level) * mod::msegShape(0.5f, b.bend);
    const float x = plot.x + static_cast<float>(std::clamp(time / span_, 0.0, 1.0)) * plot.width;
    return {x, plot.bottom() - std::clamp(level, 0.0f, 1.0f) * plot.height};
}

float MsegGraph::timeAt(float x) const noexcept {
    const Rect plot = plotRect();
    if (plot.width <= 0.0f) {
        return 0.0f;
    }
    return static_cast<float>(std::clamp(static_cast<double>((x - plot.x) / plot.width), 0.0, 1.0) * span_);
}

float MsegGraph::levelAt(float y) const noexcept {
    const Rect plot = plotRect();
    if (plot.height <= 0.0f) {
        return 0.0f;
    }
    return std::clamp((plot.bottom() - y) / plot.height, 0.0f, 1.0f);
}

std::optional<std::uint32_t> MsegGraph::pointAt(Point local) const noexcept {
    const mod::SourceSpec* s = spec();
    if (s == nullptr) {
        return std::nullopt;
    }
    std::optional<std::uint32_t> best;
    float bestDistance = kHitRadius;
    for (std::uint32_t i = 0; i < s->points.size(); ++i) {
        const float d = distance(local, pointPosition(i));
        if (d <= bestDistance) {
            best = i;
            bestDistance = d;
        }
    }
    return best;
}

std::optional<std::uint32_t> MsegGraph::handleAt(Point local) const noexcept {
    const mod::SourceSpec* s = spec();
    if (s == nullptr) {
        return std::nullopt;
    }
    std::optional<std::uint32_t> best;
    float bestDistance = kHitRadius;
    for (std::uint32_t i = 1; i < s->points.size(); ++i) {
        const float d = distance(local, handlePosition(i));
        if (d <= bestDistance) {
            best = i;
            bestDistance = d;
        }
    }
    return best;
}

float MsegGraph::gridStep() const noexcept {
    // A step of 1, 2 or 5 times a power of ten that gives four to ten lines across the span.
    double step = std::pow(10.0, std::floor(std::log10(std::max(span_, 1e-3))));
    while (span_ / step > 10.0) {
        step *= 2.0;
        if (span_ / step > 10.0) {
            step *= 2.5;
        }
    }
    while (span_ / step < 4.0) {
        step *= 0.5;
    }
    return static_cast<float>(step);
}

// ---- edits -------------------------------------------------------------------------------------

bool MsegGraph::movePoint(std::uint32_t point, float time, float level) {
    const mod::SourceSpec* s = spec();
    if (s == nullptr || point >= s->points.size()) {
        return false;
    }
    const bool moved = surface_->setMsegPoint(*source_, point, time, level, s->points[point].bend);
    if (moved) {
        requestPaint();
    }
    return moved;
}

bool MsegGraph::bendSegment(std::uint32_t point, float bend) {
    const mod::SourceSpec* s = spec();
    if (s == nullptr || point == 0 || point >= s->points.size()) {
        return false;
    }
    const mod::MsegPoint& p = s->points[point];
    const bool bent = surface_->setMsegPoint(*source_, point, p.time, p.level, bend);
    if (bent) {
        requestPaint();
    }
    return bent;
}

base::Result<std::uint32_t> MsegGraph::addPointAt(Point local) {
    if (spec() == nullptr) {
        return base::baseError(base::BaseError::NotPrepared, "no Mseg source is bound");
    }
    const base::Result<std::uint32_t> added = surface_->addMsegPoint(*source_, timeAt(local.x), levelAt(local.y));
    if (!added.ok()) {
        if (onCommit_) {
            onCommit_("", added.status());
        }
        return added;
    }
    selectPoint(added.value());
    commit("Added");
    return added;
}

bool MsegGraph::removeSelected() {
    const mod::SourceSpec* s = spec();
    if (s == nullptr || !selected_.has_value() || !surface_->removeMsegPoint(*source_, *selected_)) {
        return false;
    }
    const std::uint32_t index = *selected_;
    selectPoint(index < s->points.size() ? index : index - 1);
    commit("Removed");
    return true;
}

void MsegGraph::commit(std::string_view what) {
    if (surface_ == nullptr) {
        return;
    }
    const base::Status status = surface_->commit();
    fit();
    requestPaint();
    if (onCommit_) {
        onCommit_(what, status);
    }
}

void MsegGraph::endDrag() {
    if (drag_ == Drag::None) {
        return;
    }
    const Drag drag = drag_;
    drag_ = Drag::None;
    if (dragChanged_) {
        commit(drag == Drag::Point ? "Moved" : "Bent");
    }
    dragChanged_ = false;
    requestPaint();
}

// ---- element -----------------------------------------------------------------------------------

Size MsegGraph::measure(const BoxConstraints& constraints) {
    return layout::applySizeStyle(layout(), Size{320.0f, 180.0f}, constraints);
}

void MsegGraph::paint(Painter& painter) {
    const Theme& t = theme();
    const Rect box = localBounds();
    const float radius = t.metric(theme::kMetricRadius, 6.0f);
    painter.fillRoundedRect({box, radius}, t.color(theme::kColorBackground));
    const Rect plot = plotRect();
    if (plot.width <= 1.0f || plot.height <= 1.0f) {
        return;
    }
    // The grid: level quarters and the time step.
    StrokeStyle hair;
    hair.width = 1.0f;
    const Color grid = t.color(theme::kColorTrack);
    for (int q = 1; q < 4; ++q) {
        const float y = plot.bottom() - plot.height * 0.25f * static_cast<float>(q);
        painter.strokeLine({plot.x, y}, {plot.right(), y}, hair, grid);
    }
    const float step = gridStep();
    for (float time = step; time < static_cast<float>(span_); time += step) {
        const float x = plot.x + static_cast<float>(static_cast<double>(time) / span_) * plot.width;
        painter.strokeLine({x, plot.y}, {x, plot.bottom()}, hair, grid);
    }
    const mod::SourceSpec* s = spec();
    if (s == nullptr || s->points.empty()) {
        return;
    }
    const Color accent = t.color(theme::kColorAccent);
    // The loop as a band, the sustain point as a line.
    const auto count = static_cast<std::int32_t>(s->points.size());
    if (s->loopStart >= 0 && s->loopEnd > s->loopStart && s->loopEnd < count) {
        const float x0 = pointPosition(static_cast<std::uint32_t>(s->loopStart)).x;
        const float x1 = pointPosition(static_cast<std::uint32_t>(s->loopEnd)).x;
        painter.fillRect({x0, plot.y, std::max(x1 - x0, 1.0f), plot.height}, accent.withAlpha(0.12f));
    }
    if (s->sustainPoint >= 0 && s->sustainPoint < count) {
        const float x = pointPosition(static_cast<std::uint32_t>(s->sustainPoint)).x;
        StrokeStyle marker;
        marker.width = 1.5f;
        painter.strokeLine({x, plot.y}, {x, plot.bottom()}, marker, accent.withAlpha(0.7f));
        painter.fillRect({x - 3.0f, plot.y, 6.0f, 4.0f}, accent);
    }
    // The envelope: every segment as its shaped curve, filled to the floor and stroked.
    scratch_.clear();
    const Point first = pointPosition(0);
    scratch_.moveTo({plot.x, first.y});
    scratch_.lineTo(first);
    for (std::uint32_t i = 1; i < s->points.size(); ++i) {
        const mod::MsegPoint& a = s->points[i - 1];
        const mod::MsegPoint& b = s->points[i];
        const Point pa = pointPosition(i - 1);
        const Point pb = pointPosition(i);
        for (std::uint32_t k = 1; k <= kCurveSteps; ++k) {
            const float u = static_cast<float>(k) / static_cast<float>(kCurveSteps);
            const float level = a.level + (b.level - a.level) * mod::msegShape(u, b.bend);
            scratch_.lineTo({pa.x + (pb.x - pa.x) * u, plot.bottom() - std::clamp(level, 0.0f, 1.0f) * plot.height});
        }
    }
    const Point last = pointPosition(static_cast<std::uint32_t>(s->points.size() - 1));
    scratch_.lineTo({plot.right(), last.y});
    StrokeStyle curve;
    curve.width = 2.0f;
    curve.join = LineJoin::Round;
    curve.cap = LineCap::Round;
    painter.save();
    painter.clipRect(plot);
    painter.strokePath(scratch_, curve, enabled() ? accent : t.color(theme::kColorTextMuted));
    scratch_.lineTo({plot.right(), plot.bottom()});
    scratch_.lineTo({plot.x, plot.bottom()});
    scratch_.close();
    painter.fillPath(scratch_, accent.withAlpha(0.14f));
    painter.restore();
    // The bend handles, then the points (the selected one ringed).
    for (std::uint32_t i = 1; i < s->points.size(); ++i) {
        const bool active = (drag_ == Drag::Bend && dragPoint_ == i) || hoveredHandle_ == i;
        painter.fillCircle(handlePosition(i), kHandleRadius, active ? accent : t.color(theme::kColorTextMuted));
    }
    for (std::uint32_t i = 0; i < s->points.size(); ++i) {
        const Point p = pointPosition(i);
        const bool isSelected = selected_ == i;
        painter.fillCircle(p, kPointRadius, isSelected ? accent : t.color(theme::kColorText));
        if (isSelected) {
            StrokeStyle ring;
            ring.width = 1.5f;
            painter.strokeCircle(p, kPointRadius + 2.5f, ring, t.color(theme::kColorText));
        }
    }
}

void MsegGraph::paintOverlay(Painter& painter) {
    if (!focused()) {
        return;
    }
    StrokeStyle ring;
    ring.width = theme().metric(theme::kMetricFocusRing, 2.0f);
    const float radius = theme().metric(theme::kMetricRadius, 6.0f);
    painter.strokeRoundedRect({localBounds().inset(ring.width * 0.5f, ring.width * 0.5f), radius}, ring, theme().color(theme::kColorFocus));
}

bool MsegGraph::onPointer(const PointerEvent& event) {
    switch (event.kind) {
    case PointerKind::Down: {
        if (event.button != PointerButton::Primary || !enabled() || spec() == nullptr) {
            return false;
        }
        const std::optional<std::uint32_t> point = pointAt(event.position);
        if (event.clickCount >= 2) {
            drag_ = Drag::None;
            if (point.has_value()) {
                setSelectedPoint(point);
                static_cast<void>(removeSelected());
            } else if (plotRect().contains(event.position)) {
                static_cast<void>(addPointAt(event.position));
            }
            return true;
        }
        if (point.has_value()) {
            selectPoint(point);
            const mod::MsegPoint& p = spec()->points[*point];
            drag_ = Drag::Point;
            dragPoint_ = *point;
            dragStart_ = event.position;
            dragTime_ = p.time;
            dragLevel_ = p.level;
            dragLast_ = event.position;
            dragFine_ = event.modifiers.shift;
            dragChanged_ = false;
            return true;
        }
        if (const std::optional<std::uint32_t> handle = handleAt(event.position); handle.has_value()) {
            drag_ = Drag::Bend;
            dragPoint_ = *handle;
            dragStart_ = event.position;
            dragBend_ = spec()->points[*handle].bend;
            dragLast_ = event.position;
            dragFine_ = event.modifiers.shift;
            dragChanged_ = false;
            return true;
        }
        return plotRect().contains(event.position); // a press on the plot is the graph's, and focuses it
    }
    case PointerKind::Move: {
        if (drag_ == Drag::None) {
            const std::optional<std::uint32_t> handle = pointAt(event.position).has_value() ? std::nullopt : handleAt(event.position);
            if (handle != hoveredHandle_) {
                hoveredHandle_ = handle;
                requestPaint();
            }
            return false;
        }
        const mod::SourceSpec* s = spec();
        if (s == nullptr || dragPoint_ >= s->points.size()) {
            drag_ = Drag::None;
            return true;
        }
        if (event.modifiers.shift != dragFine_) {
            // Shift changed mid-drag: the drag re-anchors where the previous Move left the point, so
            // only the travel after the change takes the new factor. The point as it stands is that
            // Move's result already clamped by the surface (between its neighbours, level 0..1, bend
            // -1..1), so travel past a limit is not stored up as a dead zone.
            const mod::MsegPoint& p = s->points[dragPoint_];
            dragStart_ = dragLast_;
            dragTime_ = p.time;
            dragLevel_ = p.level;
            dragBend_ = p.bend;
            dragFine_ = event.modifiers.shift;
        }
        dragLast_ = event.position;
        const float fine = dragFine_ ? 0.25f : 1.0f;
        const Rect plot = plotRect();
        if (drag_ == Drag::Point) {
            const float time = dragTime_ + static_cast<float>(static_cast<double>((event.position.x - dragStart_.x) * fine / std::max(plot.width, 1.0f)) * span_);
            const float level = dragLevel_ + (dragStart_.y - event.position.y) * fine / std::max(plot.height, 1.0f);
            dragChanged_ = movePoint(dragPoint_, time, level) || dragChanged_;
        } else {
            // Up bulges the curve upwards whichever way the segment runs.
            const float direction = s->points[dragPoint_].level >= s->points[dragPoint_ - 1].level ? 1.0f : -1.0f;
            const float bend = dragBend_ + direction * (dragStart_.y - event.position.y) * fine / kBendPixels;
            dragChanged_ = bendSegment(dragPoint_, bend) || dragChanged_;
        }
        return true;
    }
    case PointerKind::Up: {
        if (event.button == PointerButton::Primary && drag_ != Drag::None) {
            endDrag();
            return true;
        }
        return false;
    }
    case PointerKind::Cancel: {
        endDrag();
        return true;
    }
    case PointerKind::Leave: {
        if (hoveredHandle_.has_value()) {
            hoveredHandle_ = std::nullopt;
            requestPaint();
        }
        return false;
    }
    default:
        return false;
    }
}

bool MsegGraph::onKey(const KeyEvent& event) {
    const mod::SourceSpec* s = spec();
    if (event.kind != KeyKind::Down || !enabled() || s == nullptr) {
        return false;
    }
    const auto count = static_cast<std::uint32_t>(s->points.size());
    switch (event.key) {
    case Key::Delete:
    case Key::Backspace:
        return removeSelected();
    case Key::Left:
        selectPoint(selected_.has_value() && *selected_ > 0 ? *selected_ - 1 : 0);
        return true;
    case Key::Right:
        selectPoint(selected_.has_value() ? std::min(*selected_ + 1, count - 1) : 0);
        return true;
    case Key::Up:
    case Key::Down: {
        if (!selected_.has_value()) {
            return false;
        }
        const float nudge = (event.key == Key::Up ? 1.0f : -1.0f) * (event.modifiers.shift ? 0.001f : 0.01f);
        const mod::MsegPoint& p = s->points[*selected_];
        if (movePoint(*selected_, p.time, p.level + nudge)) {
            commit("Moved");
        }
        return true;
    }
    default:
        return false;
    }
}

void MsegGraph::onHoverChanged(bool hovered) {
    if (!hovered && hoveredHandle_.has_value()) {
        hoveredHandle_ = std::nullopt;
        requestPaint();
    }
}

void MsegGraph::describe(SemanticNode& node) const {
    node.role = SemanticRole::Group;
    node.name = "MSEG";
    node.focusable = true;
    if (const mod::SourceSpec* s = spec()) {
        node.value = std::to_string(s->points.size()) + " points";
    }
}

// ---- MsegEditor ---------------------------------------------------------------------------------

MsegEditor::MsegEditor(mod::MatrixSurface& surface) : surface_(&surface) {
    setId("mseg-editor");
    LayoutStyle ps;
    ps.direction = FlexDirection::Column;
    ps.alignItems = Align::Stretch;
    ps.padding = Edges::uniform(10.0f);
    ps.gap = 8.0f;
    setLayout(ps);
    layoutStyle().width = kWidth;
    layoutStyle().height = kHeight;

    Element& header = emplace<Element>();
    header.layoutStyle().alignItems = Align::Center;
    header.layoutStyle().gap = 8.0f;
    title_ = &header.emplace<Label>("MSEG", theme::kFontTitle);
    readout_ = &header.emplace<Label>(std::string(), theme::kFontSmall, theme::kColorTextMuted);
    readout_->layoutStyle().grow = 1.0f;
    readout_->layoutStyle().minWidth = 10.0f;
    readout_->setAlign(TextAlign::End);

    graph_ = &emplace<MsegGraph>(surface);
    graph_->setId("mseg-graph");

    Element& controls = emplace<Element>();
    controls.layoutStyle().alignItems = Align::Center;
    controls.layoutStyle().gap = 8.0f;
    sustain_ = &controls.emplace<Toggle>("Sustain");
    loopStart_ = &controls.emplace<Toggle>("Loop start");
    loopEnd_ = &controls.emplace<Toggle>("Loop end");
    fromLevel_ = &controls.emplace<Toggle>("From level", true);
    remove_ = &controls.emplace<Button>("Remove");
    status_ = &controls.emplace<Label>(std::string(), theme::kFontSmall, theme::kColorTextMuted);
    status_->layoutStyle().grow = 1.0f;
    status_->layoutStyle().minWidth = 10.0f;
    status_->setAlign(TextAlign::End);

    graph_->setOnSelect([this](std::optional<std::uint32_t>) { reflect(); });
    graph_->setOnCommit([this](std::string_view what, const base::Status& status) {
        report(what, status);
        reflect();
    });
    sustain_->setOnChange([this](bool) {
        if (!reflecting_) {
            toggleSustain();
        }
    });
    loopStart_->setOnChange([this](bool) {
        if (!reflecting_) {
            toggleLoopStart();
        }
    });
    loopEnd_->setOnChange([this](bool) {
        if (!reflecting_) {
            toggleLoopEnd();
        }
    });
    fromLevel_->setOnChange([this](bool on) {
        if (!reflecting_) {
            setReleaseFromLevel(on);
        }
    });
    remove_->setOnClick([this] { static_cast<void>(graph_->removeSelected()); });
    reflect();
}

void MsegEditor::setSource(std::optional<std::uint32_t> source) {
    graph_->setSource(source);
    status_->setText(std::string());
    refresh();
}

void MsegEditor::refresh() {
    graph_->refresh();
    const mod::SourceSpec* s = graph_->spec();
    std::string title = "MSEG";
    if (s != nullptr && !s->name.empty()) {
        title += ": " + s->name;
    }
    title_->setText(title);
    reflect();
}

void MsegEditor::detachSurface() noexcept {
    surface_ = nullptr;
    graph_->detachSurface();
}

void MsegEditor::reflect() {
    const mod::SourceSpec* s = graph_->spec();
    const std::optional<std::uint32_t> selected = graph_->selectedPoint();
    const bool havePoint = s != nullptr && selected.has_value() && *selected < s->points.size();
    const auto index = havePoint ? static_cast<std::int32_t>(*selected) : -1;
    reflecting_ = true;
    sustain_->setEnabled(havePoint);
    loopStart_->setEnabled(havePoint);
    loopEnd_->setEnabled(havePoint);
    fromLevel_->setEnabled(s != nullptr);
    remove_->setEnabled(havePoint && *selected > 0 && s->points.size() > 2);
    sustain_->setChecked(havePoint && s->sustainPoint == index);
    loopStart_->setChecked(havePoint && s->loopStart == index && s->loopEnd > s->loopStart);
    loopEnd_->setChecked(havePoint && s->loopEnd == index && s->loopEnd > s->loopStart);
    fromLevel_->setChecked(s != nullptr && s->releaseFromLevel);
    reflecting_ = false;
    if (havePoint) {
        const mod::MsegPoint& p = s->points[*selected];
        char text[96];
        std::snprintf(text, sizeof(text), "Point %u: %.3f s, %.0f %%, bend %+.2f", *selected + 1, static_cast<double>(p.time),
                      static_cast<double>(p.level) * 100.0, static_cast<double>(p.bend));
        readout_->setText(text);
    } else if (s != nullptr) {
        char text[64];
        std::snprintf(text, sizeof(text), "%zu points, %.3f s", s->points.size(), static_cast<double>(s->points.back().time));
        readout_->setText(text);
    } else {
        readout_->setText("No MSEG source");
    }
}

void MsegEditor::report(std::string_view what, const base::Status& status) {
    status_->setText(status.ok() ? std::string(what) : std::string(status.error().message));
}

void MsegEditor::toggleSustain() {
    const mod::SourceSpec* s = graph_->spec();
    const std::optional<std::uint32_t> selected = graph_->selectedPoint();
    if (s == nullptr || !selected.has_value() || surface_ == nullptr) {
        return;
    }
    const auto index = static_cast<std::int32_t>(*selected);
    if (surface_->setMsegSustain(*graph_->source(), s->sustainPoint == index ? -1 : index)) {
        graph_->commit(s->sustainPoint == index ? "Sustain" : "No sustain");
    }
}

void MsegEditor::toggleLoopStart() {
    const mod::SourceSpec* s = graph_->spec();
    const std::optional<std::uint32_t> selected = graph_->selectedPoint();
    if (s == nullptr || !selected.has_value() || surface_ == nullptr) {
        return;
    }
    const auto index = static_cast<std::int32_t>(*selected);
    const auto count = static_cast<std::int32_t>(s->points.size());
    const bool looping = s->loopStart >= 0 && s->loopEnd > s->loopStart;
    bool ok;
    if (looping && s->loopStart == index) {
        ok = surface_->setMsegLoop(*graph_->source(), -1, -1);
    } else {
        const std::int32_t end = looping && s->loopEnd > index ? s->loopEnd : index + 1;
        ok = end < count && surface_->setMsegLoop(*graph_->source(), index, end);
    }
    if (ok) {
        graph_->commit("Loop");
    } else {
        reflect();
    }
}

void MsegEditor::toggleLoopEnd() {
    const mod::SourceSpec* s = graph_->spec();
    const std::optional<std::uint32_t> selected = graph_->selectedPoint();
    if (s == nullptr || !selected.has_value() || surface_ == nullptr) {
        return;
    }
    const auto index = static_cast<std::int32_t>(*selected);
    const bool looping = s->loopStart >= 0 && s->loopEnd > s->loopStart;
    bool ok;
    if (looping && s->loopEnd == index) {
        ok = surface_->setMsegLoop(*graph_->source(), -1, -1);
    } else {
        const std::int32_t start = looping && s->loopStart < index ? s->loopStart : index - 1;
        ok = start >= 0 && surface_->setMsegLoop(*graph_->source(), start, index);
    }
    if (ok) {
        graph_->commit("Loop");
    } else {
        reflect();
    }
}

void MsegEditor::setReleaseFromLevel(bool fromLevel) {
    if (surface_ == nullptr || !graph_->source().has_value()) {
        return;
    }
    if (surface_->setMsegReleaseFromLevel(*graph_->source(), fromLevel)) {
        graph_->commit(fromLevel ? "Release from level" : "Release from point");
    }
}

void MsegEditor::describe(SemanticNode& node) const {
    node.role = SemanticRole::Group;
    node.name = "MSEG editor";
}

} // namespace keel::ui
