#pragma once

#include <keel/base/function_ref.hpp>
#include <keel/base/platform.hpp>
#include <keel/params/table.hpp>
#include <keel/params/value_store.hpp>
#include <keel/processor/host_link.hpp>

#include <cstddef>
#include <cstdint>
#include <type_traits>

// The thread-safe bridge between an instance and everything on the Control side: the editor,
// the host adapter's main-thread entry points, remote-control surfaces (docs/ARCHITECTURE.md
// §4 `processor`, "ControlBridge"). It fronts the params::ValueStore, which already holds the
// authoritative plain values, the edits waiting for the host with their generations and gestures,
// listeners and snapshot polling, and adds what adapters and editors need on top:
//
//   Editor -> host   set / gestures leave each parameter's latest value and gesture state for the
//                    adapter, which drains them (drainEdits) into the host's parameter value and
//                    gesture events: coalesced per parameter, nothing lost, bounded by the table.
//   Host -> editor   poll() consumes the newest audio-side snapshot and tells listeners about
//                    values the host changed (automation) as EditSource::Host.
//   State            any edit marks the state dirty and tells the host once per dirty period
//                    (HostLink::stateDirty); markClean() after a save (Instance::saveBytes does).
//
// Every method is Control role (message thread, or the host's main thread under the instance's
// control mutex) except drainEdits, which runs wherever the adapter consumes edits: on the AUDIO
// thread in CLAP's process and flush and in the standalone host's render, on the main thread in
// VST3. It is realtime-safe and bounded by the table size whatever Control does meanwhile. Until
// 2026-09-30 it popped a queue until it was empty, so a producer that kept pace with it held the
// audio thread there for as long as it kept editing (the review of that date, RS-2;
// processor_control_bridge_drain_is_bounded_while_an_editor_edits_without_pause measures it).

namespace keel::processor {

class ControlBridge {
public:
    ControlBridge(params::ValueStore& store, HostLink& host) noexcept : store_(&store), host_(&host) {}

    ControlBridge(const ControlBridge&) = delete;
    ControlBridge& operator=(const ControlBridge&) = delete;

    [[nodiscard]] const params::Table& table() const noexcept { return store_->table(); }
    [[nodiscard]] std::uint32_t size() const noexcept { return store_->size(); }

    // ---- edits (editor, remote controls) --------------------------------------------------------
    // The state is marked dirty before the store notifies its listeners, so a listener that
    // reads dirty() (the preset bar's modified marker) sees the edit it is told about.
    void set(std::uint32_t param, float plain, params::EditFlags flags = {}) {
        markDirty();
        store_->set(param, plain, flags);
    }
    void setNormalized(std::uint32_t param, float normalized, params::EditFlags flags = {}) {
        markDirty();
        store_->setNormalized(param, normalized, flags);
    }
    /// A host-delivered value outside the pipeline (adapters, flush before activation): no edit
    /// is queued back and the state is not marked dirty.
    void setFromHost(std::uint32_t param, float plain) { store_->setFromHost(param, plain); }
    void beginGesture(std::uint32_t param, params::EditFlags flags = {}) { store_->beginGesture(param, flags); }
    void endGesture(std::uint32_t param, params::EditFlags flags = {}) { store_->endGesture(param, flags); }
    [[nodiscard]] bool gestureActive(std::uint32_t param) const noexcept { return store_->gestureActive(param); }
    void resetToDefaults() {
        markDirty();
        store_->resetToDefaults();
    }

    [[nodiscard]] float get(std::uint32_t param) const noexcept { return store_->get(param); }
    [[nodiscard]] float getNormalized(std::uint32_t param) const noexcept { return store_->getNormalized(param); }
    [[nodiscard]] std::uint32_t generation(std::uint32_t param) const noexcept { return store_->generation(param); }
    std::size_t format(std::uint32_t param, float plain, char* out, std::size_t cap) const noexcept {
        return store_->format(param, plain, out, cap);
    }
    [[nodiscard]] bool parse(std::uint32_t param, const char* text, float& plainOut) const noexcept {
        return store_->parse(param, text, plainOut);
    }

    // ---- notifications (editor) ----------------------------------------------------------------
    void addListener(params::Listener* listener) { store_->addListener(listener); }
    void removeListener(params::Listener* listener) { store_->removeListener(listener); }
    /// Consumes the newest audio-side snapshot and notifies listeners of host-driven changes.
    bool poll() { return store_->poll(); }
    [[nodiscard]] const params::Snapshot& latestSnapshot() noexcept { return store_->latestSnapshot(); }

    // ---- outbound traffic (adapter) --------------------------------------------------------------
    /// Hands what the editor changed since the last drain to `sink` and returns how many events it
    /// took (params::ValueStore::drainEdits says what and in which order). A sink that returns bool
    /// may refuse an event - a CLAP host's full output queue - and the rest of that parameter
    /// waits for the next drain; a sink that returns anything else takes everything, as every sink
    /// did before 2026-09-30. Single consumer: the adapter that forwards edits to its host.
    /// Realtime-safe, bounded by the table (above).
    template <class Sink>
    std::uint32_t drainEdits(Sink&& sink) noexcept {
        if constexpr (std::is_same_v<std::invoke_result_t<Sink&, const params::EditEvent&>, bool>) {
            return store_->drainEdits(sink);
        } else {
            return store_->drainEdits([&](const params::EditEvent& event) {
                static_cast<void>(sink(event));
                return true;
            });
        }
    }
    /// Parameters with something waiting for drainEdits.
    [[nodiscard]] std::uint32_t pendingEdits() const noexcept { return store_->pendingEdits(); }
    /// Events a sink refused, each of which waited for a later drain (RS-13).
    [[nodiscard]] std::uint64_t refusedEdits() const noexcept { return store_->refusedEdits(); }
    /// Deprecated since 2026-09-30, goes at 0.2 (docs/SDK.md §5): an edit is never dropped now, so
    /// this is always 0. refusedEdits() counts the events a sink put off for a later drain.
    KEEL_DEPRECATED("an edit is never dropped now, so this is always 0; refusedEdits() counts the events a sink put off for a later drain")
    [[nodiscard]] std::uint64_t droppedEdits() const noexcept { return 0; }

    // ---- state ---------------------------------------------------------------------------------
    [[nodiscard]] bool dirty() const noexcept { return dirty_; }
    /// Marks the state changed; tells the host on the transition from clean to dirty.
    void markDirty() noexcept {
        if (!dirty_) {
            dirty_ = true;
            host_->stateDirty();
        }
    }
    /// After the host has persisted the state.
    void markClean() noexcept { dirty_ = false; }

private:
    params::ValueStore* store_;
    HostLink* host_;
    bool dirty_ = false;
};

} // namespace keel::processor
