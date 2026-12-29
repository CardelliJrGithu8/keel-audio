// ControlBridge: editor edits and gestures reach the adapter coalesced per parameter, never lost
// and in bounded time, host automation reaches listeners through poll(), state dirtiness is
// reported once per dirty period, and the byte-level state round trip (binary and JSON) restores
// values.

#include <keel/base/clock.hpp>
#include <keel/base/thread.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/testing/gain_model.hpp>
#include <keel/processor/testing/host.hpp>
#include <keel/state/json_codec.hpp>
#include <keel/testing/test.hpp>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace keel;
using namespace keel::processor;
using keel::processor::testing::GainModel;
using keel::processor::testing::Host;

namespace {

constexpr double kRate = 48000.0;
constexpr Frames kMax = 64;

struct RecordingLink final : HostLink {
    std::uint32_t dirtyMarks = 0;
    std::uint32_t rescans = 0;
    void stateDirty() noexcept override { ++dirtyMarks; }
    void requestParameterRescan(std::uint32_t) noexcept override { ++rescans; }
};

struct Recorder final : params::Listener {
    struct Entry {
        std::uint32_t param;
        float plain;
        params::EditSource source;
    };
    std::vector<Entry> entries;
    void parameterChanged(std::uint32_t param, float plain, params::EditSource source) override {
        entries.push_back(Entry{param, plain, source});
    }
};

} // namespace

KEEL_TEST(processor_control_bridge_queues_edits_and_reports_dirty_state_once) {
    base::NonRealtime nrt;
    RecordingLink link;
    Host host(nrt, Instance::create<GainModel>(nrt, link));
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    ControlBridge& bridge = host.instance().bridge();
    const std::uint32_t gain = host.instance().parameters().indexOf(GainModel::kGainId).value_or(0);
    KEEL_CHECK_EQ(bridge.size(), host.instance().parameters().size());
    KEEL_CHECK_FALSE(bridge.dirty());

    const std::uint32_t before = bridge.generation(gain);
    bridge.beginGesture(gain);
    KEEL_CHECK(bridge.gestureActive(gain));
    bridge.set(gain, 1.5f);
    bridge.endGesture(gain);
    bridge.set(gain, 1.25f);
    KEEL_CHECK_FALSE(bridge.gestureActive(gain));
    KEEL_CHECK(bridge.dirty());
    KEEL_CHECK_EQ(link.dirtyMarks, 1u); // reported on the clean-to-dirty transition only
    KEEL_CHECK_EQ(bridge.get(gain), 1.25f);
    KEEL_CHECK(bridge.generation(gain) > before);
    KEEL_CHECK_EQ(bridge.pendingEdits(), 1u); // one parameter waits, whatever was done to it

    // Coalesced per parameter: the gesture and the two values between two drains reach the host as
    // one touch carrying the last value.
    std::vector<params::EditEvent> drained;
    const std::uint32_t count = bridge.drainEdits([&](const params::EditEvent& event) { drained.push_back(event); });
    KEEL_CHECK_EQ(count, 3u);
    KEEL_REQUIRE_EQ(drained.size(), 3u);
    KEEL_CHECK(drained[0].kind == params::EditEvent::Kind::GestureBegin);
    KEEL_CHECK(drained[1].kind == params::EditEvent::Kind::Value);
    KEEL_CHECK_EQ(drained[1].plain, 1.25f);
    KEEL_CHECK_EQ(drained[1].param, gain);
    KEEL_CHECK_EQ(drained[1].generation, bridge.generation(gain));
    KEEL_CHECK(drained[2].kind == params::EditEvent::Kind::GestureEnd);
    KEEL_CHECK_EQ(bridge.pendingEdits(), 0u);
    KEEL_CHECK_EQ(bridge.refusedEdits(), 0u);
    KEEL_CHECK_EQ(bridge.drainEdits([](const params::EditEvent&) {}), 0u); // nothing twice

    // A gesture still open at a drain reports its Begin then, and its End at the drain after it
    // closes; a drain in between reports only the values.
    bridge.beginGesture(gain);
    bridge.set(gain, 1.1f);
    drained.clear();
    static_cast<void>(bridge.drainEdits([&](const params::EditEvent& event) { drained.push_back(event); }));
    KEEL_REQUIRE_EQ(drained.size(), 2u);
    KEEL_CHECK(drained[0].kind == params::EditEvent::Kind::GestureBegin);
    KEEL_CHECK_EQ(drained[1].plain, 1.1f);
    bridge.set(gain, 1.2f);
    drained.clear();
    static_cast<void>(bridge.drainEdits([&](const params::EditEvent& event) { drained.push_back(event); }));
    KEEL_REQUIRE_EQ(drained.size(), 1u);
    KEEL_CHECK(drained[0].kind == params::EditEvent::Kind::Value);
    bridge.endGesture(gain);
    drained.clear();
    static_cast<void>(bridge.drainEdits([&](const params::EditEvent& event) { drained.push_back(event); }));
    KEEL_REQUIRE_EQ(drained.size(), 1u);
    KEEL_CHECK(drained[0].kind == params::EditEvent::Kind::GestureEnd);
    bridge.set(gain, 1.25f);
    static_cast<void>(bridge.drainEdits([](const params::EditEvent&) {}));

    // Text round trip through the table's formatting.
    char text[32];
    const std::size_t written = bridge.format(gain, 1.25f, text, sizeof(text));
    KEEL_CHECK(written > 0);
    float parsed = 0.0f;
    KEEL_CHECK(bridge.parse(gain, text, parsed));
    KEEL_CHECK_NEAR(parsed, 1.25f, 1e-3f);

    // A save marks the state clean; the next edit reports dirtiness again.
    const std::vector<std::byte> bytes = host.instance().saveBytes(StateContext::Preset);
    KEEL_CHECK(!bytes.empty());
    KEEL_CHECK_FALSE(bridge.dirty());
    bridge.setNormalized(gain, 0.5f);
    KEEL_CHECK(bridge.dirty());
    KEEL_CHECK_EQ(link.dirtyMarks, 2u);
    bridge.resetToDefaults();
    KEEL_CHECK_EQ(bridge.get(gain), 1.0f);
    KEEL_CHECK_EQ(link.dirtyMarks, 2u); // still the same dirty period
}

KEEL_TEST(processor_control_bridge_polls_host_automation_to_listeners) {
    base::NonRealtime nrt;
    RecordingLink link;
    Host host(nrt, Instance::create<GainModel>(nrt, link));
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    ControlBridge& bridge = host.instance().bridge();
    const std::uint32_t gain = host.instance().parameters().indexOf(GainModel::kGainId).value_or(0);
    Recorder recorder;
    bridge.addListener(&recorder);

    host.pushAutomation(0, gain, 0.25f);
    KEEL_CHECK(host.process(kMax, 0) == ProcessStatus::Continue);
    const bool polled = bridge.poll();
    std::printf("    after one block of automation to 0.25: bridge.get %.4f, poll() %s, listener told %zu time(s)\n",
                static_cast<double>(bridge.get(gain)), polled ? "true" : "false", recorder.entries.size());
    KEEL_CHECK(polled);
    KEEL_REQUIRE_EQ(recorder.entries.size(), 1u);
    KEEL_CHECK_EQ(recorder.entries[0].param, gain);
    KEEL_CHECK_NEAR(recorder.entries[0].plain, 0.25f, 1e-6f);
    KEEL_CHECK(recorder.entries[0].source == params::EditSource::Host);
    KEEL_CHECK_NEAR(bridge.get(gain), 0.25f, 1e-6f);
    KEEL_CHECK_FALSE(bridge.poll()); // nothing new
    KEEL_CHECK_FALSE(bridge.dirty()); // host automation is not an editor edit

    // A host value delivered on the Control thread (a flush before activation) is reported as
    // Host, is not queued back to the host and does not dirty the state.
    bridge.setFromHost(gain, 0.4f);
    KEEL_REQUIRE_EQ(recorder.entries.size(), 2u);
    KEEL_CHECK(recorder.entries[1].source == params::EditSource::Host);
    KEEL_CHECK_NEAR(bridge.get(gain), 0.4f, 1e-6f);
    KEEL_CHECK_EQ(bridge.pendingEdits(), 0u);
    KEEL_CHECK_FALSE(bridge.dirty());
    recorder.entries.pop_back();

    // Editor edits notify listeners synchronously as Control.
    bridge.set(gain, 0.75f);
    KEEL_REQUIRE_EQ(recorder.entries.size(), 2u);
    KEEL_CHECK(recorder.entries[1].source == params::EditSource::Control);
    bridge.removeListener(&recorder);
    bridge.set(gain, 0.5f);
    KEEL_CHECK_EQ(recorder.entries.size(), 2u);
    KEEL_CHECK(bridge.latestSnapshot().block >= 1u); // the published block
}

KEEL_TEST(processor_instance_state_bytes_round_trip_binary_and_json) {
    base::NonRealtime nrt;
    RecordingLink link;
    Host host(nrt, Instance::create<GainModel>(nrt, link));
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    const std::uint32_t gain = host.instance().parameters().indexOf(GainModel::kGainId).value_or(0);
    host.instance().bridge().set(gain, 1.5f);
    const std::vector<std::byte> bytes = host.instance().saveBytes(StateContext::Project);
    KEEL_CHECK(bytes.size() > 8);
    KEEL_CHECK(std::memcmp(bytes.data(), "KLST", 4) == 0);

    RecordingLink otherLink;
    Host other(nrt, Instance::create<GainModel>(nrt, otherLink));
    KEEL_REQUIRE(other.configure(kRate, kMax).ok());
    KEEL_CHECK_EQ(other.instance().bridge().get(gain), 1.0f);
    KEEL_CHECK(other.instance().loadBytes(bytes, StateContext::Project).ok());
    KEEL_CHECK_EQ(other.instance().bridge().get(gain), 1.5f);
    KEEL_CHECK_FALSE(other.instance().bridge().dirty());
    KEEL_CHECK(otherLink.rescans >= 1u);

    // A JSON preset (hand-editable) loads through the same call.
    state::Tree tree;
    host.instance().save(tree, StateContext::Preset);
    const std::string json = state::json::encode(tree, true);
    host.instance().bridge().set(gain, 0.2f);
    const std::vector<std::byte> jsonBytes(reinterpret_cast<const std::byte*>(json.data()),
                                           reinterpret_cast<const std::byte*>(json.data()) + json.size());
    KEEL_CHECK(host.instance().loadBytes(jsonBytes, StateContext::Preset).ok());
    KEEL_CHECK_EQ(host.instance().bridge().get(gain), 1.5f);

    // Garbage is rejected without touching the values.
    const std::byte garbage[] = {std::byte{0x01}, std::byte{0x02}, std::byte{0x03}};
    KEEL_CHECK_FALSE(host.instance().loadBytes(garbage, StateContext::Preset).ok());
    KEEL_CHECK_EQ(host.instance().bridge().get(gain), 1.5f);
}

namespace {

/// A table of `count` plain 0..1 parameters; `ids` keeps their id text alive.
params::Table manyParameters(std::uint32_t count, std::vector<std::string>& ids) {
    ids.resize(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        ids[i] = "many." + std::to_string(i);
    }
    params::Table::Builder builder;
    builder.group("Many");
    for (std::uint32_t i = 0; i < count; ++i) {
        builder.add(params::Spec{.id = params::Id::fromText(ids[i].c_str()),
                                 .name = ids[i].c_str(),
                                 .shortName = "",
                                 .unit = "",
                                 .mapping = params::Mapping::linear(0.0f, 1.0f),
                                 .defaultPlain = 0.0f,
                                 .smoothing = {params::Smoothing::None, 0.0f}});
    }
    return builder.build();
}

/// What a host was told about each parameter, and how often the order broke the protocol: a
/// Begin inside a Begin, or an End with no Begin open.
struct HostView {
    explicit HostView(std::uint32_t count) : begins(count, 0), ends(count, 0), open(count, 0), value(count, -1.0f) {}
    void take(const params::EditEvent& event) {
        switch (event.kind) {
        case params::EditEvent::Kind::GestureBegin:
            ++begins[event.param];
            broken += open[event.param] != 0 ? 1u : 0u;
            open[event.param] = 1;
            break;
        case params::EditEvent::Kind::Value:
            value[event.param] = event.plain;
            break;
        case params::EditEvent::Kind::GestureEnd:
            ++ends[event.param];
            broken += open[event.param] == 0 ? 1u : 0u;
            open[event.param] = 0;
            break;
        }
    }
    std::vector<std::uint32_t> begins;
    std::vector<std::uint32_t> ends;
    std::vector<std::uint8_t> open;
    std::vector<float> value;
    std::uint32_t broken = 0;
};

} // namespace

KEEL_TEST(processor_control_bridge_reports_every_gesture_and_final_value_however_many_parameters_one_action_edits) {
    // The 2026-09-30 review's K3. The edits waited in a queue of 256 events that dropped the newest
    // when full, and nothing resynchronised: begin, set and end on 100 parameters between two drains
    // is 300 events, and the 44 dropped took a GestureEnd (the host's touch left open for good) and
    // 15 final values (its display and its automation left stale). Per-parameter state cannot fill.
    const base::NonRealtime nrt;
    constexpr std::uint32_t kCount = 100;
    std::vector<std::string> ids;
    const params::Table table = manyParameters(kCount, ids);
    params::ValueStore store(nrt, table);
    RecordingLink link;
    ControlBridge bridge(store, link);
    for (std::uint32_t p = 0; p < kCount; ++p) {
        bridge.beginGesture(p);
        bridge.set(p, 0.25f + 0.005f * static_cast<float>(p));
        bridge.endGesture(p);
    }
    HostView host(kCount);
    const std::uint32_t events = bridge.drainEdits([&](const params::EditEvent& event) { host.take(event); });
    std::uint32_t unmatched = 0;
    std::uint32_t stale = 0;
    for (std::uint32_t p = 0; p < kCount; ++p) {
        unmatched += host.begins[p] != 1u || host.ends[p] != 1u ? 1u : 0u;
        stale += host.value[p] != bridge.get(p) ? 1u : 0u;
    }
    std::printf("    100 parameters, begin/set/end each between two drains: %u events, %u parameters without "
                "exactly one Begin and one End, %u final values not reported, %u order faults\n",
                events, unmatched, stale, host.broken);
    KEEL_CHECK_EQ(events, 3u * kCount);
    KEEL_CHECK_EQ(unmatched, 0u);
    KEEL_CHECK_EQ(stale, 0u);
    KEEL_CHECK_EQ(host.broken, 0u);
    KEEL_CHECK_EQ(bridge.pendingEdits(), 0u);
}

KEEL_TEST(processor_control_bridge_keeps_an_edit_its_sink_refused_for_the_next_drain) {
    // A CLAP host's output queue can refuse an event; the adapter discarded the refusal until
    // 2026-09-30. Here the sink refuses every other event: everything still arrives within a few
    // drains, in order, and each refusal is counted.
    const base::NonRealtime nrt;
    constexpr std::uint32_t kCount = 100;
    std::vector<std::string> ids;
    const params::Table table = manyParameters(kCount, ids);
    params::ValueStore store(nrt, table);
    RecordingLink link;
    ControlBridge bridge(store, link);
    for (std::uint32_t p = 0; p < kCount; ++p) {
        bridge.beginGesture(p);
        bridge.set(p, 0.5f + 0.004f * static_cast<float>(p));
        bridge.endGesture(p);
    }
    HostView host(kCount);
    std::uint32_t offered = 0;
    std::uint32_t drains = 0;
    while (bridge.pendingEdits() > 0 && drains < 16) {
        ++drains;
        static_cast<void>(bridge.drainEdits([&](const params::EditEvent& event) -> bool {
            if (offered++ % 2 == 0) {
                return false; // full, this time
            }
            host.take(event);
            return true;
        }));
    }
    std::uint32_t wrong = 0;
    for (std::uint32_t p = 0; p < kCount; ++p) {
        wrong += host.begins[p] != 1u || host.ends[p] != 1u || host.value[p] != bridge.get(p) ? 1u : 0u;
    }
    std::printf("    a sink that refuses every other event: all delivered after %u drains, %llu refusals counted, "
                "%u parameters wrong, %u order faults\n",
                drains, static_cast<unsigned long long>(bridge.refusedEdits()), wrong, host.broken);
    KEEL_CHECK_EQ(bridge.pendingEdits(), 0u);
    KEEL_CHECK_EQ(wrong, 0u);
    KEEL_CHECK_EQ(host.broken, 0u);
    KEEL_CHECK(bridge.refusedEdits() > 0u);
}

namespace {

struct Editor {
    ControlBridge* bridge = nullptr;
    std::uint32_t param = 0;
    std::atomic<bool> stop{false};
    std::uint64_t edits = 0;
};

void editWithoutPause(void* context) noexcept {
    auto* editor = static_cast<Editor*>(context);
    float value = 0.0f;
    while (!editor->stop.load(std::memory_order_relaxed)) {
        value = value >= 1.0f ? 0.0f : value + 0.001f;
        editor->bridge->set(editor->param, value);
        ++editor->edits;
    }
}

} // namespace

KEEL_TEST(processor_control_bridge_drain_is_bounded_while_an_editor_edits_without_pause) {
    // The 2026-09-30 review (RS-2, adjudicated as its C4): drainEdits popped until the queue was
    // empty, so an editor that kept pace with it held the consumer - in CLAP, the audio thread - for
    // as long as it kept editing. Draining every 1.333 ms (a 64-frame block at 48 kHz) while another
    // thread sets a value as fast as it can, no drain may take more than the table allows: three
    // events per parameter.
    const base::NonRealtime nrt;
    std::vector<std::string> ids;
    const params::Table table = manyParameters(1, ids);
    params::ValueStore store(nrt, table);
    RecordingLink link;
    ControlBridge bridge(store, link);
    Editor editor;
    editor.bridge = &bridge;
    base::Thread thread;
    KEEL_REQUIRE(thread.start(nrt, "keel-test-editor", &editWithoutPause, &editor).ok());
    std::uint32_t largest = 0;
    std::uint64_t longest = 0;
    std::uint32_t drains = 0;
    std::uint32_t over = 0;
    const std::uint64_t until = base::monotonicNanos() + 500000000u;
    while (base::monotonicNanos() < until) {
        const std::uint64_t started = base::monotonicNanos();
        const std::uint32_t count = bridge.drainEdits([](const params::EditEvent&) {});
        const std::uint64_t took = base::monotonicNanos() - started;
        largest = count > largest ? count : largest;
        longest = took > longest ? took : longest;
        over += count > 3u ? 1u : 0u;
        ++drains;
        const std::uint64_t next = started + 1333333u;
        while (base::monotonicNanos() < next) {
        }
    }
    editor.stop.store(true, std::memory_order_relaxed);
    thread.join(nrt);
    std::printf("    %llu edits in 0.5 s, %u drains: the largest took %u events in %.1f us; %u took more than 3\n",
                static_cast<unsigned long long>(editor.edits), drains, largest, static_cast<double>(longest) / 1000.0,
                over);
    KEEL_CHECK(editor.edits > 1000u); // the premise: the editor really did edit without pause
    KEEL_CHECK_EQ(over, 0u);
    KEEL_CHECK(largest <= 3u);
}

// droppedEdits was deprecated on 2026-09-30 and stays for one release (docs/SDK.md §5); this test is its
// only caller in Keel's own build. Only a sink that returns bool can refuse an event: before sinks could,
// drainEdits took a sink returning void, which also accepted any callable whose result it then ignored.
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
KEEL_TEST(processor_control_bridge_deprecated_dropped_edits_reads_zero_and_only_a_bool_sink_refuses) {
    base::NonRealtime nrt;
    RecordingLink link;
    Host host(nrt, Instance::create<GainModel>(nrt, link));
    KEEL_REQUIRE(host.configure(kRate, kMax).ok());
    ControlBridge& bridge = host.instance().bridge();
    const std::uint32_t gain = host.instance().parameters().indexOf(GainModel::kGainId).value_or(0);

    bridge.beginGesture(gain);
    bridge.set(gain, 1.5f);
    bridge.endGesture(gain);
    std::uint32_t seen = 0;
    const std::uint32_t taken = bridge.drainEdits([&](const params::EditEvent&) {
        ++seen;
        return 0; // an int that happens to be 0 is not a refusal
    });
    KEEL_CHECK_EQ(taken, 3u);
    KEEL_CHECK_EQ(seen, 3u);
    KEEL_CHECK_EQ(bridge.pendingEdits(), 0u);
    KEEL_CHECK_EQ(bridge.refusedEdits(), 0u);
    KEEL_CHECK_EQ(bridge.droppedEdits(), 0u);
}
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
