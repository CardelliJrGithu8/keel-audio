#include <keel/params/value_store.hpp>

#include <keel/base/assert.hpp>
#include <keel/state/tree.hpp>

#include <bit>
#include <cstddef>
#include <limits>
#include <string_view>

namespace keel::params {
namespace {

/// A double read from a preset narrowed to float without undefined behaviour.
[[nodiscard]] float narrowToFloat(double stored) noexcept {
    if (!(stored == stored)) { // NaN
        return 0.0f;
    }
    constexpr double limit = static_cast<double>((std::numeric_limits<float>::max)());
    const double clamped = (stored > limit) ? limit : ((stored < -limit) ? -limit : stored);
    return static_cast<float>(clamped);
}

/// The legal plain value nearest `plain`: clamped, and snapped for a stepped mapping.
[[nodiscard]] float legalPlain(const Mapping& mapping, float plain) noexcept {
    return mapping.isStepped() ? mapping.plainOfStep(mapping.stepOfPlain(plain)) : mapping.clampPlain(plain);
}

} // namespace

// ---- LoadReport ---------------------------------------------------------------------------------

void ValueStore::LoadReport::clear() {
    applied = 0;
    missing = 0;
    clamped = 0;
    typeMismatches = 0;
    kept = 0;
    refused = 0;
    unknownKeys.clear();
    refusedKeys.clear();
}

// ---- Construction -------------------------------------------------------------------------------

ValueStore::ValueStore(const base::NonRealtime& nrt, const Table& table)
    : table_(&table), count_(table.size() < kMaxParams ? table.size() : kMaxParams) {
    static_cast<void>(nrt); // the token: construction allocates
    KEEL_ASSERT(table.size() <= kMaxParams);
    const std::size_t n = count_;
    values_ = std::make_unique<std::atomic<float>[]>(n);
    gestureDepth_ = std::make_unique<std::atomic<std::uint32_t>[]>(n);
    generation_ = std::make_unique<std::atomic<std::uint32_t>[]>(n);
    outgoing_ = std::make_unique<Outgoing[]>(n);
    beginsReported_.assign(n, 0u);
    beginOpen_.assign(n, 0u);
    pending_.assign(n, 0.0f);
    pendingDirty_.assign(n, 0);
    lastSeen_.assign(n, 0.0f);
    for (std::uint32_t i = 0; i < count_; ++i) {
        const float value = defaultPlainSnapped(table.at(i));
        values_[i].store(value, std::memory_order_relaxed);
        gestureDepth_[i].store(0, std::memory_order_relaxed);
        generation_[i].store(0, std::memory_order_relaxed);
        pending_[i] = value;
        lastSeen_[i] = value;
    }
}

ValueStore::ValueStore(const base::NonRealtime& nrt, const Table& table, std::uint32_t editQueueCapacity)
    : ValueStore(nrt, table) {
    static_cast<void>(editQueueCapacity); // deprecated: nothing queues any more
}

ValueStore::~ValueStore() = default;

// ---- Publication (seqlock writer) ---------------------------------------------------------------

void ValueStore::publishBegin() noexcept {
    // The odd store must become visible before the value stores: a release store orders what
    // precedes it, hence the explicit fence after it.
    sequence_.store(sequence_.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
}

void ValueStore::publishEnd() noexcept {
    sequence_.store(sequence_.load(std::memory_order_relaxed) + 1u, std::memory_order_release);
}

bool ValueStore::copyValuesIfChanged(float* out, std::uint32_t& lastSequence, std::uint32_t& loads) const noexcept {
    // One attempt, no retry: a spin would be bounded by another thread's behaviour (RS-6). Losing
    // the race leaves the previous values in force for this block, which also makes a batch atomic.
    const std::uint32_t started = sequence_.load(std::memory_order_acquire);
    if ((started & 1u) != 0u || started == lastSequence) {
        return false;
    }
    for (std::uint32_t i = 0; i < count_; ++i) {
        out[i] = values_[i].load(std::memory_order_relaxed);
    }
    const std::uint32_t published = loads_.load(std::memory_order_relaxed); // under the same seqlock
    std::atomic_thread_fence(std::memory_order_acquire);
    if (sequence_.load(std::memory_order_relaxed) != started) {
        return false;
    }
    lastSequence = started;
    loads = published;
    return true;
}

// ---- Control role -------------------------------------------------------------------------------

void ValueStore::store(std::uint32_t param, float plain, EditSource source, EditFlags flags, bool queue) {
    KEEL_ASSERT(param < count_ && "ValueStore: parameter index out of range");
    if (param >= count_) {
        return;
    }
    const float value = legalPlain(table_->at(param).mapping, plain);
    pending_[param] = value;
    if (batchDepth_ == 0) {
        publishBegin();
        values_[param].store(value, std::memory_order_relaxed);
        publishEnd();
    } else {
        pendingDirty_[param] = 1;
    }
    const std::uint32_t generation = generation_[param].fetch_add(1u, std::memory_order_relaxed) + 1u;
    lastSeen_[param] = value;
    if (queue) {
        Outgoing& out = outgoing_[param];
        out.plain.store(value, std::memory_order_relaxed);
        out.generation.store(generation, std::memory_order_relaxed);
        // Release: a drain that takes these flags sees the value written before them.
        out.flags.store(kOutgoingValue | (flags.doNotRecord ? kOutgoingDoNotRecord : 0u), std::memory_order_release);
        markOutgoing(param);
    }
    notify(param, value, source);
}

void ValueStore::set(std::uint32_t param, float plain, EditFlags flags) {
    store(param, plain, EditSource::Control, flags, true);
}

void ValueStore::setFromHost(std::uint32_t param, float plain) {
    store(param, plain, EditSource::Host, EditFlags{}, false);
}

void ValueStore::setNormalized(std::uint32_t param, float normalized, EditFlags flags) {
    KEEL_ASSERT(param < count_ && "ValueStore::setNormalized index out of range");
    if (param >= count_) {
        return;
    }
    set(param, table_->at(param).mapping.toPlain(normalized), flags);
}

float ValueStore::get(std::uint32_t param) const noexcept {
    KEEL_ASSERT(param < count_ && "ValueStore::get index out of range");
    if (param >= count_) {
        return 0.0f;
    }
    if (pendingDirty_[param] != 0) {
        return pending_[param];
    }
    return values_[param].load(std::memory_order_relaxed);
}

float ValueStore::getNormalized(std::uint32_t param) const noexcept {
    if (param >= count_) {
        return 0.0f;
    }
    return table_->at(param).mapping.toNormalized(get(param));
}

void ValueStore::beginGesture(std::uint32_t param, EditFlags flags) {
    if (param >= count_) {
        return;
    }
    static_cast<void>(flags); // no host's gesture event carries a do-not-record flag
    const std::uint32_t depth = gestureDepth_[param].fetch_add(1u, std::memory_order_relaxed);
    outgoing_[param].begins.fetch_add(1u, std::memory_order_release);
    markOutgoing(param);
    if (depth == 0) {
        notifyGesture(param, true);
    }
}

void ValueStore::endGesture(std::uint32_t param, EditFlags flags) {
    if (param >= count_ || gestureDepth_[param].load(std::memory_order_relaxed) == 0) {
        return; // unbalanced: ignored, not fatal
    }
    static_cast<void>(flags);
    const std::uint32_t depth = gestureDepth_[param].fetch_sub(1u, std::memory_order_relaxed);
    outgoing_[param].ends.fetch_add(1u, std::memory_order_release);
    markOutgoing(param);
    if (depth == 1) {
        notifyGesture(param, false);
    }
}

bool ValueStore::gestureActive(std::uint32_t param) const noexcept {
    return param < count_ && gestureDepth_[param].load(std::memory_order_relaxed) != 0;
}

void ValueStore::beginBatch() noexcept {
    if (batchDepth_ == 0) {
        publishBegin();
    }
    ++batchDepth_;
}

void ValueStore::endBatch() noexcept {
    if (batchDepth_ == 0) {
        return;
    }
    --batchDepth_;
    if (batchDepth_ != 0) {
        return;
    }
    for (std::uint32_t i = 0; i < count_; ++i) {
        if (pendingDirty_[i] != 0) {
            values_[i].store(pending_[i], std::memory_order_relaxed);
            pendingDirty_[i] = 0;
        }
    }
    if (loadMarked_) {
        // Inside the odd window with the values it counts, so the seqlock reader takes both in one
        // attempt; and after them with release, so Pipeline::reset(), which reads the count first
        // outside the seqlock, never sees a count ahead of its values.
        loads_.store(loads_.load(std::memory_order_relaxed) + 1u, std::memory_order_release);
        loadMarked_ = false;
    }
    publishEnd();
}

void ValueStore::markLoad() noexcept {
    if (batchDepth_ > 0) {
        loadMarked_ = true;
    }
}

void ValueStore::cancelBatch() {
    if (batchDepth_ == 0) {
        return;
    }
    loadMarked_ = false; // nothing the batch held is published, so no load reached the audio side
    // First put every written value back without telling anyone, then tell listeners while the
    // batch is still open: a listener that sets a parameter from its notification writes into the
    // batch, and endBatch() below publishes that write as it would any other. Mark 2 tells the
    // second pass which values it restored; a listener's own write sets the mark back to 1.
    for (std::uint32_t i = 0; i < count_; ++i) {
        if (pendingDirty_[i] != 0) {
            pending_[i] = values_[i].load(std::memory_order_relaxed);
            pendingDirty_[i] = 2;
        }
    }
    for (std::uint32_t i = 0; i < count_; ++i) {
        if (pendingDirty_[i] != 2) {
            continue;
        }
        pendingDirty_[i] = 0;
        const float held = pending_[i];
        generation_[i].fetch_add(1u, std::memory_order_relaxed);
        lastSeen_[i] = held;
        notify(i, held, EditSource::Preset);
    }
    endBatch();
}

void ValueStore::resetToDefaults(std::uint32_t keep) {
    beginBatch();
    for (std::uint32_t i = 0; i < count_; ++i) {
        if ((table_->at(i).flags & keep) != 0) {
            continue;
        }
        store(i, defaultPlainSnapped(table_->at(i)), EditSource::Preset, EditFlags{}, false);
    }
    endBatch();
}

void ValueStore::addListener(Listener* listener) {
    if (listener == nullptr) {
        return;
    }
    for (const Listener* existing : listeners_) {
        if (existing == listener) {
            return;
        }
    }
    listeners_.push_back(listener);
}

void ValueStore::removeListener(Listener* listener) {
    if (listener == nullptr) {
        return;
    }
    for (std::size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i] != listener) {
            continue;
        }
        if (notifying_) {
            listeners_[i] = nullptr; // keep indices stable; notify() compacts afterwards
        } else {
            listeners_.erase(listeners_.begin() + static_cast<std::ptrdiff_t>(i));
        }
        return;
    }
}

void ValueStore::notifyGesture(std::uint32_t param, bool active) {
    // Its own guard, not the value notification's: a gesture opened while a value is being
    // reported is still a gesture, and dropping it would leave a listener's step open across a
    // boundary it never heard about.
    if (notifyingGesture_ || listeners_.empty()) {
        return;
    }
    notifyingGesture_ = true;
    for (std::size_t i = 0; i < listeners_.size(); ++i) {
        if (Listener* listener = listeners_[i]) {
            listener->gestureChanged(param, active);
        }
    }
    notifyingGesture_ = false;

    std::size_t write = 0;
    for (std::size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i] != nullptr) {
            listeners_[write++] = listeners_[i];
        }
    }
    listeners_.resize(write);
}

void ValueStore::notify(std::uint32_t param, float plain, EditSource source) {
    if (notifying_ || listeners_.empty()) {
        return; // re-entrancy guard: an adapter mirroring the host cannot loop
    }
    notifying_ = true;
    for (std::size_t i = 0; i < listeners_.size(); ++i) {
        if (Listener* listener = listeners_[i]) {
            listener->parameterChanged(param, plain, source);
        }
    }
    notifying_ = false;

    std::size_t write = 0;
    for (std::size_t i = 0; i < listeners_.size(); ++i) {
        if (listeners_[i] != nullptr) {
            listeners_[write++] = listeners_[i];
        }
    }
    listeners_.resize(write);
}

// ---- Control -> adapter ---------------------------------------------------------------------------

void ValueStore::markOutgoing(std::uint32_t param) noexcept {
    outgoingDirty_[param / 64u].fetch_or(std::uint64_t{1} << (param % 64u), std::memory_order_release);
}

std::uint32_t ValueStore::drainEdits(base::FunctionRef<bool(const EditEvent&)> sink) noexcept {
    std::uint32_t taken = 0;
    // What the deprecated popEdit took from a parameter and has not handed over yet goes first.
    if (poppedNext_ < poppedCount_) {
        do {
            if (!sink(popped_[poppedNext_])) {
                refusedEdits_.fetch_add(1u, std::memory_order_relaxed);
                poppedLeft_.store(poppedCount_ - poppedNext_, std::memory_order_relaxed);
                return taken;
            }
            ++poppedNext_;
            ++taken;
        } while (poppedNext_ < poppedCount_);
        poppedLeft_.store(0u, std::memory_order_relaxed);
    }
    const std::uint32_t words = (count_ + 63u) / 64u;
    for (std::uint32_t w = 0; w < words; ++w) {
        // Clear the word first, then take the slots it names: an edit that lands in between sets
        // its bit again and is taken by the next drain.
        std::uint64_t bits = outgoingDirty_[w].exchange(0u, std::memory_order_acq_rel);
        while (bits != 0u) {
            const auto bit = static_cast<std::uint32_t>(std::countr_zero(bits));
            bits &= bits - 1u;
            if (!drainParameter(w * 64u + bit, sink, taken)) {
                // The sink is full for now: this parameter's remainder waits for the next drain.
                outgoingDirty_[w].fetch_or(std::uint64_t{1} << bit, std::memory_order_release);
                refusedEdits_.fetch_add(1u, std::memory_order_relaxed);
            }
        }
    }
    return taken;
}

bool ValueStore::drainParameter(std::uint32_t param, base::FunctionRef<bool(const EditEvent&)> sink,
                                std::uint32_t& taken) noexcept {
    Outgoing& out = outgoing_[param];
    // Ends before begins: a gesture ends only after it began, so what is read never has more ends.
    const std::uint32_t ends = out.ends.load(std::memory_order_acquire);
    const std::uint32_t begins = out.begins.load(std::memory_order_acquire);
    const std::uint32_t flags = out.flags.exchange(0u, std::memory_order_acquire);
    EditEvent event{};
    event.param = param;
    event.plain = out.plain.load(std::memory_order_relaxed);
    event.generation = out.generation.load(std::memory_order_relaxed);
    const auto putBack = [&] {
        // Unless Control has set a newer value meanwhile, which then describes the latest edit.
        std::uint32_t none = 0;
        static_cast<void>(out.flags.compare_exchange_strong(none, flags, std::memory_order_relaxed));
    };
    if (beginOpen_[param] == 0 && begins != beginsReported_[param]) {
        event.kind = EditEvent::Kind::GestureBegin;
        if (!sink(event)) {
            putBack();
            return false;
        }
        ++taken;
        beginOpen_[param] = 1;
    }
    if ((flags & kOutgoingValue) != 0u) {
        event.kind = EditEvent::Kind::Value;
        event.doNotRecord = (flags & kOutgoingDoNotRecord) != 0u;
        if (!sink(event)) {
            putBack();
            return false;
        }
        ++taken;
        event.doNotRecord = false;
    }
    if (beginOpen_[param] != 0 && begins == ends) {
        event.kind = EditEvent::Kind::GestureEnd;
        if (!sink(event)) {
            return false; // the value went; the End is retried, as the gesture is still closed
        }
        ++taken;
        beginOpen_[param] = 0;
    }
    beginsReported_[param] = begins;
    return true;
}

std::uint32_t ValueStore::pendingEdits() const noexcept {
    std::uint32_t pending = poppedLeft_.load(std::memory_order_relaxed) > 0u ? 1u : 0u;
    for (std::uint32_t w = 0; w < (count_ + 63u) / 64u; ++w) {
        pending += static_cast<std::uint32_t>(std::popcount(outgoingDirty_[w].load(std::memory_order_relaxed)));
    }
    return pending;
}

bool ValueStore::popEdit(EditEvent& out) noexcept {
    while (poppedNext_ == poppedCount_) {
        // Take the lowest parameter with something waiting, as drainEdits would. Clear its bit
        // first, then take its slot: an edit that lands in between sets the bit again.
        std::uint32_t param = count_;
        const std::uint32_t words = (count_ + 63u) / 64u;
        for (std::uint32_t w = 0; w < words && param == count_; ++w) {
            const std::uint64_t bits = outgoingDirty_[w].load(std::memory_order_relaxed);
            if (bits != 0u) {
                const auto bit = static_cast<std::uint32_t>(std::countr_zero(bits));
                outgoingDirty_[w].fetch_and(~(std::uint64_t{1} << bit), std::memory_order_acq_rel);
                param = w * 64u + bit;
            }
        }
        if (param == count_) {
            poppedLeft_.store(0u, std::memory_order_relaxed);
            return false;
        }
        poppedCount_ = 0;
        poppedNext_ = 0;
        std::uint32_t taken = 0;
        static_cast<void>(drainParameter(
            param,
            [this](const EditEvent& event) noexcept {
                KEEL_ASSERT(poppedCount_ < popped_.size());
                popped_[poppedCount_++] = event;
                return true;
            },
            taken));
    }
    out = popped_[poppedNext_++];
    poppedLeft_.store(poppedCount_ - poppedNext_, std::memory_order_relaxed);
    return true;
}

std::uint32_t ValueStore::generation(std::uint32_t param) const noexcept {
    return param < count_ ? generation_[param].load(std::memory_order_relaxed) : 0u;
}

std::size_t ValueStore::format(std::uint32_t param, float plain, char* out, std::size_t cap) const noexcept {
    if (param >= count_) {
        if (out != nullptr && cap > 0) {
            out[0] = '\0';
        }
        return 0;
    }
    return params::format(table_->at(param), plain, out, cap);
}

bool ValueStore::parse(std::uint32_t param, const char* text, float& plainOut) const noexcept {
    return param < count_ && params::parse(table_->at(param), text, plainOut);
}

// ---- Persistence --------------------------------------------------------------------------------

void ValueStore::saveTo(state::Tree& out, std::uint32_t leaveOut) const {
    for (std::uint32_t i = 0; i < count_; ++i) {
        if ((table_->at(i).flags & leaveOut) != 0) {
            continue;
        }
        out.set(table_->at(i).id.view(), static_cast<double>(get(i)));
    }
}

base::Status ValueStore::loadFrom(const state::Tree& in, LoadReport* report, std::uint32_t keep) {
    return load(in, nullptr, report, keep);
}

base::Status ValueStore::loadChanged(const state::Tree& in, const state::Tree& other, LoadReport* report, std::uint32_t keep) {
    return load(in, &other, report, keep);
}

base::Status ValueStore::load(const state::Tree& in, const state::Tree* unchanged, LoadReport* report, std::uint32_t keep) {
    if (report != nullptr) {
        report->clear();
    }
    beginBatch();
    for (std::uint32_t i = 0; i < count_; ++i) {
        const Spec& spec = table_->at(i);
        const state::Value* stored = in.find(spec.id.view());
        bool leave = (spec.flags & keep) != 0;
        if (!leave && unchanged != nullptr) {
            const state::Value* elsewhere = unchanged->find(spec.id.view());
            leave = stored == nullptr ? elsewhere == nullptr : elsewhere != nullptr && *stored == *elsewhere;
        }
        if (leave) {
            if (report != nullptr) {
                ++report->kept;
            }
            continue;
        }

        bool understood = false;
        bool refused = false;
        float plain = 0.0f;
        if (stored == nullptr) {
            if (report != nullptr) {
                ++report->missing;
            }
        } else if (const double* asDouble = stored->asDouble()) {
            plain = narrowToFloat(*asDouble);
            understood = true;
            // A device range refuses a value it cannot hold rather than clamping it (KR-03). The
            // test is on the value as a float, the type the range is held in, so a hand-written
            // 0.1 at a bound of 0.1f is inside; a NaN, which narrowToFloat would make 0, is refused.
            refused = !(*asDouble == *asDouble) || !insideDeviceRange(spec, static_cast<double>(plain));
        } else if (const std::int64_t* asInt = stored->asInt()) {
            plain = static_cast<float>(*asInt); // a JSON preset may carry a whole number as an integer
            understood = true;
            refused = !insideDeviceRange(spec, static_cast<double>(plain));
        } else if (const bool* asBool = stored->asBool()) {
            plain = *asBool ? 1.0f : 0.0f;
            understood = true;
            refused = !insideDeviceRange(spec, static_cast<double>(plain));
        } else if (report != nullptr) {
            ++report->typeMismatches;
        }

        if (understood && refused && isPhysical(spec)) {
            // Taken as a type mismatch is: the parameter takes its default, and the report says which.
            if (report != nullptr) {
                ++report->refused;
                report->refusedKeys.emplace_back(spec.id.view());
            }
            store(i, defaultPlainSnapped(spec), EditSource::Preset, EditFlags{}, false);
        } else if (understood) {
            if (report != nullptr) {
                ++report->applied;
                if (plain != spec.mapping.clampPlain(plain)) {
                    ++report->clamped;
                }
            }
            store(i, plain, EditSource::Preset, EditFlags{}, false);
        } else {
            store(i, defaultPlainSnapped(spec), EditSource::Preset, EditFlags{}, false);
        }
    }
    if (report != nullptr) {
        for (std::size_t k = 0; k < in.size(); ++k) {
            const std::string_view key = in.keyAt(k);
            if (!table_->indexOf(key).has_value()) {
                report->unknownKeys.emplace_back(key);
            }
        }
    }
    endBatch();
    return base::Status::success();
}

// ---- Host feedback -------------------------------------------------------------------------------

bool ValueStore::poll() {
    if (!snapshots_.hasNew()) {
        return false;
    }
    const Snapshot& snapshot = snapshots_.latest();
    const std::uint32_t n = snapshot.values.size() < count_ ? snapshot.values.size() : count_;
    for (std::uint32_t i = 0; i < n; ++i) {
        const float seen = snapshot.values[i];
        if (seen == lastSeen_[i] || pendingDirty_[i] != 0 || gestureActive(i)) {
            continue;
        }
        // A snapshot older than a later write (ours or the host's) is stale for this parameter; the
        // next snapshot carries the later value.
        if (seen != values_[i].load(std::memory_order_relaxed)) {
            continue;
        }
        lastSeen_[i] = seen;
        pending_[i] = seen;
        notify(i, seen, EditSource::Host);
    }
    return true;
}

} // namespace keel::params
