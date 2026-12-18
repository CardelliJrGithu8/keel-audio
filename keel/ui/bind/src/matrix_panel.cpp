#include <keel/ui/bind/matrix_panel.hpp>

#include <keel/ui/core/scene.hpp>

#include <algorithm>
#include <string>

namespace keel::ui {

namespace {

[[nodiscard]] float normalizedDepth(float depth) noexcept { return std::clamp((depth + 1.0f) * 0.5f, 0.0f, 1.0f); }
[[nodiscard]] float depthOf(float normalized) noexcept { return std::clamp(normalized * 2.0f - 1.0f, -1.0f, 1.0f); }

/// A connection's list row: "source -> destination", the settings that are not the defaults in
/// parentheses, the depth as the detail; the controls below show the rest.
[[nodiscard]] ListRow connectionListRow(const mod::MatrixSurface& surface, std::uint32_t index) {
    const mod::MatrixSurface::ConnectionRow row = surface.connectionRow(index);
    std::string text = row.source + " -> " + row.destination;
    std::string flags;
    const auto add = [&flags](const char* part) { flags += (flags.empty() ? std::string() : std::string(", ")) + part; };
    if (const mod::Connection* c = surface.connection(index)) {
        if (c->polarity == mod::Polarity::Bipolar) {
            add("bipolar");
        }
        if (c->curve != mod::Curve::Linear) {
            add(mod::MatrixSurface::curveName(c->curve));
        }
        if (c->smoothingMs > 0.0f) {
            add("smoothed");
        }
        if (!c->enabled) {
            add("off");
        }
    }
    if (!flags.empty()) {
        text += " (" + flags + ")";
    }
    return ListRow{text, row.depth, false};
}

/// A source's list row: its name, with its scope and polarity as the detail.
[[nodiscard]] ListRow sourceListRow(const mod::MatrixSurface::SourceRow& source) {
    std::string detail = source.scope == mod::Scope::PerVoice ? "voice" : "";
    if (source.bipolar) {
        detail += detail.empty() ? "+/-" : " +/-";
    }
    return ListRow{source.name, detail, false};
}

} // namespace

MatrixPanel::MatrixPanel(mod::MatrixSurface& surface) : surface_(&surface) {
    setId("matrix-panel");
    LayoutStyle ps;
    ps.direction = FlexDirection::Column;
    ps.alignItems = Align::Stretch;
    ps.padding = Edges::uniform(10.0f);
    ps.gap = 6.0f;
    setLayout(ps);

    Element& header = emplace<Element>();
    header.layoutStyle().alignItems = Align::Center;
    header.layoutStyle().gap = 8.0f;
    header.emplace<Label>("Modulation", theme::kFontSmall, theme::kColorTextMuted);
    edit_ = &header.emplace<Button>("Edit MSEG");
    status_ = &header.emplace<Label>(std::string(), theme::kFontSmall, theme::kColorTextMuted);
    status_->layoutStyle().grow = 1.0f;
    status_->layoutStyle().minWidth = 10.0f;
    status_->setAlign(TextAlign::End);

    Element& lists = emplace<Element>();
    lists.layoutStyle().alignItems = Align::Stretch;
    lists.layoutStyle().gap = 8.0f;
    lists.layoutStyle().height = kListHeight;
    sources_ = &lists.emplace<ListView>();
    sources_->setId("matrix-sources");
    sources_->setAccessibleName("Sources");
    sources_->layoutStyle().width = kSourceWidth + 30.0f;
    destinations_ = &lists.emplace<ListView>();
    destinations_->setId("matrix-destinations");
    destinations_->setAccessibleName("Destinations");
    destinations_->layoutStyle().width = kSourceWidth;
    connections_ = &lists.emplace<ListView>();
    connections_->setId("matrix-connections");
    connections_->setAccessibleName("Connections");
    connections_->layoutStyle().grow = 1.0f;

    Element& edit = emplace<Element>();
    edit.layoutStyle().alignItems = Align::Center;
    edit.layoutStyle().gap = 8.0f;
    connect_ = &edit.emplace<Button>("Connect");
    learn_ = &edit.emplace<Button>("Learn");
    depth_ = &edit.emplace<Slider>();
    depth_->setTitle("Depth");
    depth_->layoutStyle().grow = 1.0f;
    depth_->layoutStyle().minWidth = 80.0f;
    depth_->setDefaultValue(0.75f);
    // Depth runs -1..+1, so the fill starts at the middle: a zero depth shows as no fill rather than
    // a half-full bar that looks like a positive depth, and a negative one fills leftward.
    depth_->setOrigin(0.5f);
    depth_->setFormatter([](float normalized) { return mod::MatrixSurface::formatDepth(depthOf(normalized)); });
    bipolar_ = &edit.emplace<Toggle>("Bipolar");
    curve_ = &edit.emplace<Button>("linear");
    enabled_ = &edit.emplace<Toggle>("On", true);
    remove_ = &edit.emplace<Button>("Remove");
    edit_->setTooltip("Edit the selected MSEG source");
    connect_->setTooltip("Connect the selected source to the selected destination");
    learn_->setTooltip("Bind the selected destination to the next controller you move");
    depth_->setTooltip("Depth of the selected connection");
    bipolar_->setTooltip("A bipolar connection swings both ways around the parameter's value");
    curve_->setTooltip("The connection's curve: linear, squared or cubed");
    enabled_->setTooltip("A connection that is off stays in the matrix and adds nothing");
    remove_->setTooltip("Remove the selected connection (Delete)");

    sources_->setOnSelect([this](std::optional<std::size_t>) { selectionChanged(); });
    destinations_->setOnSelect([this](std::optional<std::size_t>) { selectionChanged(); });
    destinations_->setOnActivate([this](std::size_t) { connectSelected(); });
    connections_->setOnSelect([this](std::optional<std::size_t>) { selectionChanged(); });
    connect_->setOnClick([this] { connectSelected(); });
    learn_->setOnClick([this] { learnSelected(); });
    remove_->setOnClick([this] { removeSelected(); });
    curve_->setOnClick([this] { cycleCurve(); });
    edit_->setOnClick([this] { editSelectedSource(); });
    depth_->setOnChange([this](float normalized) { depthChanged(normalized); });
    depth_->setOnGestureEnd([this] {
        if (selectedConnection().has_value()) {
            commit("Depth");
        }
    });
    bipolar_->setOnChange([this](bool on) {
        if (reflecting_) {
            return;
        }
        const bool opened = beginStep(on ? "Bipolar" : "Unipolar");
        if (const std::optional<std::uint32_t> c = selectedConnection(); c.has_value() && surface_->setPolarity(*c, on ? mod::Polarity::Bipolar : mod::Polarity::Unipolar)) {
            commit(on ? "Bipolar" : "Unipolar");
        } else {
            refuseStep(opened);
        }
    });
    enabled_->setOnChange([this](bool on) {
        if (reflecting_) {
            return;
        }
        const bool opened = beginStep(on ? "On" : "Off");
        if (const std::optional<std::uint32_t> c = selectedConnection(); c.has_value() && surface_->setEnabled(*c, on)) {
            commit(on ? "On" : "Off");
        } else {
            refuseStep(opened);
        }
    });
    refresh();
}

// ---- rows --------------------------------------------------------------------------------------

std::optional<std::uint32_t> MatrixPanel::selectedSource() const noexcept {
    const std::optional<std::size_t> row = sources_->selected();
    return row.has_value() && *row < surface_->matrix().sources().size() ? std::optional<std::uint32_t>(static_cast<std::uint32_t>(*row)) : std::nullopt;
}

std::optional<std::uint32_t> MatrixPanel::selectedDestination() const noexcept {
    const std::optional<std::size_t> row = destinations_->selected();
    return row.has_value() && *row < destinationRows_.size() ? std::optional<std::uint32_t>(destinationRows_[*row]) : std::nullopt;
}

std::optional<std::uint32_t> MatrixPanel::selectedConnection() const noexcept {
    const std::optional<std::size_t> row = connections_->selected();
    return row.has_value() && *row < surface_->matrix().connections().size() ? std::optional<std::uint32_t>(static_cast<std::uint32_t>(*row)) : std::nullopt;
}

void MatrixPanel::refresh() {
    const std::optional<std::size_t> keepSource = sources_->selected();
    const std::optional<std::size_t> keepDestination = destinations_->selected();
    const std::optional<std::size_t> keepConnection = connections_->selected();
    std::vector<ListRow> sourceRows;
    for (const mod::MatrixSurface::SourceRow& s : surface_->sources()) {
        sourceRows.push_back(sourceListRow(s));
    }
    std::vector<ListRow> destinationRows;
    destinationRows_.clear();
    for (const mod::MatrixSurface::DestinationRow& d : surface_->destinations()) {
        destinationRows.push_back(ListRow{d.name, d.group, false});
        destinationRows_.push_back(d.param);
    }
    std::vector<ListRow> connectionRows;
    const std::size_t total = surface_->matrix().connections().size();
    for (std::uint32_t i = 0; i < total; ++i) {
        connectionRows.push_back(connectionListRow(*surface_, i));
    }
    const std::size_t sourceCount = sourceRows.size();
    const std::size_t destinationCount = destinationRows.size();
    const std::size_t connectionCount = connectionRows.size();
    sources_->setRows(std::move(sourceRows));
    destinations_->setRows(std::move(destinationRows));
    connections_->setRows(std::move(connectionRows));
    sources_->setSelected(keepSource.has_value() && *keepSource < sourceCount ? keepSource : std::nullopt);
    destinations_->setSelected(keepDestination.has_value() && *keepDestination < destinationCount ? keepDestination : std::nullopt);
    connections_->setSelected(keepConnection.has_value() && *keepConnection < connectionCount ? keepConnection : std::nullopt);
    selectionChanged();
}

void MatrixPanel::selectionChanged() {
    connect_->setEnabled(selectedSource().has_value() && selectedDestination().has_value());
    const std::optional<std::uint32_t> source = selectedSource();
    edit_->setEnabled(source.has_value() && surface_->mseg(*source) != nullptr);
    const std::optional<std::uint32_t> selected = selectedConnection();
    const mod::Connection* c = selected.has_value() ? surface_->connection(*selected) : nullptr;
    const bool editable = c != nullptr;
    depth_->setEnabled(editable);
    bipolar_->setEnabled(editable);
    curve_->setEnabled(editable);
    enabled_->setEnabled(editable);
    remove_->setEnabled(editable);
    reflecting_ = true;
    if (c != nullptr) {
        if (!depth_->gestureActive()) {
            depth_->setValue(normalizedDepth(c->depth));
        }
        bipolar_->setChecked(c->polarity == mod::Polarity::Bipolar);
        enabled_->setChecked(c->enabled);
        curve_->setText(mod::MatrixSurface::curveName(c->curve));
    } else {
        depth_->setValue(0.75f);
        bipolar_->setChecked(false);
        enabled_->setChecked(true);
        curve_->setText("linear");
    }
    reflecting_ = false;
}

// ---- actions -----------------------------------------------------------------------------------

void MatrixPanel::learnSelected() {
    // A second press stops listening, which is the only way out for somebody who started by
    // mistake and has no controller to move.
    if (surface_->learning()) {
        surface_->cancelLearn();
        setAnimating(false);
        learn_->setText("Learn");
        status_->setText("Stopped listening");
        return;
    }
    const std::optional<std::uint32_t> destination = selectedDestination();
    if (!destination.has_value()) {
        status_->setText("Select a destination");
        return;
    }
    const base::Status started = surface_->beginLearn(*destination);
    if (!started.ok()) {
        report(started, "");
        return;
    }
    learn_->setText("Listening");
    status_->setText("Move a controller");
    setAnimating(true); // so the scene ticks us until something moves
}

void MatrixPanel::tick(double now, double dt) {
    static_cast<void>(now);
    static_cast<void>(dt);
    pollLearn();
}

void MatrixPanel::pollLearn() {
    if (!surface_->learning()) {
        setAnimating(false);
        return;
    }
    const std::optional<std::uint32_t> made = surface_->pollLearn();
    if (!made.has_value()) {
        return;
    }
    setAnimating(false);
    // The surface committed for us, so this is only the panel catching up with what it did.
    learn_->setText("Learn");
    refresh();
    connections_->setSelected(*made);
    selectionChanged();
    status_->setText("Learnt");
}

void MatrixPanel::connectSelected() {
    const std::optional<std::uint32_t> source = selectedSource();
    const std::optional<std::uint32_t> destination = selectedDestination();
    if (!source.has_value() || !destination.has_value()) {
        status_->setText("Select a source and a destination");
        return;
    }
    const bool opened = beginStep("Connected");
    const base::Result<std::uint32_t> added = surface_->connect(*source, *destination);
    if (!added.ok()) {
        refuseStep(opened);
        report(added.status(), "");
        return;
    }
    refresh();
    connections_->setSelected(added.value());
    selectionChanged();
    commit("Connected");
}

void MatrixPanel::removeSelected() {
    const std::optional<std::uint32_t> selected = selectedConnection();
    const bool opened = beginStep("Removed");
    if (!selected.has_value() || !surface_->disconnect(*selected)) {
        refuseStep(opened);
        return;
    }
    refresh();
    commit("Removed");
}

void MatrixPanel::cycleCurve() {
    const std::optional<std::uint32_t> selected = selectedConnection();
    const mod::Connection* c = selected.has_value() ? surface_->connection(*selected) : nullptr;
    if (c == nullptr) {
        return;
    }
    const mod::Curve next = mod::MatrixSurface::nextCurve(c->curve);
    const bool opened = beginStep(mod::MatrixSurface::curveName(next));
    if (surface_->setCurve(*selected, next)) {
        commit(mod::MatrixSurface::curveName(next));
    } else {
        refuseStep(opened);
    }
}

void MatrixPanel::editSelectedSource() {
    const std::optional<std::uint32_t> source = selectedSource();
    if (!source.has_value() || surface_->mseg(*source) == nullptr) {
        status_->setText("Select an MSEG source");
        return;
    }
    Scene* s = scene();
    if (s == nullptr) {
        return;
    }
    if (sheet_ == nullptr) {
        // The sheet lives under the scene root so it covers the whole editor; it is created once
        // and shown and hidden after that (an element is never destroyed from inside its own
        // event).
        sheet_ = &s->root().emplace<Sheet>();
        sheet_->setContentSize({MsegEditor::kWidth + 24.0f, MsegEditor::kHeight + 24.0f});
        msegEditor_ = &sheet_->content().emplace<MsegEditor>(*surface_);
        msegEditor_->layoutStyle().grow = 1.0f;
        sheet_->setOnClose([this] {
            refresh();
            if (Scene* sc = scene()) {
                sc->setFocus(edit_);
            }
        });
        sheet_->setOnDetached([this] {
            sheet_ = nullptr;
            msegEditor_ = nullptr;
        });
    }
    msegEditor_->setSource(source);
    sheet_->open();
    s->setFocus(&msegEditor_->graph());
}

void MatrixPanel::closeMsegEditor() {
    if (sheet_ != nullptr) {
        sheet_->close();
    }
}

bool MatrixPanel::msegEditorOpen() const noexcept { return sheet_ != nullptr && sheet_->isOpen(); }

void MatrixPanel::onDetached() {
    if (sheet_ != nullptr) {
        // The surface goes with the panel's owner: the editor becomes inert until the root drops it.
        sheet_->setOnDetached({});
        sheet_->setOnClose({});
        sheet_->close();
        if (msegEditor_ != nullptr) {
            msegEditor_->detachSurface();
        }
        sheet_ = nullptr;
        msegEditor_ = nullptr;
    }
}

void MatrixPanel::depthChanged(float normalized) {
    if (reflecting_) {
        return;
    }
    const std::optional<std::uint32_t> selected = selectedConnection();
    const bool opened = beginStep("Depth");
    if (!selected.has_value() || !surface_->setDepth(*selected, depthOf(normalized))) {
        refuseStep(opened); // a bracket a drag opened earlier stays: its earlier changes are a step
        return;
    }
    // The row's text follows the drag; the plan is published when the gesture ends (or at once
    // for a change outside a gesture: keys, a set from a test).
    std::vector<ListRow> rows(connections_->rows().begin(), connections_->rows().end());
    if (*selected < rows.size()) {
        rows[*selected] = connectionListRow(*surface_, *selected);
        const std::optional<std::size_t> keep = connections_->selected();
        connections_->setRows(std::move(rows));
        connections_->setSelected(keep);
    }
    if (!depth_->gestureActive()) {
        commit("Depth");
    }
}

bool MatrixPanel::beginStep(std::string_view label) {
    if (history_ != nullptr && !pending_.active()) {
        pending_ = history_->edit(label);
        return true;
    }
    return false;
}

void MatrixPanel::refuseStep(bool opened) noexcept {
    if (opened) {
        pending_.abandon();
    }
}

void MatrixPanel::commit(std::string_view success) {
    const base::Status committed = surface_->commit();
    // The surface wrote the matrix before this was called, so the state changed whether or not the
    // plan was published; the bracket records nothing by itself when it truly did not.
    if (pending_.active()) {
        static_cast<void>(pending_.commit());
    }
    pending_.abandon();
    report(committed, success);
    // The rows carry the committed state (a row's detail changes with the polarity or curve).
    const std::optional<std::size_t> keep = connections_->selected();
    std::vector<ListRow> rows;
    const std::size_t total = surface_->matrix().connections().size();
    for (std::uint32_t i = 0; i < total; ++i) {
        rows.push_back(connectionListRow(*surface_, i));
    }
    connections_->setRows(std::move(rows));
    connections_->setSelected(keep);
    selectionChanged(); // the controls show the committed connection
}

void MatrixPanel::report(const base::Status& status, std::string_view success) {
    status_->setText(status.ok() ? std::string(success) : std::string(status.error().message));
}

bool MatrixPanel::onKey(const KeyEvent& event) {
    if (event.kind == KeyKind::Down && (event.key == Key::Delete || event.key == Key::Backspace) && connections_->focused()) {
        removeSelected();
        return true;
    }
    return Panel::onKey(event);
}

void MatrixPanel::describe(SemanticNode& node) const {
    node.role = SemanticRole::Group;
    node.name = "Modulation matrix";
}

} // namespace keel::ui
