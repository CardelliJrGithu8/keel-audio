#include <keel/mod/surface.hpp>

#include <keel/params/spec.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace keel::mod {

MatrixSurface::MatrixSurface(Matrix& matrix, const params::Table& table, CommitHook commit)
    : matrix_(&matrix), table_(&table), commit_(std::move(commit)) {}

std::vector<MatrixSurface::SourceRow> MatrixSurface::sources() const {
    std::vector<SourceRow> rows;
    const std::span<const SourceSpec> specs = matrix_->sources();
    rows.reserve(specs.size());
    for (std::uint32_t i = 0; i < specs.size(); ++i) {
        const SourceSpec& s = specs[i];
        rows.push_back(SourceRow{i, s.name.empty() ? std::string(kindName(s.kind)) : s.name, kindName(s.kind), sourceBipolar(s), s.scope});
    }
    return rows;
}

std::vector<MatrixSurface::DestinationRow> MatrixSurface::destinations() const {
    std::vector<DestinationRow> rows;
    for (std::uint32_t p = 0; p < table_->size(); ++p) {
        const params::Spec& spec = table_->at(p);
        if (!params::hasFlag(spec, params::Modulatable)) {
            continue;
        }
        rows.push_back(DestinationRow{p, std::string(spec.name), std::string(table_->groupName(spec.group))});
    }
    return rows;
}

std::string MatrixSurface::sourceName(std::uint32_t source) const {
    const std::span<const SourceSpec> specs = matrix_->sources();
    if (source >= specs.size()) {
        return "?";
    }
    return specs[source].name.empty() ? std::string(kindName(specs[source].kind)) : specs[source].name;
}

std::string MatrixSurface::destinationName(std::uint32_t param) const {
    return param < table_->size() ? std::string(table_->at(param).name) : std::string("?");
}

MatrixSurface::ConnectionRow MatrixSurface::connectionRow(std::uint32_t index) const {
    ConnectionRow row;
    row.index = index;
    const Connection* c = connection(index);
    if (c == nullptr) {
        return row;
    }
    row.source = sourceName(c->source);
    row.destination = destinationName(c->destination);
    row.depth = formatDepth(c->depth);
    row.detail = std::string(polarityName(c->polarity)) + ", " + curveName(c->curve);
    if (c->smoothingMs > 0.0f) {
        char text[32];
        std::snprintf(text, sizeof(text), ", %.0f ms", static_cast<double>(c->smoothingMs));
        row.detail += text;
    }
    if (!c->enabled) {
        row.detail += ", off";
    }
    row.enabled = c->enabled;
    return row;
}

std::vector<MatrixSurface::ConnectionRow> MatrixSurface::connections() const {
    std::vector<ConnectionRow> rows;
    const std::size_t count = matrix_->connections().size();
    rows.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        rows.push_back(connectionRow(i));
    }
    return rows;
}

const Connection* MatrixSurface::connection(std::uint32_t index) const noexcept {
    const std::span<const Connection> all = matrix_->connections();
    return index < all.size() ? &all[index] : nullptr;
}

base::Result<std::uint32_t> MatrixSurface::connect(std::uint32_t source, std::uint32_t param, float depth) {
    if (param >= table_->size() || !params::hasFlag(table_->at(param), params::Modulatable)) {
        return base::baseError(base::BaseError::InvalidArgument, "the destination is not a Modulatable parameter");
    }
    if (!std::isfinite(depth)) {
        depth = 0.0f;
    }
    Connection c;
    c.source = source;
    c.destination = param;
    c.depth = std::clamp(depth, -1.0f, 1.0f);
    c.polarity = Polarity::Unipolar;
    c.curve = Curve::Linear;
    c.smoothingMs = 0.0f;
    c.enabled = true;
    return matrix_->addConnection(c);
}

bool MatrixSurface::disconnect(std::uint32_t connection) { return matrix_->removeConnection(connection); }

bool MatrixSurface::setDepth(std::uint32_t connection, float depth) {
    Connection* c = matrix_->connection(connection);
    if (c == nullptr || !std::isfinite(depth)) {
        return false;
    }
    c->depth = std::clamp(depth, -1.0f, 1.0f);
    return true;
}

bool MatrixSurface::setPolarity(std::uint32_t connection, Polarity polarity) {
    Connection* c = matrix_->connection(connection);
    if (c == nullptr) {
        return false;
    }
    c->polarity = polarity;
    return true;
}

bool MatrixSurface::setCurve(std::uint32_t connection, Curve curve) {
    Connection* c = matrix_->connection(connection);
    if (c == nullptr) {
        return false;
    }
    c->curve = curve;
    return true;
}

bool MatrixSurface::setSmoothing(std::uint32_t connection, float ms) {
    Connection* c = matrix_->connection(connection);
    if (c == nullptr || !(ms >= 0.0f)) {
        return false;
    }
    c->smoothingMs = ms;
    return true;
}

bool MatrixSurface::setEnabled(std::uint32_t connection, bool enabled) {
    Connection* c = matrix_->connection(connection);
    if (c == nullptr) {
        return false;
    }
    c->enabled = enabled;
    return true;
}

// ---- Mseg sources --------------------------------------------------------------------------------

SourceSpec* MatrixSurface::msegSpec(std::uint32_t source) noexcept {
    SourceSpec* spec = matrix_->source(source);
    return spec != nullptr && spec->kind == SourceKind::Mseg ? spec : nullptr;
}

const SourceSpec* MatrixSurface::mseg(std::uint32_t source) const noexcept {
    const std::span<const SourceSpec> specs = matrix_->sources();
    return source < specs.size() && specs[source].kind == SourceKind::Mseg ? &specs[source] : nullptr;
}

bool MatrixSurface::setMsegPoint(std::uint32_t source, std::uint32_t point, float time, float level, float bend) {
    SourceSpec* spec = msegSpec(source);
    if (spec == nullptr || point >= spec->points.size() || !std::isfinite(time) || !std::isfinite(level) || !std::isfinite(bend)) {
        return false;
    }
    std::vector<MsegPoint>& p = spec->points;
    const float earliest = point == 0 ? 0.0f : p[point - 1].time;
    const float latest = point + 1 < p.size() ? p[point + 1].time : std::numeric_limits<float>::max();
    p[point].time = point == 0 ? 0.0f : std::clamp(time, earliest, latest);
    p[point].level = std::clamp(level, 0.0f, 1.0f);
    p[point].bend = std::clamp(bend, -1.0f, 1.0f);
    return true;
}

base::Result<std::uint32_t> MatrixSurface::addMsegPoint(std::uint32_t source, float time, float level, float bend) {
    SourceSpec* spec = msegSpec(source);
    if (spec == nullptr) {
        return base::baseError(base::BaseError::InvalidArgument, "the source is not an Mseg");
    }
    if (!std::isfinite(time) || time < 0.0f || !std::isfinite(level) || !std::isfinite(bend)) {
        return base::baseError(base::BaseError::InvalidArgument, "an Mseg point needs a finite time from 0");
    }
    std::vector<MsegPoint>& p = spec->points;
    if (p.size() >= kMaxMsegPoints) {
        return base::baseError(base::BaseError::Capacity, "an Mseg holds 32 points");
    }
    std::uint32_t index = 0;
    while (index < p.size() && p[index].time <= time) {
        ++index;
    }
    p.insert(p.begin() + index, MsegPoint{time, std::clamp(level, 0.0f, 1.0f), std::clamp(bend, -1.0f, 1.0f)});
    const auto shift = [index](std::int32_t& marker) {
        if (marker >= static_cast<std::int32_t>(index)) {
            ++marker;
        }
    };
    shift(spec->sustainPoint);
    shift(spec->loopStart);
    shift(spec->loopEnd);
    return index;
}

bool MatrixSurface::removeMsegPoint(std::uint32_t source, std::uint32_t point) {
    SourceSpec* spec = msegSpec(source);
    if (spec == nullptr || point == 0 || point >= spec->points.size() || spec->points.size() <= 2) {
        return false;
    }
    spec->points.erase(spec->points.begin() + point);
    const auto removed = static_cast<std::int32_t>(point);
    if (spec->sustainPoint == removed) {
        spec->sustainPoint = -1;
    } else if (spec->sustainPoint > removed) {
        --spec->sustainPoint;
    }
    if (spec->loopStart == removed || spec->loopEnd == removed) {
        spec->loopStart = -1;
        spec->loopEnd = -1;
    } else {
        if (spec->loopStart > removed) {
            --spec->loopStart;
        }
        if (spec->loopEnd > removed) {
            --spec->loopEnd;
        }
    }
    return true;
}

bool MatrixSurface::setMsegSustain(std::uint32_t source, std::int32_t point) {
    SourceSpec* spec = msegSpec(source);
    if (spec == nullptr || point < -1 || point >= static_cast<std::int32_t>(spec->points.size())) {
        return false;
    }
    spec->sustainPoint = point;
    return true;
}

bool MatrixSurface::setMsegLoop(std::uint32_t source, std::int32_t start, std::int32_t end) {
    SourceSpec* spec = msegSpec(source);
    if (spec == nullptr) {
        return false;
    }
    const auto count = static_cast<std::int32_t>(spec->points.size());
    const bool none = start < 0 && end < 0;
    if (!none && !(start >= 0 && end > start && end < count)) {
        return false;
    }
    spec->loopStart = none ? -1 : start;
    spec->loopEnd = none ? -1 : end;
    return true;
}

bool MatrixSurface::setMsegReleaseFromLevel(std::uint32_t source, bool fromLevel) {
    SourceSpec* spec = msegSpec(source);
    if (spec == nullptr) {
        return false;
    }
    spec->releaseFromLevel = fromLevel;
    return true;
}

// ---- MIDI learn ----------------------------------------------------------------------------------

void MatrixSurface::setControllerWatch(ControllerWatch watch) { watch_ = std::move(watch); }

std::string MatrixSurface::controllerName(std::uint32_t number) {
    if (number == kControllerAfterTouch) {
        return "After-touch";
    }
    if (number == kControllerPitchBend) {
        return "Pitch bend";
    }
    return "CC " + std::to_string(number);
}

base::Status MatrixSurface::beginLearn(std::uint32_t param, float depth) {
    if (!watch_) {
        return base::baseError(base::BaseError::NotPrepared, "nothing is watching the controllers");
    }
    if (param >= table_->size() || !params::hasFlag(table_->at(param), params::Modulatable)) {
        return base::baseError(base::BaseError::InvalidArgument, "the destination is not a Modulatable parameter");
    }
    // Whatever moved before now belongs to the past: a knob nudged a minute ago must not bind the
    // moment learning starts, so the watch is drained once and its answer thrown away.
    std::uint32_t stale = 0;
    static_cast<void>(watch_(stale));
    learnParam_ = param;
    learnDepth_ = std::clamp(depth, -1.0f, 1.0f);
    learning_ = true;
    return {};
}

void MatrixSurface::cancelLearn() noexcept { learning_ = false; }

std::optional<std::uint32_t> MatrixSurface::pollLearn() {
    if (!learning_ || !watch_) {
        return std::nullopt;
    }
    std::uint32_t number = 0;
    if (!watch_(number) || number >= kControllerCount) {
        return std::nullopt;
    }
    learning_ = false;
    // One source per controller: binding the same wheel to a second parameter should not leave the
    // matrix with two identical sources, which would cost a plan slot and read as a duplicate in
    // every list the panel shows.
    std::uint32_t source = Matrix::kMaxSources;
    const std::span<const SourceSpec> sources = matrix_->sources();
    for (std::uint32_t i = 0; i < sources.size(); ++i) {
        if (sources[i].kind == SourceKind::Controller && sources[i].controller == number) {
            source = i;
            break;
        }
    }
    if (source == Matrix::kMaxSources) {
        const base::Result<std::uint32_t> added =
            matrix_->addSource(SourceSpec::controllerSource(controllerName(number), number));
        if (!added.ok()) {
            return std::nullopt;
        }
        source = added.value();
    }
    const base::Result<std::uint32_t> made = connect(source, learnParam_, learnDepth_);
    if (!made.ok()) {
        return std::nullopt;
    }
    static_cast<void>(commit());
    return made.value();
}

// ---- commit --------------------------------------------------------------------------------------

base::Status MatrixSurface::commit() {
    ++commits_;
    if (!commit_) {
        return base::baseError(base::BaseError::NotPrepared, "the matrix has no commit hook");
    }
    return commit_();
}

std::string MatrixSurface::formatDepth(float depth) {
    if (!std::isfinite(depth)) {
        return "?";
    }
    const int percent = static_cast<int>(std::lround(std::clamp(depth, -1.0f, 1.0f) * 100.0f));
    char text[16];
    if (percent == 0) {
        std::snprintf(text, sizeof(text), "0 %%");
    } else {
        std::snprintf(text, sizeof(text), "%+d %%", percent);
    }
    return text;
}

const char* MatrixSurface::kindName(SourceKind kind) noexcept {
    switch (kind) {
    case SourceKind::Lfo: return "LFO";
    case SourceKind::Envelope: return "Envelope";
    case SourceKind::Random: return "Random";
    case SourceKind::Macro: return "Macro";
    case SourceKind::Controller: return "Controller";
    case SourceKind::NoteValue: return "Note";
    case SourceKind::Mseg: return "MSEG";
    case SourceKind::Follower: return "Follower";
    case SourceKind::Math: return "Math";
    }
    return "Source";
}

const char* MatrixSurface::polarityName(Polarity polarity) noexcept {
    return polarity == Polarity::Bipolar ? "bipolar" : "unipolar";
}

const char* MatrixSurface::curveName(Curve curve) noexcept {
    switch (curve) {
    case Curve::Squared: return "squared";
    case Curve::Cubed: return "cubed";
    case Curve::Linear: break;
    }
    return "linear";
}

Curve MatrixSurface::nextCurve(Curve curve) noexcept {
    switch (curve) {
    case Curve::Linear: return Curve::Squared;
    case Curve::Squared: return Curve::Cubed;
    case Curve::Cubed: break;
    }
    return Curve::Linear;
}

} // namespace keel::mod
