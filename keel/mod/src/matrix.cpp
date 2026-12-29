#include <keel/mod/matrix.hpp>

#include <keel/base/result.hpp>
#include <keel/params/spec.hpp>
#include <keel/state/tree.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace keel::mod {

namespace {

constexpr const char* kindName(SourceKind kind) noexcept {
    switch (kind) {
    case SourceKind::Lfo: return "lfo";
    case SourceKind::Envelope: return "envelope";
    case SourceKind::Random: return "random";
    case SourceKind::Macro: return "macro";
    case SourceKind::Controller: return "controller";
    case SourceKind::NoteValue: return "note";
    case SourceKind::Mseg: return "mseg";
    case SourceKind::Follower: return "follower";
    case SourceKind::Math: return "math";
    }
    return "lfo";
}

bool kindOf(std::string_view name, SourceKind& out) noexcept {
    for (SourceKind kind : {SourceKind::Lfo, SourceKind::Envelope, SourceKind::Random, SourceKind::Macro, SourceKind::Controller,
                            SourceKind::NoteValue, SourceKind::Mseg, SourceKind::Follower, SourceKind::Math}) {
        if (name == kindName(kind)) {
            out = kind;
            return true;
        }
    }
    return false;
}

template <class E>
[[nodiscard]] E enumFrom(std::int64_t value, E fallback, std::int64_t count) noexcept {
    return value >= 0 && value < count ? static_cast<E>(value) : fallback;
}

std::string key(std::uint32_t index) { return std::to_string(index); }

} // namespace

float msegLevel(const SourceSpec& spec, double time) noexcept {
    const std::vector<MsegPoint>& p = spec.points;
    const std::size_t n = p.size();
    if (n == 0) {
        return 0.0f;
    }
    if (time >= static_cast<double>(p[n - 1].time)) {
        return p[n - 1].level;
    }
    for (std::size_t i = 0; i + 1 < n; ++i) {
        const double t0 = static_cast<double>(p[i].time);
        const double t1 = static_cast<double>(p[i + 1].time);
        if (time < t1) {
            const float u = t1 > t0 ? static_cast<float>((time - t0) / (t1 - t0)) : 1.0f;
            return p[i].level + (p[i + 1].level - p[i].level) * msegShape(u, p[i + 1].bend);
        }
    }
    return p[n - 1].level;
}

namespace {

/// The checks a source of the new kinds must pass, at add time and when loaded; `index` is the
/// source's own index (Math operands must lie below it).
[[nodiscard]] base::Status validateSource(const SourceSpec& s, std::uint32_t index, base::BaseError code) noexcept {
    switch (s.kind) {
    case SourceKind::Mseg: {
        const auto count = static_cast<std::int32_t>(s.points.size());
        if (count < 2 || count > static_cast<std::int32_t>(kMaxMsegPoints)) {
            return base::baseError(code, "an Mseg needs 2 to 32 points");
        }
        for (std::int32_t i = 0; i < count; ++i) {
            const MsegPoint& p = s.points[static_cast<std::size_t>(i)];
            const float previous = i == 0 ? 0.0f : s.points[static_cast<std::size_t>(i - 1)].time;
            if (!(p.time >= previous) || !std::isfinite(p.time) || !std::isfinite(p.level) || !std::isfinite(p.bend)) {
                return base::baseError(code, "Mseg points must be finite and in time order from 0");
            }
        }
        if (s.sustainPoint >= count || s.loopStart >= count || s.loopEnd >= count ||
            (s.loopStart >= 0 && s.loopEnd >= 0 && s.loopEnd < s.loopStart)) {
            return base::baseError(code, "Mseg sustain and loop points must name points, the loop in order");
        }
        break;
    }
    case SourceKind::Follower:
        if (!(s.followAttackMs >= 0.0f) || !(s.followReleaseMs >= 0.0f) || !(s.followFloorDb <= 0.0f)) {
            return base::baseError(code, "a Follower needs non-negative times and a floor at or below 0 dB");
        }
        break;
    case SourceKind::Math:
        if (s.operandA >= index || s.operandB >= index) {
            return base::baseError(code, "Math operands must be sources added before it");
        }
        break;
    default:
        break;
    }
    return {};
}

/// Everything a source is held to on its way into a matrix, whether addSource takes it or a load
/// appends it from the product's defaults: the scopes some kinds fix, the ranges, the checks above,
/// and a Math source's polarity from its operands. `earlier` is the list it joins.
[[nodiscard]] base::Status admitSource(SourceSpec& source, std::span<const SourceSpec> earlier) noexcept {
    if (source.kind == SourceKind::NoteValue) {
        source.scope = Scope::PerVoice; // note values only exist per voice
    }
    if (source.kind == SourceKind::Macro && source.macro >= kMacroCount) {
        return base::baseError(base::BaseError::InvalidArgument, "macro index out of range");
    }
    if (source.kind == SourceKind::Controller && source.controller >= kControllerCount) {
        return base::baseError(base::BaseError::InvalidArgument, "controller number out of range");
    }
    if (!(source.rateHz >= 0.0f) || !(source.beats > 0.0f)) {
        return base::baseError(base::BaseError::InvalidArgument, "a source rate must be finite and non-negative");
    }
    if (source.kind == SourceKind::Follower) {
        source.scope = Scope::Global; // fed once per block: there is one signal
    }
    KEEL_TRY(validateSource(source, static_cast<std::uint32_t>(earlier.size()), base::BaseError::InvalidArgument));
    if (source.kind == SourceKind::Math) {
        source.bipolarResult = sourceBipolar(earlier[source.operandA]) || sourceBipolar(earlier[source.operandB]);
    }
    return {};
}

} // namespace

float shape(float value, bool bipolar, Polarity polarity, Curve curve, float depth) noexcept {
    float v = value;
    if (polarity == Polarity::Unipolar && bipolar) {
        v = (v + 1.0f) * 0.5f;
    } else if (polarity == Polarity::Bipolar && !bipolar) {
        v = v * 2.0f - 1.0f;
    }
    switch (curve) {
    case Curve::Squared:
        v = v < 0.0f ? -(v * v) : v * v;
        break;
    case Curve::Cubed:
        v = v * v * v;
        break;
    case Curve::Linear:
    default:
        break;
    }
    return v * depth;
}

base::Result<std::uint32_t> Matrix::addSource(SourceSpec source) {
    if (sources_.size() >= kMaxSources) {
        return base::baseError(base::BaseError::Capacity, "the matrix has no room for another source");
    }
    KEEL_TRY(admitSource(source, sources_));
    sources_.push_back(std::move(source));
    sourceIds_.push_back(nextSourceId_++);
    ++revision_;
    return static_cast<std::uint32_t>(sources_.size() - 1);
}

bool Matrix::removeSource(std::uint32_t index) {
    if (index >= sources_.size()) {
        return false;
    }
    // The source goes, with the Math sources that read it (and theirs: operands precede their
    // source, so one forward pass finds them all); what remains is renumbered, operands and
    // connections alike.
    std::vector<bool> removed(sources_.size(), false);
    removed[index] = true;
    for (std::size_t i = index + 1; i < sources_.size(); ++i) {
        const SourceSpec& s = sources_[i];
        if (s.kind == SourceKind::Math && ((s.operandA < i && removed[s.operandA]) || (s.operandB < i && removed[s.operandB]))) {
            removed[i] = true;
        }
    }
    std::vector<std::uint32_t> remap(sources_.size(), 0);
    std::vector<SourceSpec> kept;
    std::vector<std::uint32_t> keptIds; // what remains keeps its identity (sourceIds)
    kept.reserve(sources_.size());
    keptIds.reserve(sources_.size());
    for (std::size_t i = 0; i < sources_.size(); ++i) {
        if (!removed[i]) {
            remap[i] = static_cast<std::uint32_t>(kept.size());
            kept.push_back(std::move(sources_[i]));
            keptIds.push_back(sourceIds_[i]);
        }
    }
    sourceIds_ = std::move(keptIds);
    for (SourceSpec& s : kept) {
        if (s.kind == SourceKind::Math) {
            s.operandA = s.operandA < remap.size() ? remap[s.operandA] : 0;
            s.operandB = s.operandB < remap.size() ? remap[s.operandB] : 0;
        }
    }
    sources_ = std::move(kept);
    for (std::size_t i = 0; i < connections_.size();) {
        const std::uint32_t source = connections_[i].source;
        if (source >= removed.size() || removed[source]) {
            connections_.erase(connections_.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            connections_[i].source = remap[source];
            ++i;
        }
    }
    ++revision_;
    return true;
}

base::Result<std::uint32_t> Matrix::addConnection(Connection connection) {
    if (connections_.size() >= kMaxConnections) {
        return base::baseError(base::BaseError::Capacity, "the matrix has no room for another connection");
    }
    if (connection.source >= sources_.size()) {
        return base::baseError(base::BaseError::InvalidArgument, "the connection names no source");
    }
    if (!(connection.depth >= -1.0f && connection.depth <= 1.0f)) {
        return base::baseError(base::BaseError::InvalidArgument, "depth must be within -1..1");
    }
    if (!(connection.smoothingMs >= 0.0f)) {
        return base::baseError(base::BaseError::InvalidArgument, "smoothing must be non-negative");
    }
    connections_.push_back(connection);
    ++revision_;
    return static_cast<std::uint32_t>(connections_.size() - 1);
}

bool Matrix::removeConnection(std::uint32_t index) {
    if (index >= connections_.size()) {
        return false;
    }
    connections_.erase(connections_.begin() + static_cast<std::ptrdiff_t>(index));
    ++revision_;
    return true;
}

void Matrix::clear() {
    sources_.clear();
    sourceIds_.clear(); // a source added after this is a new one
    connections_.clear();
    ++revision_;
}

base::Result<std::unique_ptr<Plan>> Matrix::compile(const base::NonRealtime& nrt, const params::Table& table, const PlanConfig& config) const {
    static_cast<void>(nrt);
    if (!(config.sampleRate > 0.0) || config.controlInterval == 0) {
        return base::baseError(base::BaseError::InvalidArgument, "the plan needs a sample rate and a control interval");
    }
    auto plan = std::make_unique<Plan>();
    plan->config_ = config;
    plan->revision_ = revision_;
    plan->sources_ = sources_;
    plan->sourceIds_ = sourceIds_;
    for (std::uint32_t i = 0; i < plan->sources_.size(); ++i) {
        SourceSpec& s = plan->sources_[i];
        KEEL_TRY(validateSource(s, i, base::BaseError::InvalidArgument));
        if (s.kind == SourceKind::Math) {
            const SourceSpec& a = plan->sources_[s.operandA];
            const SourceSpec& b = plan->sources_[s.operandB];
            if (s.scope == Scope::Global && (a.scope == Scope::PerVoice || b.scope == Scope::PerVoice)) {
                return base::baseError(base::BaseError::InvalidArgument, "a global Math source cannot read a per-voice source");
            }
            s.bipolarResult = sourceBipolar(a) || sourceBipolar(b); // operands come first, so theirs are set
        }
    }
    plan->voiceDestinationOf_.assign(table.size(), Plan::kNone);
    const double ticksPerSecond = config.sampleRate / static_cast<double>(config.controlInterval);
    // One destination per (parameter, scope) that has at least one enabled connection, in
    // parameter order; the terms of a destination follow the connection order.
    for (Scope scope : {Scope::Global, Scope::PerVoice}) {
        for (std::uint32_t param = 0; param < table.size(); ++param) {
            Plan::Destination destination;
            destination.param = param;
            destination.firstTerm = static_cast<std::uint32_t>(plan->terms_.size());
            for (const Connection& c : connections_) {
                if (!c.enabled || c.destination != param || c.source >= sources_.size() || sources_[c.source].scope != scope) {
                    continue;
                }
                if (!params::hasFlag(table.at(param), params::Modulatable)) {
                    return base::baseError(base::BaseError::InvalidArgument, "a connection targets a parameter that is not Modulatable");
                }
                Plan::Term term;
                term.source = c.source;
                term.depth = c.depth;
                term.polarity = c.polarity;
                term.curve = c.curve;
                if (c.smoothingMs > 0.0f) {
                    const double ticks = static_cast<double>(c.smoothingMs) * 1.0e-3 * ticksPerSecond;
                    term.smoothCoefficient = ticks > 0.0 ? static_cast<float>(std::exp(-1.0 / ticks)) : 0.0f;
                }
                plan->terms_.push_back(term);
            }
            destination.termCount = static_cast<std::uint32_t>(plan->terms_.size()) - destination.firstTerm;
            if (destination.termCount == 0) {
                continue;
            }
            if (scope == Scope::Global) {
                plan->global_.push_back(destination);
            } else {
                plan->voiceDestinationOf_[param] = static_cast<std::uint32_t>(plan->voice_.size());
                plan->voice_.push_back(destination);
            }
        }
    }
    for (const Connection& c : connections_) {
        if (c.enabled && c.destination >= table.size()) {
            return base::baseError(base::BaseError::InvalidArgument, "a connection targets a parameter outside the table");
        }
    }
    return plan;
}

void Matrix::save(state::Tree& tree, const params::Table* table) const {
    state::Tree& sources = tree.child("sources");
    sources.clear();
    sources.set("count", static_cast<std::int64_t>(sources_.size()));
    for (std::uint32_t i = 0; i < sources_.size(); ++i) {
        const SourceSpec& s = sources_[i];
        state::Tree& t = sources.child(key(i));
        t.set("kind", kindName(s.kind));
        t.set("scope", static_cast<std::int64_t>(s.scope));
        t.set("name", s.name);
        t.set("shape", static_cast<std::int64_t>(s.shape));
        t.set("rateHz", static_cast<double>(s.rateHz));
        t.set("phase", static_cast<double>(s.phase));
        t.set("tempoSync", s.tempoSync);
        t.set("beats", static_cast<double>(s.beats));
        t.set("retrigger", s.retrigger);
        t.set("attack", static_cast<double>(s.attack));
        t.set("decay", static_cast<double>(s.decay));
        t.set("sustain", static_cast<double>(s.sustain));
        t.set("release", static_cast<double>(s.release));
        t.set("seed", static_cast<std::int64_t>(s.seed));
        t.set("macro", static_cast<std::int64_t>(s.macro));
        t.set("controller", static_cast<std::int64_t>(s.controller));
        t.set("noteValue", static_cast<std::int64_t>(s.noteValue));
        t.set("sustainPoint", static_cast<std::int64_t>(s.sustainPoint));
        t.set("loopStart", static_cast<std::int64_t>(s.loopStart));
        t.set("loopEnd", static_cast<std::int64_t>(s.loopEnd));
        t.set("releaseFromLevel", s.releaseFromLevel);
        t.set("followerMode", static_cast<std::int64_t>(s.followerMode));
        t.set("followAttackMs", static_cast<double>(s.followAttackMs));
        t.set("followReleaseMs", static_cast<double>(s.followReleaseMs));
        t.set("followFloorDb", static_cast<double>(s.followFloorDb));
        t.set("op", static_cast<std::int64_t>(s.op));
        t.set("operandA", static_cast<std::int64_t>(s.operandA));
        t.set("operandB", static_cast<std::int64_t>(s.operandB));
        state::Tree& points = t.child("points");
        points.clear();
        points.set("count", static_cast<std::int64_t>(s.points.size()));
        for (std::uint32_t p = 0; p < s.points.size(); ++p) {
            state::Tree& pt = points.child(key(p));
            pt.set("time", static_cast<double>(s.points[p].time));
            pt.set("level", static_cast<double>(s.points[p].level));
            pt.set("bend", static_cast<double>(s.points[p].bend));
        }
    }
    state::Tree& connections = tree.child("connections");
    connections.clear();
    connections.set("count", static_cast<std::int64_t>(connections_.size()));
    for (std::uint32_t i = 0; i < connections_.size(); ++i) {
        const Connection& c = connections_[i];
        state::Tree& t = connections.child(key(i));
        t.set("source", static_cast<std::int64_t>(c.source));
        t.set("destination", static_cast<std::int64_t>(c.destination));
        if (table != nullptr && c.destination < table->size()) {
            t.set("destinationId", std::string(table->at(c.destination).id.view()));
        }
        t.set("depth", static_cast<double>(c.depth));
        t.set("polarity", static_cast<std::int64_t>(c.polarity));
        t.set("curve", static_cast<std::int64_t>(c.curve));
        t.set("smoothingMs", static_cast<double>(c.smoothingMs));
        t.set("enabled", c.enabled);
    }
}

base::Status Matrix::load(const state::Tree& tree, const params::Table* table, std::span<const SourceSpec> defaults) {
    std::vector<SourceSpec> sources;
    std::vector<Connection> connections;
    if (const state::Tree* list = tree.findChild("sources"); list != nullptr) {
        const auto count = static_cast<std::uint32_t>(std::max<std::int64_t>(0, list->get<std::int64_t>("count", 0)));
        if (count > kMaxSources) {
            return base::baseError(base::BaseError::Corrupt, "too many modulation sources");
        }
        for (std::uint32_t i = 0; i < count; ++i) {
            const state::Tree* t = list->findChild(key(i));
            if (t == nullptr) {
                return base::baseError(base::BaseError::Corrupt, "a modulation source is missing");
            }
            SourceSpec s;
            if (!kindOf(t->get<std::string>("kind", "lfo"), s.kind)) {
                return base::baseError(base::BaseError::Corrupt, "unknown modulation source kind");
            }
            s.scope = enumFrom(t->get<std::int64_t>("scope", 0), Scope::Global, 2);
            s.name = t->get<std::string>("name", "");
            s.shape = enumFrom(t->get<std::int64_t>("shape", 0), LfoShape::Sine, 5);
            s.rateHz = static_cast<float>(t->get<double>("rateHz", 1.0));
            s.phase = static_cast<float>(t->get<double>("phase", 0.0));
            s.tempoSync = t->get<bool>("tempoSync", false);
            s.beats = static_cast<float>(t->get<double>("beats", 1.0));
            s.retrigger = t->get<bool>("retrigger", true);
            s.attack = static_cast<float>(t->get<double>("attack", 0.01));
            s.decay = static_cast<float>(t->get<double>("decay", 0.1));
            s.sustain = static_cast<float>(t->get<double>("sustain", 1.0));
            s.release = static_cast<float>(t->get<double>("release", 0.2));
            s.seed = static_cast<std::uint32_t>(std::max<std::int64_t>(0, t->get<std::int64_t>("seed", 0)));
            s.macro = static_cast<std::uint32_t>(std::max<std::int64_t>(0, t->get<std::int64_t>("macro", 0)));
            s.controller = static_cast<std::uint32_t>(std::max<std::int64_t>(0, t->get<std::int64_t>("controller", 1)));
            s.noteValue = enumFrom(t->get<std::int64_t>("noteValue", 0), NoteValue::Velocity, 10);
            s.sustainPoint = static_cast<std::int32_t>(std::clamp<std::int64_t>(t->get<std::int64_t>("sustainPoint", -1), -1, kMaxMsegPoints));
            s.loopStart = static_cast<std::int32_t>(std::clamp<std::int64_t>(t->get<std::int64_t>("loopStart", -1), -1, kMaxMsegPoints));
            s.loopEnd = static_cast<std::int32_t>(std::clamp<std::int64_t>(t->get<std::int64_t>("loopEnd", -1), -1, kMaxMsegPoints));
            s.releaseFromLevel = t->get<bool>("releaseFromLevel", true);
            s.followerMode = enumFrom(t->get<std::int64_t>("followerMode", 0), FollowerMode::Peak, 2);
            s.followAttackMs = static_cast<float>(t->get<double>("followAttackMs", 5.0));
            s.followReleaseMs = static_cast<float>(t->get<double>("followReleaseMs", 50.0));
            s.followFloorDb = static_cast<float>(t->get<double>("followFloorDb", -60.0));
            s.op = enumFrom(t->get<std::int64_t>("op", 2), MathOp::Multiply, 8);
            s.operandA = static_cast<std::uint32_t>(std::max<std::int64_t>(0, t->get<std::int64_t>("operandA", 0)));
            s.operandB = static_cast<std::uint32_t>(std::max<std::int64_t>(0, t->get<std::int64_t>("operandB", 0)));
            if (const state::Tree* points = t->findChild("points"); points != nullptr) {
                const auto pointCount = static_cast<std::uint32_t>(std::max<std::int64_t>(0, points->get<std::int64_t>("count", 0)));
                if (pointCount > kMaxMsegPoints) {
                    return base::baseError(base::BaseError::Corrupt, "too many Mseg points");
                }
                for (std::uint32_t p = 0; p < pointCount; ++p) {
                    const state::Tree* pt = points->findChild(key(p));
                    if (pt == nullptr) {
                        return base::baseError(base::BaseError::Corrupt, "an Mseg point is missing");
                    }
                    s.points.push_back(MsegPoint{static_cast<float>(pt->get<double>("time", 0.0)), static_cast<float>(pt->get<double>("level", 0.0)),
                                                 static_cast<float>(pt->get<double>("bend", 0.0))});
                }
            }
            if (s.kind == SourceKind::Follower) {
                s.scope = Scope::Global;
            }
            KEEL_TRY(validateSource(s, i, base::BaseError::Corrupt));
            if (s.kind == SourceKind::Math) {
                s.bipolarResult = sourceBipolar(sources[s.operandA]) || sourceBipolar(sources[s.operandB]);
            }
            if (s.kind == SourceKind::Macro && s.macro >= kMacroCount) {
                return base::baseError(base::BaseError::Corrupt, "macro index out of range");
            }
            if (s.kind == SourceKind::Controller && s.controller >= kControllerCount) {
                return base::baseError(base::BaseError::Corrupt, "controller number out of range");
            }
            if (!(s.rateHz >= 0.0f) || !(s.beats > 0.0f)) {
                return base::baseError(base::BaseError::Corrupt, "a source rate is not usable");
            }
            sources.push_back(std::move(s));
        }
    }
    // The sources the file does not carry come from the product's defaults (the header): a patch
    // written before a source existed gets it back at its default, whatever this matrix held before.
    for (std::size_t i = sources.size(); i < defaults.size(); ++i) {
        if (sources.size() >= kMaxSources) {
            return base::baseError(base::BaseError::InvalidArgument, "the defaults hold more sources than a matrix can");
        }
        SourceSpec s = defaults[i];
        KEEL_TRY(admitSource(s, sources));
        sources.push_back(std::move(s));
    }
    if (const state::Tree* list = tree.findChild("connections"); list != nullptr) {
        const auto count = static_cast<std::uint32_t>(std::max<std::int64_t>(0, list->get<std::int64_t>("count", 0)));
        if (count > kMaxConnections) {
            return base::baseError(base::BaseError::Corrupt, "too many modulation connections");
        }
        for (std::uint32_t i = 0; i < count; ++i) {
            const state::Tree* t = list->findChild(key(i));
            if (t == nullptr) {
                return base::baseError(base::BaseError::Corrupt, "a modulation connection is missing");
            }
            Connection c;
            c.source = static_cast<std::uint32_t>(std::max<std::int64_t>(0, t->get<std::int64_t>("source", 0)));
            c.destination = static_cast<std::uint32_t>(std::max<std::int64_t>(0, t->get<std::int64_t>("destination", 0)));
            // The id text is the identity of record: where the file carries one and the table knows
            // it, the ordinal that was written beside it is only a fallback for older files.
            if (table != nullptr) {
                const std::string named = t->get<std::string>("destinationId", std::string());
                if (!named.empty()) {
                    const std::optional<std::uint32_t> found = table->indexOf(named);
                    if (!found.has_value()) {
                        return base::baseError(base::BaseError::Corrupt,
                                               "a modulation connection names a parameter this product does not have");
                    }
                    c.destination = *found;
                }
            }
            c.depth = static_cast<float>(t->get<double>("depth", 0.5));
            c.polarity = enumFrom(t->get<std::int64_t>("polarity", 0), Polarity::Unipolar, 2);
            c.curve = enumFrom(t->get<std::int64_t>("curve", 0), Curve::Linear, 3);
            c.smoothingMs = static_cast<float>(t->get<double>("smoothingMs", 0.0));
            c.enabled = t->get<bool>("enabled", true);
            if (c.source >= sources.size() || !(c.depth >= -1.0f && c.depth <= 1.0f) || !(c.smoothingMs >= 0.0f)) {
                return base::baseError(base::BaseError::Corrupt, "a modulation connection is not usable");
            }
            connections.push_back(c);
        }
    }
    // The loaded list is by index, as the file's connections are: each index keeps its identity,
    // and an index past the old end is a new source.
    sourceIds_.resize(std::min(sourceIds_.size(), sources.size()));
    while (sourceIds_.size() < sources.size()) {
        sourceIds_.push_back(nextSourceId_++);
    }
    sources_ = std::move(sources);
    connections_ = std::move(connections);
    ++revision_;
    return {};
}

} // namespace keel::mod
